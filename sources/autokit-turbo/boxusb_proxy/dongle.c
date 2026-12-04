/*
 * The dongle itself: when it shows up on SYNC's USB, how long each connect
 * phase takes, its settings, and (debug builds) its own log.
 */
#include <windows.h>
#include <stdio.h>
#include "akt_files.h"
#include "akt_stick.h"

void akb_send_raw(const BYTE *msg, DWORD len);

#define WATCH_MS 500
#define NUDGE_AFTER_MS 5000
#define NUDGE_GAP_MS 5000
#define NUDGE_MAX 3
#define SETTINGS_MAX 1024
#define LOG_AFTER_VIDEO_MS 30000
#define LOG_AFTER_INIT_MS 90000
#define LOG_WAIT_MS 15000
#define LOG_MAX (4u << 20)
#define T_LOG 153  /* dongle -> host: file upload (SendFile's type) */
#define T_DEBUG 0x88
#define LOG_TOGGLE L"HaveBackCarBug"
#define TOGGLE_EVERY 4 /* watch ticks */

typedef struct {
    DWORD dwSize;
    HANDLE hDevice, hParentDevice;
    WCHAR szLegacyName[6];
    WCHAR szDeviceKey[MAX_PATH], szDeviceName[MAX_PATH], szBusName[MAX_PATH];
} DEVINFO;
typedef HANDLE (*t_FindFirstDevice)(int, LPCVOID, DEVINFO *);
typedef BOOL (*t_FindClose)(HANDLE);

static volatile BOOL g_up;     /* AutoKit has the dongle open (host_init .. host_close) */
static volatile LONG g_inits;  /* host_init calls */
static volatile LONG g_watch;
static DWORD g_t_start;        /* ~AutoKit start; 0 = unknown */
static DWORD g_t_init;         /* host_init of this attach */
static DWORD g_seen;           /* timeline phases logged this attach */
static int g_opens_tx, g_opens_rx;
static char g_json[SETTINGS_MAX + 1];
static DWORD g_json_n;

static int g_toggle = -1;       /* the watch thread's last look at LOG_TOGGLE */
static volatile int g_rxf = -1; /* read filter: -1 no read yet, 0 off (never ask for the log), 1 on */
static volatile LONG g_log_enabled; /* told the dongle this attach */
static volatile DWORD g_log_due;  /* when to ask for the log (0 = not scheduled) */
static volatile DWORD g_log_asked; /* when it was asked for (0 = not outstanding) */
static volatile BOOL g_want;    /* drop type-153 messages from AutoKit's stream */
static volatile int g_log_got;  /* uploads received for the outstanding request */
static BYTE *g_log;
static DWORD g_log_n, g_log_len;

static void dlog(const char *fmt, ...)
{
    char a[SETTINGS_MAX + 160];
    WCHAR w[SETTINGS_MAX + 160];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = _vsnprintf(a, sizeof(a) - 3, fmt, ap);
    va_end(ap);
    if (n < 0 || n > (int)sizeof(a) - 3)
        n = sizeof(a) - 3;
    a[n++] = '\r';
    a[n++] = '\n';
    a[n] = 0;
    MultiByteToWideChar(CP_UTF8, 0, a, -1, w, sizeof(w) / sizeof(*w));
    OutputDebugStringW(w);
}

static DWORD rd32(const BYTE *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
}

static void wr32(BYTE *p, DWORD v)
{
    p[0] = (BYTE)v;
    p[1] = (BYTE)(v >> 8);
    p[2] = (BYTE)(v >> 16);
    p[3] = (BYTE)(v >> 24);
}

static DWORD put_hdr(BYTE *m, DWORD type, DWORD len)
{
    wr32(m, 0x55AA55AAu);
    wr32(m + 4, len);
    wr32(m + 8, type);
    wr32(m + 12, ~type);
    return 16;
}

static void send_debug_test(DWORD sub)
{
    BYTE m[20];
    put_hdr(m, T_DEBUG, 4);
    wr32(m + 16, sub);
    akb_send_raw(m, sizeof(m));
}

