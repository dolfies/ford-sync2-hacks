/*
 * libBoxUSB.dll pass-through that reports dongle traffic to akdiag.dll.
 */
#include <windows.h>
#include "akdiag.h"
#include "rxfilter.h"

int WINAPI CeGetThreadPriority(HANDLE);
BOOL WINAPI CeSetThreadPriority(HANDLE, int);

#define MAGIC 0x55AA55AAu
#define CAP 512

typedef int (*t_init)(void);
typedef int (*t_close)(void);
typedef int (*t_send)(const void *, unsigned, unsigned);
typedef int (*t_recv)(void *, int, unsigned);

static t_init r_init;
static t_close r_close;
static t_send r_send;
static t_recv r_recv;
static akd_usb_fn g_usb;
akd_usb_event_fn g_event; /* shared with mic.c */
static LARGE_INTEGER g_qpf;

typedef struct {
    BYTE hdr[16];
    DWORD hn, need, type, len, capn;
    BYTE cap[CAP];
    DWORD pos;         /* payload bytes seen */
    BOOL audio;        /* this payload is phone audio for akboost's player */
    DWORD dec, at;     /* its decType / audioType */
} Parser;

static Parser g_rx, g_tx;
static rxf_t g_rxf;
/* Set when the dongle answers Open; host_recv then sends the audio route. */
static volatile BOOL g_open_reply;
static volatile BOOL g_media_start;
static volatile DWORD g_last_pcm;
static DWORD g_hostui_tick;
void akb_send_command(DWORD cmd);
static CRITICAL_SECTION g_tx_cs;
/* host_init succeeded, no host_close since. */
static BOOL g_link;
static void drop_queued(void);
DWORD mic_mode_command(void);
const void *mic_tx_filter(const void *buf, unsigned len);
void mic_on_command(DWORD cmd);
void mic_on_input_config(DWORD dectype);
void conn_start(void);
void conn_focus_start(void);
void conn_before_route(void);
void conn_on_msg(int dir, DWORD type, const BYTE *cap, DWORD capn, DWORD len);
void dev_init(void);
void dev_list_bytes(DWORD pos, const BYTE *b, DWORD n);
void dev_on_msg(DWORD type, const BYTE *cap, DWORD capn, DWORD len);
void dev_link_down(void);
void conn_session_end(const char *why);
BOOL conn_block_connect(void);
BOOL conn_route_allowed(void);
void dongle_watch_start(BOOL from_akboost);
void dongle_host_up(BOOL up);
void dongle_on_msg(int dir, DWORD type, const BYTE *cap, DWORD capn);
void dongle_settings_bytes(DWORD pos, const BYTE *b, DWORD n);
void dongle_file_bytes(DWORD pos, const BYTE *b, DWORD n, DWORD len);
void dongle_open_reply(void);
BOOL dongle_log_on(void);
BOOL dongle_drop_log(void);
void dongle_rxf(BOOL on);

static DWORD now_us(void)
{
    LARGE_INTEGER t;
    if (g_qpf.QuadPart && QueryPerformanceCounter(&t))
        return (DWORD)((t.QuadPart / g_qpf.QuadPart) * 1000000 +
                       (t.QuadPart % g_qpf.QuadPart) * 1000000 / g_qpf.QuadPart);
    return GetTickCount() * 1000;
}

/* App audio played through waveOut comes out of SYNC's "A/V" source
   (0x1107, wave device 7), which nothing routes for us (the tile runner
   only took the alert channel on a WM_USER+1 nobody sends). So hold a proper
   media route of our own: A/V -> stereo (0x1201)
   with Ford's media USB/BT properties (row 307, priority 1500), so calls and
   prompts interrupt it like any other source. conn.c decides when.
   "noroute" in the app folder disables this */
typedef DWORD (*t_rac_id)(void);
typedef void (*t_rac_rel_id)(DWORD);
typedef DWORD (*t_rac_route)(DWORD, DWORD, DWORD, DWORD);
typedef DWORD (*t_rac_release)(DWORD);
static DWORD g_rac_client, g_rac_route;
static t_rac_release g_rac_release;
static t_rac_rel_id g_rac_release_id;

