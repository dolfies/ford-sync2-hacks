/*
 * Car buttons -> Android Auto / CarPlay.
 *
 * SYNC 2's button driver (VNIButtonSvc) publishes every bezel and steering
 * wheel key on Ford's Event Manager as message 11001 + key (group 11), with
 * byte 0 bit 0 = pressed. While AutoKit is in front, keyblock.c's akbtn
 * driver renumbers presses to 199xxx so only we see them.
 *
 * While AutoKit's window is in front, mapped keys are sent to the dongle as
 * CarlinKit commands:
 *   Seek-/Seek+        205 previous / 204 next track; on the steering wheel
 *                      during a call: answer (300) / decline or hang up (301)
 *   Phone              during a call: tap = answer, hold = hang up
 *   Send / End         answer / decline or hang up (11049 / 11050)
 *   Tune knob -/+      100 / 101 (rotary left / right)
 *   Arrows             100 left, 101 right, 102 up, 103 down
 *   OK                 104 select down, 105 select up
 *   Source             tap = select; hold >= 0.7 s = home (200)
 *   Sound              play/pause (203)
 *   Push-to-talk       5 + 6 voice button (Google Assistant / Siri)
 *   CD Eject           tap = exit to SYNC; hold >= 1.5 s = close AutoKit
 *
 * Every key press is logged as "AKD keys: ..." so unknown keys can be found.
 */
#include <windows.h>
#include <stdio.h>
#include "akt_files.h"

/* CE message queues */
typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} MSGQUEUEOPTIONS;
#define MSGQUEUE_NOPRECOMMIT 1
HANDLE WINAPI CreateMsgQueue(LPCWSTR, MSGQUEUEOPTIONS *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);

#define EXIT_CMD (-1)
#define SELECT_CMD (-2) /* 104 + 105, sent on release */
#define VOICE_CMD (-3)  /* 5 + 6 */
#define SEEK_PREV_CMD (-4) /* 205, or answer a call from the steering wheel */
#define SEEK_NEXT_CMD (-5) /* 204, or decline / hang up a call from the steering wheel */
#define PHONE_CMD (-6)     /* call: tap = answer, hold = hang up */
#define ANSWER_CMD (-7)    /* answer a call */
#define END_CMD (-8)       /* decline / hang up a call */
#define SELECT_HOME_CMD (-9) /* tap = select (104 + 105), hold = home (200) */
#define HOLD_HOME_MS 700   /* also the Phone hold that hangs up */
#define HOLD_CLOSE_MS 1500 /* Eject */
#define AFTER_HOLD_IGNORE_MS 1500 /* a tap this soon after a hold is ignored */
#define CLOSE_MIN_MS 2500  /* libBoxUSB's Ford UI re-shows (last at 2.2 s) */
#define CLOSE_MAX_MS 10000 /* keys never came up */
#define CALL_ACCEPT 300
#define CALL_REJECT 301
#define MAX_MAP 64

typedef BOOL (*t_EVMSubscribe)(HANDLE, DWORD);
typedef BOOL (*t_EVMUnsubscribe)(HANDLE, DWORD);
typedef void (*t_send)(DWORD);
typedef BOOL (*t_EVMWritePubQ)(const void *);
typedef BOOL (*t_DPGet)(LPCWSTR, DWORD *);
typedef BOOL (*t_DPSet)(LPCWSTR, DWORD);

#define PTT_VCA 0x28   /* Ford voice owns push-to-talk */
#define PTT_OURS 0x31  /* our own override value: btphone (0x20) and the reverse camera (0x42)
                          reset only theirs */
static t_EVMWritePubQ g_pub;
static t_DPGet g_dpget;
static t_DPSet g_dpset;
static BOOL g_ptt_ours;

typedef struct { DWORD id; int cmd; } Map;

static Map g_map[MAX_MAP] = {
    { 11006, SEEK_PREV_CMD }, { 11007, SEEK_NEXT_CMD }, /* seek (bezel, or SWC on some cars) */
    { 11077, SEEK_PREV_CMD }, { 11078, SEEK_NEXT_CMD }, /* steering-wheel seek (resistor ladder) */
    { 11012, PHONE_CMD },                         /* phone */
    { 11049, ANSWER_CMD }, { 11050, END_CMD },    /* send / end */
    { 11054, 101 }, { 11055, 100 },               /* tune knob (11054 = clockwise) */
    { 11001, 101 }, { 11002, 100 }, { 11003, 102 }, { 11004, 103 }, /* arrows */
    { 11005, SELECT_CMD }, { 11059, SELECT_HOME_CMD }, /* OK, Source */
    { 11036, 203 },                               /* sound: play/pause */
    { 11010, VOICE_CMD },                         /* push-to-talk */
    { 11015, EXIT_CMD }, { 11017, EXIT_CMD },     /* eject */
};
static int g_nmap = 19;
static BYTE g_down[128];
static DWORD g_down_tick[128];
static BYTE g_hold_fired[128];  /* SELECT_HOME key: home already sent for this press */
static DWORD g_hold_end;        /* when the last hold ended */