/* SendFile (153): u32 path size incl. NUL, path, u32 data size, data */
static void send_file(const char *path, const BYTE *data, DWORD n)
{
    BYTE m[16 + 4 + 64 + 4 + 16];
    DWORD pl = (DWORD)strlen(path) + 1, o;
    if (pl > 64 || n > 16)
        return;
    o = put_hdr(m, T_LOG, 4 + pl + 4 + n);
    wr32(m + o, pl);
    memcpy(m + o + 4, path, pl);
    o += 4 + pl;
    wr32(m + o, n);
    memcpy(m + o + 4, data, n);
    akb_send_raw(m, o + 4 + n);
}

BOOL dongle_log_on(void)
{
    return akt_has(GetModuleHandleW(L"libBoxUSB.dll"), LOG_TOGGLE);
}

/* recv_feed's first read: whether it filters */
void dongle_rxf(BOOL on)
{
    g_rxf = on;
    if (!on && dongle_log_on())
        dlog("AKD usb dongle log: no memory for the read filter; not asking for the dongle's log");
}

static void enable_log(const char *why)
{
    static const BYTE one[4] = { 1, 0, 0, 0 };
    if (InterlockedExchange(&g_log_enabled, 1))
        return;
    send_file("/etc/log_file", one, sizeof(one));
    send_debug_test(1);
    dlog("AKD usb dongle log: enabled on the dongle (/etc/log_file, CMD_DEBUG_TEST 1)%s", why);
}

BOOL dongle_drop_log(void)
{
    return g_want;
}

static BOOL cbx_present(void)
{
    static t_FindFirstDevice ffd;
    static t_FindClose fc;
    static BOOL looked;
    DEVINFO di;
    HANDLE h;
    if (!looked) {
        HMODULE c = GetModuleHandleW(L"coredll.dll");
        looked = TRUE;
        ffd = (t_FindFirstDevice)(void *)GetProcAddressW(c, L"FindFirstDevice");
        fc = (t_FindClose)(void *)GetProcAddressW(c, L"FindClose");
        if (!ffd || !fc)
            dlog("AKD usb dongle: FindFirstDevice unavailable; no attach watch");
    }
    if (!ffd || !fc)
        return FALSE;
    memset(&di, 0, sizeof(di));
    di.dwSize = sizeof(di);
    if ((h = ffd(0 /* DeviceSearchByLegacyName */, L"CBX*", &di)) == INVALID_HANDLE_VALUE)
        return FALSE;
    fc(h);
    return TRUE;
}

static void nudge(int n, DWORD attached_ms)
{
    HANDLE in = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"box_plugin");
    HANDLE out = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"box_plugout");
    if (out) {
        ResetEvent(out);
        CloseHandle(out);
    }
    if (in) {
        SetEvent(in);
        CloseHandle(in);
    }
    dlog("AKD usb dongle: attached %lu ms and AutoKit hasn't opened it; box_plugin set again (%d/%d)%s", attached_ms,
         n, NUDGE_MAX, in ? "" : " - event missing");
}

static DWORD since_start(DWORD now)
{
    return g_t_start ? now - g_t_start : 0;
}

static void log_tick(DWORD now)
{
    if (g_log_asked && now - g_log_asked >= LOG_WAIT_MS) {
        /* uploads are dropped from AutoKit's stream for the whole window */
        g_want = FALSE;
        g_log_asked = 0;
        if (!g_log_got)
            dlog("AKD usb dongle log: no reply in %d s (logging starts with the dongle's next boot after it is "
                 "enabled)", LOG_WAIT_MS / 1000);
    }
    if (g_up && g_log_due && (int)(now - g_log_due) >= 0 && g_rxf == 1) {
        g_log_due = 0;
        g_log_got = 0;
        g_want = TRUE;
        g_log_asked = now | 1;
        send_debug_test(2);
        dlog("AKD usb dongle log: requested");
    }
}

/* A switch-off lets an outstanding request finish */
static void toggle_tick(DWORD now)
{
    int on = dongle_log_on();
    if (on == g_toggle)
        return;
    g_toggle = on;
    dlog("AKD usb dongle log: %s in Car Auto Settings", on ? "on" : "off");
    if (!on) {
        g_log_due = 0;
        return;
    }
    if (g_up && g_opens_rx)
        enable_log(" (switched on)");
    if (g_rxf == 0)
        dlog("AKD usb dongle log: fetched from AutoKit's next start (the read filter is set up at its first read)");
    else if (g_up && !g_log_due && !g_log_asked)
        g_log_due = (now + LOG_AFTER_VIDEO_MS) | 1;
}