/* Path of a file in the app folder; TRUE if it exists */
BOOL akb_app_file(const WCHAR *name, WCHAR *path)
{
    WCHAR *sl;
    GetModuleFileNameW(GetModuleHandleW(L"libBoxUSB.dll"), path, MAX_PATH);
    sl = wcsrchr(path, L'\\');
    wcscpy(sl ? sl + 1 : path, name);
    return GetFileAttributesW(path) != 0xFFFFFFFF;
}

static BOOL app_file(const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    return akb_app_file(name, path);
}

static t_rac_route g_rac_request;
static t_rac_release g_rac_release_plain;

static BOOL rac_load(void)
{
    static int state; /* 0 untried, 1 ok, -1 unavailable */
    HMODULE rac;
    t_rac_id req_id;

    if (state)
        return state > 0;
    state = -1;
    if (app_file(L"noroute") || !(rac = LoadLibraryW(L"RAC.dll")))
        return FALSE;
    req_id = (t_rac_id)(void *)GetProcAddressW(rac, L"RAC_RequestClientID");
    g_rac_request = (t_rac_route)(void *)GetProcAddressW(rac, L"RAC_RequestRouting");
    g_rac_release = (t_rac_release)(void *)GetProcAddressW(rac, L"RAC_ReleaseRoutingAndDefaultAlloc");
    g_rac_release_plain = (t_rac_release)(void *)GetProcAddressW(rac, L"RAC_ReleaseRouting");
    if (!g_rac_release)
        g_rac_release = g_rac_release_plain;
    g_rac_release_id = (t_rac_rel_id)(void *)GetProcAddressW(rac, L"RAC_ReleaseClientID");
    if (!req_id || !g_rac_request)
        return FALSE;
    g_rac_client = req_id();
    state = 1;
    return TRUE;
}

/* For mic.c: request / release one extra routing */
BOOL akb_rac(DWORD source, DWORD sink, DWORD props, DWORD *route)
{
    *route = rac_load() ? g_rac_request(g_rac_client, source, sink, props) : 0;
    return *route != 0;
}

void akb_rac_release(DWORD route)
{
    if (route && g_rac_release_plain)
        g_rac_release_plain(route);
}


/* A/V -> stereo while AutoKit is on screen or a call plays (conn.c) */
static void media_route(void)
{
    DWORD h;
    if (g_rac_route || !rac_load())
        return;
    conn_before_route();
    h = g_rac_request(g_rac_client, 0x1107, 0x1201, 307);
    g_rac_route = h;
    if (g_event)
        g_event(h ? "RAC media route (A/V->stereo, props 307) ok" : "RAC media route request refused", (int)h, 0);
}

/* For conn.c */
void akb_media_route(void)
{
    media_route();
}

/* Hands SYNC's audio back (previous source); TRUE if a route was held */
BOOL akb_media_release(void)
{
    DWORD h = g_rac_route;
    if (!h || !g_rac_release)
        return FALSE;
    g_rac_route = 0;
    g_rac_release(h);
    return TRUE;
}

BOOL akb_media_held(void)
{
    return g_rac_route != 0;
}

DWORD akb_last_pcm(void)
{
    return g_last_pcm;
}

/* Phone call state from the dongle's audio control messages (type 7, 1-byte
   command): 14 AUDIO_PHONECALL_INCOMING / 12 ALERT_START (ringtone) = ringing,
   4 PHONECALL_START = in a call, 5 PHONECALL_STOP = idle, 13 ALERT_STOP while
   still only ringing = declined or missed. For akboost's call buttons */
static volatile LONG g_call_state; /* 0 idle, 1 ringing, 2 in a call */

static void call_on_audio_ctrl(BYTE ctrl)
{
    LONG was = g_call_state, now = was;
    switch (ctrl) {
    case 12:
    case 14:
        if (was != 2)
            now = 1;
        break;
    case 4:
        now = 2;
        break;
    case 5:
        now = 0;
        break;
    case 13:
        if (was == 1)
            now = 0;
        break;
    }
    if (now != was) {
        g_call_state = now;
        if (g_event)
            g_event(now == 1 ? "call: ringing" : now == 2 ? "call: in a call" : "call: ended", (int)now, 0);
    }
}