void akb_say(const char *fmt, ...);
BOOL akb_reverse(void);
void akb_ford_restore(const char *why);
void akb_clock_hide(void);
void akb_devices_hide(void);
BOOL akb_keys_any_down(void);

static int lookup(DWORD id)
{
    int i;
    for (i = 0; i < g_nmap; i++)
        if (g_map[i].id == id)
            return g_map[i].cmd;
    return 0;
}

static void load_keymap(HMODULE self)
{
    WCHAR path[MAX_PATH];
    FILE *f;
    char line[64];

    if (!akt_path(self, path, L"keymap") || !(f = _wfopen(path, L"r")))
        return;
    while (fgets(line, sizeof(line), f)) {
        unsigned long id;
        int cmd, i;
        if (sscanf(line, "%lu=%d", &id, &cmd) != 2)
            continue;
        for (i = 0; i < g_nmap && g_map[i].id != id; i++)
            ;
        if (i == g_nmap) {
            if (g_nmap == MAX_MAP)
                continue;
            g_nmap++;
        }
        g_map[i].id = id;
        g_map[i].cmd = cmd;
        akb_say("keymap %lu -> %d", id, cmd);
    }
    fclose(f);
}

static HWND autokit_front(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD pid = 0;
    if (!w || !IsWindowVisible(w) || akb_reverse())
        return NULL;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId() ? w : NULL;
}

static void send_cmd(DWORD cmd)
{
    t_send fn = (t_send)(void *)GetProcAddressW(GetModuleHandleW(L"libBoxUSB.dll"), L"akb_send_command");
    if (fn)
        fn(cmd);
    else
        akb_say("keys: no dongle link, command %lu dropped", cmd);
}

/* 0 idle, 1 ringing, 2 call */
static DWORD call_state(void)
{
    typedef DWORD (*t_fn)(void);
    t_fn fn = (t_fn)(void *)GetProcAddressW(GetModuleHandleW(L"libBoxUSB.dll"), L"akb_call_state");
    return fn ? fn() : 0;
}

/* Call-aware keys (on press; Phone is handled on release / hold); returns
   the command to send, 0 = none. src 0 = bezel */
static DWORD call_key(int cmd, BYTE src)
{
    DWORD cs = call_state();
    switch (cmd) {
    case SEEK_PREV_CMD:
        return cs && src != 0 ? CALL_ACCEPT : 205;
    case SEEK_NEXT_CMD:
        return cs && src != 0 ? CALL_REJECT : 204;
    case ANSWER_CMD:
        return cs ? CALL_ACCEPT : 0;
    case END_CMD:
        return cs ? CALL_REJECT : 0;
    }
    return 0;
}

static void call_sent(DWORD c, const char *how)
{
    akb_say("keys: call %s%s", c == CALL_ACCEPT ? "answer" : "decline / hang up", how);
}

static void exit_to_menu(HWND w)
{
    akb_say("keys: exit to SYNC menu");
    ShowWindow(w, SW_HIDE);
}