static DWORD WINAPI watch_thread(LPVOID arg)
{
    BOOL was = FALSE;
    DWORD since = 0, last_nudge = 0, ticks = 0;
    LONG inits = 0;
    int nudges = 0;
    (void)arg;
    for (;;) {
        DWORD now = GetTickCount();
        BOOL here = cbx_present();
        if (here != was) {
            dlog("AKD usb dongle: CBX0: %s, %lu ms after AutoKit start%s", here ? "attached" : "detached",
                 since_start(now), g_t_start ? "" : " (start unknown)");
            was = here;
            since = now;
            nudges = 0;
            inits = g_inits;
        }
        if (here && !g_up && g_inits == inits && nudges < NUDGE_MAX && now - since >= NUDGE_AFTER_MS &&
            (!last_nudge || now - last_nudge >= NUDGE_GAP_MS)) {
            last_nudge = now;
            nudge(++nudges, now - since);
        }
        if (!(ticks++ % TOGGLE_EVERY))
            toggle_tick(now);
        log_tick(now);
        Sleep(WATCH_MS);
    }
    return 0;
}

/* from_akboost: akboost calls 3 s after AutoKit's start */
void dongle_watch_start(BOOL from_akboost)
{
    HANDLE h;
    if (InterlockedExchange(&g_watch, 1))
        return;
    g_t_start = from_akboost ? (GetTickCount() - 3000) | 1 : 0;
    if ((h = CreateThread(NULL, 0, watch_thread, NULL, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
        CloseHandle(h);
    }
}

void dongle_host_up(BOOL up)
{
    g_up = up;
    g_want = FALSE;
    g_log_asked = 0;
    if (!up)
        return;
    InterlockedIncrement(&g_inits);
    g_t_init = GetTickCount();
    g_seen = 0;
    g_opens_tx = g_opens_rx = 0;
    g_json_n = 0;
    g_log_enabled = 0;
    g_log_due = g_rxf != 0 && dongle_log_on() ? (g_t_init + LOG_AFTER_INIT_MS) | 1 : 0;
    free(g_log);
    g_log = NULL;
    if (g_t_start)
        dlog("AKD usb timeline: host_init, %lu ms after AutoKit start", g_t_init - g_t_start);
    else
        dlog("AKD usb timeline: host_init");
}

static void phase(int bit, const char *what)
{
    if (bit >= 0) {
        if (g_seen & (1u << bit))
            return;
        g_seen |= 1u << bit;
    }
    dlog("AKD usb timeline: +%lu ms %s", GetTickCount() - g_t_init, what);
}

/* type 25 from the dongle (the capture buffer stops at 512) */
void dongle_settings_bytes(DWORD pos, const BYTE *b, DWORD n)
{
    if (pos == 0)
        g_json_n = 0;
    if (g_json_n != pos || pos >= SETTINGS_MAX)
        return;
    if (n > SETTINGS_MAX - pos)
        n = SETTINGS_MAX - pos;
    memcpy(g_json + pos, b, n);
    g_json_n = pos + n;
}

/* type 153 from the dongle: its log, when asked for */
void dongle_file_bytes(DWORD pos, const BYTE *b, DWORD n, DWORD len)
{
    if (pos == 0) {
        free(g_log);
        g_log = NULL;
        g_log_n = 0;
        g_log_len = len;
        if (g_log_asked && len && (g_log = malloc(len < LOG_MAX ? len : LOG_MAX)) == NULL)
            dlog("AKD usb dongle log: no memory for %lu bytes", len);
    }
    if (!g_log || pos != g_log_n || pos >= LOG_MAX)
        return;
    if (n > LOG_MAX - pos)
        n = LOG_MAX - pos;
    memcpy(g_log + pos, b, n);
    g_log_n = pos + n;
}

typedef struct {
    BYTE *b;
    DWORD n, len;
    int seq;
} LogBuf;

static DWORD WINAPI save_thread(LPVOID arg)
{
    LogBuf *lb = arg;
    BYTE *b = lb->b, *d = b;
    DWORD n = lb->n, len = lb->len, w = 0;
    WCHAR stick[MAX_PATH], path[MAX_PATH];
    char u8[MAX_PATH * 3];
    SYSTEMTIME st;
    HANDLE h;
    /* a SendFile-style wrapper (path, size) if there is one */
    if (n >= 8 && rd32(b) >= 2 && rd32(b) <= 128 && 8 + rd32(b) <= n && b[4] == '/' && !b[4 + rd32(b) - 1]) {
        DWORD dn = rd32(b + 4 + rd32(b));
        d = b + 8 + rd32(b);
        if (dn < n - (DWORD)(d - b))
            n = dn + (DWORD)(d - b);
    }
    GetLocalTime(&st);
    if (!akt_find_stick(stick)) {
        dlog("AKD usb dongle log: %lu bytes received, no stick to save them on", len);
    } else {
        _snwprintf(path, MAX_PATH, L"%s\\akdongle-%04u%02u%02u-%02u%02u%02u-%d.log", stick, st.wYear, st.wMonth,
                   st.wDay, st.wHour, st.wMinute, st.wSecond, lb->seq);
        path[MAX_PATH - 1] = 0;
        h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            WriteFile(h, d, n - (DWORD)(d - b), &w, NULL);
            CloseHandle(h);
        }
        WideCharToMultiByte(CP_UTF8, 0, path, -1, u8, sizeof(u8), NULL, NULL);
        dlog("AKD usb dongle log: %lu bytes%s -> %s (%lu written)", len, len > LOG_MAX ? " (first 4 MB kept)" : "",
             u8, w);
    }
    free(b);
    free(lb);
    return 0;
}

void dongle_on_msg(int dir, DWORD type, const BYTE *cap, DWORD capn)
{
    char s[64];
    if (!g_up)
        return;
    if (dir == 1) {
        if (type == 1 && ++g_opens_tx <= 4) {
            _snprintf(s, sizeof(s), "AutoKit Open #%d", g_opens_tx);
            phase(-1, s);
        }
        return;
    }
    switch (type) {
    case 1:
        if (++g_opens_rx <= 4) {
            _snprintf(s, sizeof(s), "dongle Open reply #%d", g_opens_rx);
            phase(-1, s);
        }
        break;
    case 2:
        _snprintf(s, sizeof(s), "Plugged: phone session up (type %lu)", capn >= 4 ? rd32(cap) : 0);
        phase(0, s);
        break;
    case 3:
        if (capn >= 4 && rd32(cap) < 16) {
            _snprintf(s, sizeof(s), "Phase %lu", rd32(cap));
            phase(16 + (int)rd32(cap), s);
        }
        break;
    case 6:
        if (!(g_seen & 2) && g_log_due)
            g_log_due = (GetTickCount() + LOG_AFTER_VIDEO_MS) | 1;
        phase(1, "first video");
        break;
    case 35:
        phase(2, "phone Bluetooth address (35)");
        break;
    case 25:
        if (g_json_n && strstr(g_json, "\"uuid\"") && !(g_seen & (1u << 3))) {
            g_seen |= 1u << 3;
            g_json[g_json_n] = 0;
            dlog("AKD usb dongle settings: %s", g_json);
        }
        g_json_n = 0;
        break;
    case T_LOG:
        if (g_log_asked) {
            LogBuf *lb;
            HANDLE h;
            g_log_got++;
            if (!g_log || !g_log_n) {
                dlog("AKD usb dongle log: empty (logging starts with the dongle's next boot after it is enabled)");
            } else if ((lb = malloc(sizeof(*lb))) != NULL) {
                lb->b = g_log;
                lb->n = g_log_n;
                lb->len = g_log_len;
                lb->seq = g_log_got;
                if ((h = CreateThread(NULL, 0, save_thread, lb, 0, NULL)) != NULL) {
                    g_log = NULL; /* save_thread frees it */
                    CloseHandle(h);
                } else {
                    free(lb);
                }
            }
        }
        break;
    case 8:
        if (capn < 4)
            break;
        switch (rd32(cap)) {
        case 1000: phase(4, "SupportWifi (1000)"); break;
        case 1001: phase(5, "SupportAutoConnect (1001)"); break;
        case 1003: phase(6, "scanning (1003)"); break;
        case 1004: phase(7, "phone found (1004)"); break;
        case 1005: phase(-1, "phone not found (1005)"); break;
        case 1006: phase(-1, "connect failed (1006)"); break;
        case 1007: phase(8, "phone Bluetooth connected (1007)"); break;
        case 1009: phase(9, "phone on the dongle's WiFi (1009)"); break;
        }
        break;
    }
}

/* After each Open reply from the dongle */
void dongle_open_reply(void)
{
    if (g_up && !g_log_enabled && dongle_log_on())
        enable_log("");
}