__declspec(dllexport) DWORD akb_call_state(void)
{
    return (DWORD)g_call_state;
}

void akb_call_reset(void)
{
    if (InterlockedExchange((LONG *)&g_call_state, 0) && g_event)
        g_event("call: ended (phone session gone)", 0, 0);
}

static DWORD rd32(const BYTE *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
}

/* Every audio stream the phone sends (type 7 PCM: media 48 kHz stereo,
   navigation prompts and the assistant 16 kHz mono, calls 8 kHz mono, ...) is
   played by akboost (phoneaudio.c) at its own rate; AutoKit plays none of it.
   AutoKit reads each payload into one buffer and gives a PCM packet to the
   player whose (decType, audioType) matches, dropping it if none does - so
   audioType's low byte (payload byte 8) is changed to 0x5A as it passes. The
   audio control messages go to both */
typedef void (*t_audio_pcm)(DWORD, DWORD, const BYTE *, DWORD);
typedef void (*t_audio_ctrl)(DWORD, DWORD, DWORD);
static t_audio_pcm g_audio_pcm;
static t_audio_ctrl g_audio_ctrl;

static BOOL audio_player(void)
{
    static DWORD tried;
    if ((!g_audio_pcm || !g_audio_ctrl) && (!tried || GetTickCount() - tried >= 1000)) {
        HMODULE a = GetModuleHandleW(L"akboost.dll");
        tried = GetTickCount() | 1;
        if (a) {
            g_audio_pcm = (t_audio_pcm)(void *)GetProcAddressW(a, L"akb_audio_pcm");
            g_audio_ctrl = (t_audio_ctrl)(void *)GetProcAddressW(a, L"akb_audio_ctrl");
        }
    }
    return g_audio_pcm && g_audio_ctrl;
}

/* Payload bytes [p->pos, p->pos + take) of a type-7 message with PCM, at b */
static void audio_tap(Parser *p, BYTE *b, DWORD take)
{
    DWORD pos = p->pos, end = pos + take, start;

    if (pos <= 8 && end > 8) {
        p->dec = rd32(p->cap); /* bytes 0..end are in cap by now */
        p->at = b[8 - pos];
        b[8 - pos] = 0x5A;
        p->audio = audio_player();
    }
    start = pos > 12 ? pos : 12;
    if (p->audio && end > start)
        g_audio_pcm(p->dec, p->at, b + (start - pos), end - start);
}