static DWORD WINAPI close_thread(LPVOID w)
{
    typedef void (*t_fn)(void);
    HMODULE box = GetModuleHandleW(L"libBoxUSB.dll");
    t_fn begin = box ? (t_fn)(void *)GetProcAddressW(box, L"akb_close_begin") : NULL;
    t_fn end = box ? (t_fn)(void *)GetProcAddressW(box, L"akb_close_end") : NULL;
    HANDLE ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/Closed");
    DWORD t0 = GetTickCount();

    if (ev) {
        SetEvent(ev); /* akpre: no pre-launch until SYNC wakes up again */
        CloseHandle(ev);
    }
    if (begin)
        begin();
    else
        ShowWindow((HWND)w, SW_HIDE);
    while (GetTickCount() - t0 < CLOSE_MIN_MS || (akb_keys_any_down() && GetTickCount() - t0 < CLOSE_MAX_MS))
        Sleep(50);
    akb_ford_restore("AutoKit closed");
    akb_clock_hide();
    akb_devices_hide();
    if (end)
        end();
    akb_say("keys: AutoKit closed");
    Sleep(300); /* let the line reach the log */
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

static void on_key(DWORD id, BOOL pressed, BYTE flags, BYTE src)
{
    DWORD k = id - 11000;
    BOOL was = k < sizeof(g_down) ? g_down[k] : 0, held;
    HWND w;
    int cmd;

    if (k < sizeof(g_down)) {
        g_down[k] = (BYTE)pressed;
        if (pressed && !was) {
            g_down_tick[k] = GetTickCount();
            g_hold_fired[k] = 0;
        }
    }
    if (pressed == was)
        return; /* hold-threshold updates */
    cmd = lookup(id);
    w = autokit_front();
    akb_say("keys: %lu %s (state %02x src %u) -> %s%d", id, pressed ? "down" : "up", flags, src,
            w ? "" : "[AutoKit not in front] ", cmd);
    if (!w || !cmd)
        return;
    held = k < sizeof(g_hold_fired) && g_hold_fired[k]; /* keys_hold_tick acted on this press */
    if (cmd == PHONE_CMD) {
        /* tap = answer; a hold hung up already */
        if (!pressed && !held && call_state()) {
            send_cmd(CALL_ACCEPT);
            call_sent(CALL_ACCEPT, " (Phone)");
        }
        return;
    }
    if (cmd == SELECT_HOME_CMD) {
        /* A hold sends home as soon as it reaches HOLD_HOME_MS and nothing
           more; a tap selects on release */
        if (pressed)
            return;
        if (held) {
            g_hold_end = GetTickCount() | 1;
        } else if (g_hold_end && GetTickCount() - g_hold_end < AFTER_HOLD_IGNORE_MS) {
            akb_say("keys: %lu tap right after a hold ignored", id);
        } else {
            send_cmd(104);
            send_cmd(105);
        }
        return;
    }
    if (cmd == SELECT_CMD) {
        /* Select fires on release, like a tap */
        if (!pressed) {
            send_cmd(104);
            send_cmd(105);
        }
        return;
    }
    if (cmd == EXIT_CMD) {
        /* On release: the press and the release both reach only us */
        if (!pressed && !held)
            exit_to_menu(w);
        return;
    }
    if (!pressed)
        return;
    if (cmd == VOICE_CMD) {
        send_cmd(5);
        send_cmd(6);
    } else if (cmd <= SEEK_PREV_CMD) {
        DWORD c = call_key(cmd, src);
        if (c)
            send_cmd(c);
        if (c == CALL_ACCEPT || c == CALL_REJECT)
            call_sent(c, "");
    } else {
        send_cmd((DWORD)cmd);
    }
}

/* Called from the key thread every <= 100 ms */
static void keys_hold_tick(void)
{
    DWORD now = GetTickCount(), k;
    HWND w;
    for (k = 0; k < sizeof(g_down); k++) {
        int cmd;
        if (!g_down[k] || g_hold_fired[k] || now - g_down_tick[k] < HOLD_HOME_MS)
            continue;
        cmd = lookup(11000 + k);
        if (cmd == SELECT_HOME_CMD && autokit_front()) {
            g_hold_fired[k] = 1;
            send_cmd(200);
            akb_say("keys: %lu held -> home", 11000 + k);
        } else if (cmd == PHONE_CMD && autokit_front() && call_state()) {
            g_hold_fired[k] = 1;
            send_cmd(CALL_REJECT);
            call_sent(CALL_REJECT, " (Phone held)");
        } else if (cmd == EXIT_CMD && now - g_down_tick[k] >= HOLD_CLOSE_MS && (w = autokit_front()) != NULL) {
            static BOOL closing;
            HANDLE h;
            g_hold_fired[k] = 1;
            if (closing)
                continue;
            closing = TRUE;
            akb_say("keys: %lu held -> close AutoKit", 11000 + k);
            if ((h = CreateThread(NULL, 0, close_thread, w, 0, NULL)) != NULL) {
                SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
                CloseHandle(h);
            }
        }
    }
}

static BOOL keys_holding(void)
{
    DWORD k;
    for (k = 0; k < sizeof(g_down); k++) {
        int cmd = g_down[k] && !g_hold_fired[k] ? lookup(11000 + k) : 0;
        if (cmd == SELECT_HOME_CMD || cmd == PHONE_CMD || cmd == EXIT_CMD)
            return TRUE;
    }
    return FALSE;
}

/* For keyblock.c: keep the grab while any button is still held */
BOOL akb_keys_any_down(void)
{
    unsigned i;
    for (i = 0; i < sizeof(g_down); i++)
        if (g_down[i])
            return TRUE;
    return FALSE;
}

static void ptt_publish(DWORD v)
{
    DWORD m[4] = { 40001, 0, 4, v }; /* EVM_MSG {id, priority, cbData, data} */
    if (g_pub)
        g_pub(m);
}

/* Keep Ford voice off push-to-talk while AutoKit is in front (also stops
   RACService2 counting unanswered presses, which reboots SYNC after 5) */
static void ptt_override(BOOL on)
{
    DWORD v = 0;
    if (!g_dpget || !g_dpset || lookup(11010) == 0 || !g_dpget(L"VCA.PTTControl", &v))
        return;
    if (on && v == PTT_VCA) {
        if (g_dpset(L"VCA.PTTControl", PTT_OURS)) {
            ptt_publish(PTT_OURS);
            if (!g_ptt_ours)
                akb_say("keys: push-to-talk taken from Ford voice");
            g_ptt_ours = TRUE;
        }
    } else if (!on && (g_ptt_ours || v == PTT_OURS)) {
        g_ptt_ours = FALSE;
        if (v == PTT_OURS && g_dpset(L"VCA.PTTControl", PTT_VCA)) {
            ptt_publish(PTT_VCA);
            akb_say("keys: push-to-talk back to Ford voice");
        }
    }
}

void akb_keys_stop(void)
{
    ptt_override(FALSE);
}

static DWORD WINAPI keys_thread(LPVOID arg)
{
    HMODULE evm = LoadLibraryW(L"EVM.dll");
    t_EVMSubscribe sub = evm ? (t_EVMSubscribe)(void *)GetProcAddressW(evm, L"EVMSubscribe") : NULL;
    MSGQUEUEOPTIONS o;
    HANDLE q;
    HMODULE dm = LoadLibraryW(L"DataManager.dll");
    BYTE buf[0x1000];

    /* Debug strings sent while the process is still starting up are lost */
    Sleep(3000);
    load_keymap((HMODULE)arg);
    if (!sub) {
        akb_say("keys: EVM.dll not available");
        return 0;
    }
    g_pub = (t_EVMWritePubQ)(void *)GetProcAddressW(evm, L"EVMWritePubQ");
    if (dm) {
        g_dpget = (t_DPGet)(void *)GetProcAddressW(dm, L"DPGetValueDWORD");
        g_dpset = (t_DPSet)(void *)GetProcAddressW(dm, L"DPSetValueDWORD");
    }
    memset(&o, 0, sizeof(o));
    o.dwSize = sizeof(o);
    o.dwFlags = MSGQUEUE_NOPRECOMMIT;
    o.cbMaxMessage = sizeof(buf);
    o.bReadAccess = TRUE;
    if (!(q = CreateMsgQueue(NULL, &o)) || !sub(q, 11)) {
        akb_say("keys: EVM subscribe failed (%lu)", GetLastError());
        return 0;
    }
    if (!sub(q, 199)) /* buttons kept from Ford by akbtn.dll (keyblock.c) */
        akb_say("keys: EVM subscribe to group 199 failed (%lu)", GetLastError());
    akb_say("keys: listening for car buttons");
    for (;;) {
        DWORD got = 0, fl = 0, id, cb;
        static DWORD last_ptt;
        if (GetTickCount() - last_ptt >= 1000) {
            last_ptt = GetTickCount();
            ptt_override(autokit_front() != NULL);
        }
        keys_hold_tick();
        if (!ReadMsgQueue(q, buf, sizeof(buf), &got, keys_holding() ? 50 : 1000, &fl) || got < 12)
            continue;
        id = buf[0] | buf[1] << 8 | buf[2] << 16 | (DWORD)buf[3] << 24;
        cb = buf[8] | buf[9] << 8;
        if (id >= 199001 && id <= 199999)
            id -= 188000; /* renumbered by akbtn.dll */
        if (id < 11001 || id > 11099) {
            static int odd_logs;
            if (odd_logs < 30) {
                odd_logs++;
                akb_say("keys: unhandled group 11 message %lu (cb %lu, %02x %02x %02x)", id, cb, buf[12], buf[13],
                        buf[14]);
            }
            continue;
        }
        on_key(id, cb > 0 && (buf[12] & 1), cb > 0 ? buf[12] : 0, cb > 2 ? buf[14] : 0xFF);
    }
    return 0;
}

void akb_keys_start(HMODULE self)
{
    HANDLE h;
    if (akt_has(self, L"nokeys"))
        return;
    if ((h = CreateThread(NULL, 0, keys_thread, self, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL);
        CloseHandle(h);
    }
}