static void feed(Parser *p, int dir, BYTE *b, DWORD n)
{
    while (n) {
        if (p->hn < 16) {
            DWORD take = 16 - p->hn < n ? 16 - p->hn : n;
            memcpy(p->hdr + p->hn, b, take);
            p->hn += take;
            b += take;
            n -= take;
            if (p->hn < 16)
                return;
            p->len = rd32(p->hdr + 4);
            p->type = rd32(p->hdr + 8);
            if (rd32(p->hdr) != MAGIC || p->len > 0x1000000) {
                /* Out of sync: slide one byte and look again */
                memmove(p->hdr, p->hdr + 1, 15);
                p->hn = 15;
                continue;
            }
            p->need = p->len;
            p->capn = 0;
            p->pos = 0;
            p->audio = FALSE;
        } else {
            DWORD take = p->need < n ? p->need : n;
            if (p->capn < CAP) {
                DWORD c = CAP - p->capn < take ? CAP - p->capn : take;
                memcpy(p->cap + p->capn, b, c);
                p->capn += c;
            }
            if (dir == 0 && p->type == 7 && p->len > 16)
                audio_tap(p, b, take);
            if (dir == 0 && p->type == 18) /* paired list: may be longer than CAP */
                dev_list_bytes(p->pos, b, take);
            if (dir == 0 && p->type == 25)
                dongle_settings_bytes(p->pos, b, take);
            if (dir == 0 && p->type == 153)
                dongle_file_bytes(p->pos, b, take, p->len);
            p->pos += take;
            p->need -= take;
            b += take;
            n -= take;
        }
        if (p->hn == 16 && !p->need) {
            if (dir == 0 && p->type == 1)
                g_open_reply = TRUE;
            /* Audio control "output start" (1) for the main/media stream
               (audioType 1): a 12-byte header {decType, volume, audioType}
               and a 1-byte command. */
            if (dir == 0 && p->type == 7 && p->capn == 13 && p->cap[12] == 1 && p->cap[8] == 1)
                g_media_start = TRUE;
            if (dir == 0 && p->type == 7 && p->len > 16)
                g_last_pcm = GetTickCount();
            if (dir == 0 && p->type == 7 && p->capn == 13) {
                call_on_audio_ctrl(p->cap[12]);
                if (audio_player())
                    g_audio_ctrl(rd32(p->cap), rd32(p->cap + 8), p->cap[12]);
            }
            /* AUDIO_INPUT_CONFIG (3): the mic format for uploads = decType. */
            if (dir == 0 && p->type == 7 && p->capn == 13 && p->cap[12] == 3)
                mic_on_input_config(rd32(p->cap));
            /* Commands 1 / 2 from the dongle: start / stop mic recording. */
            if (dir == 0 && p->type == 8 && p->capn >= 4 && rd32(p->cap) <= 2)
                mic_on_command(rd32(p->cap));
            /* Command 3 = RequestHostUI: the user tapped Android Auto's
               "exit to car" icon. */
            if (dir == 0 && p->type == 8 && p->capn >= 4 && p->cap[0] == 3 && !p->cap[1] && !p->cap[2] && !p->cap[3])
                g_hostui_tick = GetTickCount() | 1;
            conn_on_msg(dir, p->type, p->cap, p->capn, p->len);
            dongle_on_msg(dir, p->type, p->cap, p->capn);
            if (dir == 0)
                dev_on_msg(p->type, p->cap, p->capn, p->len);
            if (g_usb)
                g_usb(dir, p->type, p->len, p->cap, p->capn);
            p->hn = 0;
        }
    }
}

/* bump the dongle's CreateThread to priority 248 to prevent starvation */
#define REAL_HOST_RECV_RVA 0x10E4
#define REAL_IAT_RVA 0xA000
#define REAL_IAT_SLOTS (0xC4 / 4)
#define REAL_THREAD_PRIO 248
static BOOL g_real_hooked;

static HANDLE WINAPI real_create_thread(LPSECURITY_ATTRIBUTES sa, DWORD stack, LPTHREAD_START_ROUTINE fn, LPVOID arg,
                                        DWORD flags, LPDWORD tid)
{
    HANDLE h = CreateThread(sa, stack, fn, arg, flags, tid);
    if (h && CeSetThreadPriority(h, REAL_THREAD_PRIO) && g_event)
        g_event("libusb timer thread -> priority 248", REAL_THREAD_PRIO, 0);
    return h;
}

static void hook_real_threads(HMODULE m)
{
    DWORD *iat = (DWORD *)((BYTE *)GetProcAddressW(m, L"host_recv") - REAL_HOST_RECV_RVA + REAL_IAT_RVA);
    DWORD ct = (DWORD)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"CreateThread");
    int i;
    for (i = 0; i < REAL_IAT_SLOTS; i++)
        if (iat[i] == ct) {
            iat[i] = (DWORD)real_create_thread;
            g_real_hooked = TRUE;
            return;
        }
}

static BOOL load_real(void)
{
    WCHAR path[MAX_PATH], *s;
    HMODULE m;

    if (r_init)
        return TRUE;
    GetModuleFileNameW(GetModuleHandleW(L"libBoxUSB.dll"), path, MAX_PATH);
    s = wcsrchr(path, L'\\');
    wcscpy(s ? s + 1 : path, L"libBoxUSB_real.dll");
    if (!(m = LoadLibraryW(path)))
        return FALSE;
    hook_real_threads(m);
    r_init = (t_init)(void *)GetProcAddressW(m, L"host_init");
    r_close = (t_close)(void *)GetProcAddressW(m, L"host_close");
    r_send = (t_send)(void *)GetProcAddressW(m, L"host_send");
    r_recv = (t_recv)(void *)GetProcAddressW(m, L"host_recv");
    return r_init && r_close && r_send && r_recv;
}

static void attach_diag(void)
{
    if (!g_usb) {
        g_event = (akd_usb_event_fn)(void *)akd_get(L"akd_usb_event");
        g_usb = (akd_usb_fn)(void *)akd_get(L"akd_usb");
    }
}

__declspec(dllexport) void akb_focus_start(void)
{
    attach_diag();
    conn_focus_start();
    dongle_watch_start(TRUE);
}

BOOL WINAPI DllMain(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        InitializeCriticalSection(&g_tx_cs);
        dev_init();
        QueryPerformanceFrequency(&g_qpf);
    } else if (reason == DLL_PROCESS_DETACH && g_rac_route) {
        if (g_rac_release)
            g_rac_release(g_rac_route);
        if (g_rac_release_id)
            g_rac_release_id(g_rac_client);
    }
    return TRUE;
}

__declspec(dllexport) int host_init(void)
{
    DWORD t0 = now_us();
    int r;

    if (!load_real())
        return -1;
    {
        static BOOL pinned;
        WCHAR self[MAX_PATH];
        if (!pinned && GetModuleFileNameW(GetModuleHandleW(L"libBoxUSB.dll"), self, MAX_PATH)) {
            pinned = LoadLibraryW(self) != NULL;
        }
    }
    attach_diag();
    if (!g_real_hooked && g_event)
        g_event("libBoxUSB_real: CreateThread import not found; libusb timer thread stays at 251", 0, 0);
    conn_start();
    dongle_watch_start(FALSE);
    r = r_init();
    EnterCriticalSection(&g_tx_cs);
    drop_queued();
    g_link = r >= 0;
    LeaveCriticalSection(&g_tx_cs);
    memset(&g_rx, 0, sizeof(g_rx));
    memset(&g_tx, 0, sizeof(g_tx));
    rxf_reset(&g_rxf);
    dongle_host_up(r >= 0);
    if (g_event)
        g_event("host_init", r, now_us() - t0);
    return r;
}

__declspec(dllexport) int host_close(void)
{
    int r;
    if (!load_real())
        return -1;
    EnterCriticalSection(&g_tx_cs);
    g_link = FALSE;
    drop_queued();
    LeaveCriticalSection(&g_tx_cs);
    conn_session_end("dongle link closed");
    dev_link_down();
    dongle_host_up(FALSE);
    r = r_close();
    if (g_event)
        g_event("host_close", r, 0);
    return r;
}

/* Commands injected by akboost (car buttons -> phone), sent only at message
   boundaries of AutoKit's own outgoing stream so they never split one of its
   messages. Caller holds g_tx_cs */
#define MAX_PENDING 16
#define CMD_HEADER "\xAA\x55\xAA\x55\x04\0\0\0\x08\0\0\0\xF7\xFF\xFF\xFF" /* magic, len 4, type 8 (Command), ~8 */
static DWORD g_pending[MAX_PENDING];
static int g_npending;

/* Whole messages from mic.c (microphone PCM), same rules */
#define MAX_RAW 12
static BYTE *g_raw[MAX_RAW];
static DWORD g_rawlen[MAX_RAW];
static int g_nraw;

/* Caller holds g_tx_cs */
static void drop_queued(void)
{
    while (g_nraw)
        free(g_raw[--g_nraw]);
    g_npending = 0;
}

static void dropped(DWORD what)
{
    static DWORD last;
    if (g_event && GetTickCount() - last > 5000) {
        last = GetTickCount();
        g_event("send dropped: dongle link closed", (int)what, 0);
    }
}

static void flush_pending(void)
{
    while (g_nraw && g_tx.hn == 0 && r_send) {
        int i;
        r_send(g_raw[0], g_rawlen[0], 1000);
        free(g_raw[0]);
        for (i = 1; i < g_nraw; i++) {
            g_raw[i - 1] = g_raw[i];
            g_rawlen[i - 1] = g_rawlen[i];
        }
        g_nraw--;
    }
    while (g_npending && g_tx.hn == 0 && r_send) {
        BYTE msg[20];
        DWORD cmd = g_pending[0];
        int i;
        memcpy(msg, CMD_HEADER, 16);
        msg[16] = (BYTE)cmd;
        msg[17] = (BYTE)(cmd >> 8);
        msg[18] = (BYTE)(cmd >> 16);
        msg[19] = (BYTE)(cmd >> 24);
        r_send(msg, sizeof(msg), 1000);
        if (g_usb)
            g_usb(1, 8, 4, msg + 16, 4);
        for (i = 1; i < g_npending; i++)
            g_pending[i - 1] = g_pending[i];
        g_npending--;
    }
}

void akb_send_raw(const BYTE *msg, DWORD len)
{
    BYTE *c;
    EnterCriticalSection(&g_tx_cs);
    if (!g_link) {
        LeaveCriticalSection(&g_tx_cs);
        dropped(len >= 12 ? rd32(msg + 8) : 0);
        return;
    }
    if (!(c = malloc(len))) {
        LeaveCriticalSection(&g_tx_cs);
        return;
    }
    memcpy(c, msg, len);
    if (g_nraw == MAX_RAW) {
        /* AutoKit stuck mid-message: drop the oldest audio */
        free(g_raw[0]);
        memmove(g_raw, g_raw + 1, sizeof(g_raw[0]) * (MAX_RAW - 1));
        memmove(g_rawlen, g_rawlen + 1, sizeof(g_rawlen[0]) * (MAX_RAW - 1));
        g_nraw--;
    }
    g_raw[g_nraw] = c;
    g_rawlen[g_nraw++] = len;
    flush_pending();
    LeaveCriticalSection(&g_tx_cs);
}

/* Queue a CarlinKit Command for the dongle */
__declspec(dllexport) void akb_send_command(DWORD cmd)
{
    EnterCriticalSection(&g_tx_cs);
    if (!g_link) {
        LeaveCriticalSection(&g_tx_cs);
        dropped(cmd);
        return;
    }
    if (g_npending < MAX_PENDING)
        g_pending[g_npending++] = cmd;
    flush_pending();
    LeaveCriticalSection(&g_tx_cs);
}

__declspec(dllexport) int host_send(const void *buf, unsigned len, unsigned timeout)
{
    DWORD t0 = now_us();
    int r;

    if (!load_real())
        return -1;
    EnterCriticalSection(&g_tx_cs);
    if (!g_link) {
        LeaveCriticalSection(&g_tx_cs);
        return -1;
    }
    /* AutoKit's mic choice (Command 15 = dongle mic) rewritten to the car's
       or phone's, wherever it falls in the stream (mic.c) */
    buf = mic_tx_filter(buf, len);
    if (len == 20 && g_tx.hn == 0 && !memcmp(buf, CMD_HEADER, 16) && rd32((const BYTE *)buf + 16) == 1002 &&
        conn_block_connect()) {
        /* Phone disconnected Android Auto itself: don't reconnect until the
           user opens AutoKit (conn.c). Pretend it was sent */
        LeaveCriticalSection(&g_tx_cs);
        if (g_event)
            g_event("conn: AutoKit's 1002 held back (phone disconnected by the user)", 1002, 0);
        return (int)len;
    }
    r = r_send(buf, len, timeout);
    if (r > 0) {
        feed(&g_tx, 1, (BYTE *)buf, (DWORD)r); /* only read on this side */
        flush_pending();
    }
    LeaveCriticalSection(&g_tx_cs);
    if (r < 0 && g_event)
        g_event("host_send error", r, now_us() - t0);
    return r;
}

/* A pause in dongle data while phone audio was flowing, for the log.
   At most 30 a minute. */
static void rx_gap(DWORD gap, DWORD away)
{
    static DWORD t0, n;
    WCHAR w[160];
    DWORD now = GetTickCount();
    if (now - t0 >= 60000) {
        t0 = now;
        n = 0;
    }
    if (++n > 30)
        return;
    _snwprintf(w, 159, L"AKD usb rx: nothing for %lu ms during playback, reader away %lu ms of it (%ls)\r\n", gap,
               away, away * 2 > gap ? L"SYNC side" : L"dongle/link side");
    w[159] = 0;
    OutputDebugStringW(w);
}

static int recv_feed(BYTE *buf, int len, unsigned timeout)
{
    static BYTE *stage;
    static int stage_n;
    static BOOL direct; /* not filtering */
    int r;
    unsigned o;
    if (!stage && !direct && len > 0) {
        if (dongle_log_on() && (stage = malloc(len)) != NULL)
            stage_n = len;
        else
            direct = TRUE;
        dongle_rxf(!direct);
    }
    if (direct || len <= 0) {
        r = r_recv(buf, len, timeout);
        if (r > 0)
            feed(&g_rx, 0, buf, (DWORD)r);
        return r;
    }
    if (g_rxf.qn)
        return (int)rxf_drain(&g_rxf, buf, (unsigned)len);
    if (len > stage_n) {
        BYTE *s = malloc(len);
        if (s) {
            free(stage);
            stage = s;
            stage_n = len;
        } else {
            len = stage_n;
        }
    }
    do {
        int want = dongle_drop_log();
        r = r_recv(stage, len, timeout);
        if (r <= 0)
            return r;
        feed(&g_rx, 0, stage, (DWORD)r);
        o = rxf_run(&g_rxf, stage, (unsigned)r, buf, (unsigned)len, want, 153);
    } while (!o);
    return (int)o;
}

/* Only AutoKit's single reader thread calls this, so g_rx needs no lock */
__declspec(dllexport) int host_recv(void *buf, int len, unsigned timeout)
{
    static DWORD rx_ok, rx_ret, rx_away, reader;
    DWORD t0 = now_us(), t;
    int r;

    if (!load_real())
        return -1;
    if (GetCurrentThreadId() != reader) {
        /* A new session's reader. It feeds both audio and video: keep it
           above the decoder (251) so bursts are drained on time */
        reader = GetCurrentThreadId();
        rx_ok = rx_ret = rx_away = 0;
        if (CeGetThreadPriority(GetCurrentThread()) > 249) {
            CeSetThreadPriority(GetCurrentThread(), 249);
            if (g_event)
                g_event("usb reader thread -> priority 249", 249, 0);
        }
    }
    t = GetTickCount();
    if (rx_ret)
        rx_away += t - rx_ret;
    r = recv_feed((BYTE *)buf, len, timeout);
    rx_ret = GetTickCount();
    if (r > 0) {
        if (rx_ok && rx_ret - rx_ok >= 300 && g_last_pcm && (int)(rx_ok - g_last_pcm) < 500)
            rx_gap(rx_ret - rx_ok, rx_away);
        rx_ok = rx_ret;
        rx_away = 0;
    }
    if (g_hostui_tick && GetTickCount() - g_hostui_tick > 1500) {
        /* If AutoKit didn't hide itself for RequestHostUI, hide its window:
           akstart then exits and AppRunner shows Ford's menu */
        HWND w = FindWindowW(L"AutoPlay", NULL);
        g_hostui_tick = 0;
        if (w && IsWindowVisible(w))
            ShowWindow(w, SW_HIDE);
    }
    if (g_media_start) {
        g_media_start = FALSE;
        if (conn_route_allowed())
            media_route();
    }
    if (g_open_reply) {
        /* The official Android AutoKit sends Command 23 ("audio over USB")
           right after the dongle's Open reply; this WinCE build never does,
           so the dongle keeps phone audio on its own Bluetooth link and the
           car hears nothing. An "audiobt" file selects 22 (Bluetooth) */
        WCHAR path[MAX_PATH], *sl;
        g_open_reply = FALSE;
        GetModuleFileNameW(GetModuleHandleW(L"libBoxUSB.dll"), path, MAX_PATH);
        sl = wcsrchr(path, L'\\');
        wcscpy(sl ? sl + 1 : path, L"audiobt");
        akb_send_command(GetFileAttributesW(path) != 0xFFFFFFFF ? 22 : 23);
        if (mic_mode_command())
            akb_send_command(mic_mode_command()); /* microphone, see host_send */
        dongle_open_reply();
    }
    else if (r < 0) {
        if (r != -1)
            conn_session_end("dongle link error");
        if (g_event)
            g_event("host_recv error", r, now_us() - t0);
    }
    return r;
}
