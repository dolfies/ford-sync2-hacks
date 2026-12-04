/*
 * Phone connection and audio focus, on top of what the WinCE AutoKit does.
 *
 * Connecting: the WinCE app asks the dongle to connect to the last phone
 * (Command 1002) ~4 s after the dongle says it can (1001), and when an
 * attempt silently fails (1004 "found" but never 1007 "BT connected") it
 * only retries ~26 s later. Like the official Android app we send 1002 as
 * soon as 1001 arrives and retry 7 s after an unanswered 1004 (4 s after
 * 1005/1006 "not found"/"failed"), at most 5 times per connection.
 *
 * Phone-side disconnect (Unplugged): no automatic reconnect, like the
 * official app - AutoKit's own periodic 1002s are held back too. But the
 * dongle otherwise ignores every later connect request until it is power
 * cycled, so 2 s after the Unplugged AutoKit's own Open is replayed to give
 * it a fresh session (no connect request). When the user next brings AutoKit
 * to the screen with no session (post-Unplugged or cold-boot), we escalate
 * once: type 17 = connect to the phone's Bluetooth address (from the
 * dongle's type 35/36 messages); if the dongle doesn't start scanning (1003)
 * within 6 s, Open again + 1002; if still nothing within 10 s, type 206 =
 * reboot the dongle.
 *
 * Cold-boot kick: the dongle sometimes comes up stuck (no messages, or 1001
 * once and then nothing) and only a physical unplug recovers it. 20 s after
 * the dongle first speaks (or 30 s after conn_start if it never speaks),
 * fire type 206 blindly; 25 s later still no session, replay Open + 1002.
 * Then give up.
 *
 * Audio focus: AutoKit on screen holds SYNC's audio route, like picking a
 * source, whether or not a phone is connected yet. When AutoKit leaves the
 * screen the route is handed back (RAC_ReleaseRoutingAndDefaultAlloc, so the
 * previous source returns) and phone media is paused; when AutoKit comes back,
 * the route is taken again and media resumes if we paused it. A phone call is
 * heard wherever SYNC is: its audio takes the route even with AutoKit in the
 * background (like a Bluetooth call over the radio), leaving AutoKit mid-call
 * keeps it, and once the call is over the route goes back to SYNC unless
 * AutoKit is on screen. Focus and power run from AutoKit's start (akboost
 * calls akb_focus_start), the connection part once AutoKit finds the dongle
 * (host_init).
 *
 * Power: the route is also handed back when SYNC powers down (see power_thread).
 *
 * "noautoconn" in the app folder disables the connection part, "nofocus" the
 * audio part, "nopower" the power-down release.
 */
#include <windows.h>
#include <stdio.h>
#include "akdiag.h"

#define HDR(t, len) { 0x55AA55AAu, (len), (t), ~(DWORD)(t) }
#define RETRY_MAX 5

extern akd_usb_event_fn g_event;
void akb_send_command(DWORD cmd);
void akb_send_raw(const BYTE *msg, DWORD len);
BOOL akb_app_file(const WCHAR *name, WCHAR *path);
void akb_media_route(void);
BOOL akb_media_release(void);
BOOL akb_media_held(void);
DWORD akb_last_pcm(void);
DWORD akb_call_state(void);
void akb_call_reset(void);

static volatile BOOL g_started, g_autoconn;
static BOOL g_focus, g_paused, g_power_exit;
static volatile LONG g_init;
static volatile BOOL g_power_down; /* SYNC going to sleep: don't take the route */
static BOOL g_held_screen;         /* AutoKit was in front when the power-down came */
static volatile BOOL g_closing;    /* held Eject: AutoKit is about to be terminated */
static volatile DWORD g_resnap_at; /* when to re-read SYNC's saved source after a hand-back */
static volatile DWORD g_rev_grace; /* reverse just ended: AutoKit still counts as in front until then */
static CRITICAL_SECTION g_cs;
static char g_mac[18];
static BYTE g_open[16 + 64];
static DWORD g_open_len;
static BOOL g_connected;
static volatile BOOL g_session; /* phone projection session (Plugged .. Unplugged) */
static volatile BOOL g_take_route; /* a phone session started: take the route if AutoKit is in front */
static BOOL g_hold;          /* after Unplugged: no connect requests until the user opens AutoKit */
static DWORD g_unplug_t;     /* when to replay Open after an Unplugged (0 = done) */
static DWORD g_t1004, g_tfail, g_t1003, g_retries;
static int g_stage;          /* reconnect escalation: 0 idle, 1..3 */
static DWORD g_stage_t;
static DWORD g_conn_t0;      /* when conn_start ran */
static DWORD g_dongle_t0;    /* first dongle message (0 = none yet) */
static int g_boot_kicks;     /* cold-boot recovery steps already taken */
/* AKTurbo/NoSession (manual reset): set while no phone session runs after one
   ended, so the video side hides the overlay (the last AA frame otherwise
   stays over AutoKit's own pages, run 12); reset when a session starts. */
static HANDLE g_nosess_ev;
static volatile BOOL g_end_release; /* hand the route back after a session ended */

/* Things to send, decided under g_cs and done after leaving it: sending takes
   the proxy's tx lock, and host_send calls conn_on_msg with that lock held. */
enum { A_1002 = 1, A_MAC = 2, A_OPEN = 4, A_REBOOT = 8 };

static void say(const char *what, int v)
{
    if (g_event)
        g_event(what, v, 0);
}

static DWORD rd32(const BYTE *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
}

/* akpre's pre-launch: set while AutoKit runs hidden in the background
   (akboost prelaunch.c keeps the window off screen; a brief show/hide blink
   must not count as "in front" for audio). */
static BOOL background_mode(void)
{
    static HANDLE ev;
    if (!ev)
        ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/Background");
    return ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0;
}

static BOOL autokit_front(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD pid = 0;
    if (!w || !IsWindowVisible(w) || background_mode())
        return FALSE;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static void do_actions(int a, const BYTE *open, DWORD open_len, const char *mac)
{
    if ((a & A_OPEN) && open_len)
        akb_send_raw(open, open_len); /* the dongle's Open reply makes the proxy resend 23 + mic */
    if (a & A_MAC) {
        BYTE m[16 + 17];
        DWORD h[4] = HDR(17, 17);
        memcpy(m, h, 16);
        memcpy(m + 16, mac, 17);
        akb_send_raw(m, sizeof(m));
    }
    if (a & A_1002)
        akb_send_command(1002);
    if (a & A_REBOOT) {
        DWORD m[4] = HDR(206, 0);
        akb_send_raw((const BYTE *)m, 16);
    }
}

/* Every complete message, both directions (dir 0 = from the dongle). */
/* The phone session is over (Unplugged, link closed or failed): hide the
   video and, from the conn thread, hand the audio route back to SYNC. */
void conn_session_end(const char *why)
{
    char msg[96];
    if (!g_started || !g_nosess_ev || WaitForSingleObject(g_nosess_ev, 0) == WAIT_OBJECT_0)
        return;
    SetEvent(g_nosess_ev);
    akb_call_reset(); /* a mid-call disconnect sends no PHONECALL_STOP */
    g_end_release = TRUE;
    _snprintf(msg, sizeof(msg) - 1, "session: ended (%s) -> video hidden", why);
    msg[sizeof(msg) - 1] = 0;
    say(msg, 0);
}

void conn_on_msg(int dir, DWORD type, const BYTE *cap, DWORD capn, DWORD len)
{
    DWORD now = GetTickCount() | 1;
    int act = 0;
    if (!g_started)
        return;
    EnterCriticalSection(&g_cs);
    if (dir == 0 && !g_dongle_t0)
        g_dongle_t0 = now;
    if (dir == 1) {
        if (type == 1 && len <= 64 && capn >= len) { /* AutoKit's Open, kept for replay */
            DWORD h[4] = HDR(1, len);
            memcpy(g_open, h, 16);
            memcpy(g_open + 16, cap, len);
            g_open_len = 16 + len;
        }
        LeaveCriticalSection(&g_cs);
        return;
    }
    if ((type == 35 || type == 36) && capn >= 17 && cap[2] == ':') {
        memcpy(g_mac, cap, 17);
        g_mac[17] = 0;
    } else if (type == 2) { /* Plugged: phone session up */
        g_connected = TRUE;
        g_session = TRUE;
        g_end_release = FALSE;
        if (g_nosess_ev && WaitForSingleObject(g_nosess_ev, 0) == WAIT_OBJECT_0) {
            ResetEvent(g_nosess_ev);
            say("session: started -> video shown again", 0);
        }
        g_take_route = TRUE;
        g_hold = FALSE;
        g_stage = 0;
    } else if (type == 4) { /* Unplugged */
        conn_session_end("phone disconnected");
        g_connected = FALSE;
        g_session = FALSE;
        g_hold = TRUE;
        g_unplug_t = now;
        g_stage = 0;
        g_t1004 = g_tfail = 0;
        g_retries = 0;
        say("conn: phone disconnected; no auto-reconnect (opening AutoKit reconnects)", 0);
    } else if (type == 8 && capn >= 4) {
        switch (rd32(cap)) {
        case 1001: /* dongle can auto-connect */
            if (!g_connected && !g_hold && g_autoconn)
                act = A_1002;
            break;
        case 1003:
            g_t1003 = now;
            break;
        case 1004:
            if (!g_connected && !g_hold)
                g_t1004 = now;
            break;
        case 1005:
        case 1006:
            if (!g_connected && !g_hold)
                g_tfail = now;
            break;
        case 1007:
        case 1009:
            g_connected = TRUE;
            g_hold = FALSE;
            g_stage = 0;
            g_t1004 = g_tfail = 0;
            g_retries = 0;
            break;
        }
    }
    LeaveCriticalSection(&g_cs);
    if (act) {
        do_actions(act, NULL, 0, NULL);
        say("conn: 1001 -> connect now (1002)", 1002);
    }
}

/* Set by akboost (rvc.c) while the reverse camera is up and AutoKit was on
   screen before it: AutoKit counts as in front for audio (route kept, no
   pause), as SYNC keeps a media source playing under the camera screen. */
static BOOL reverse_flag(void)
{
    static HANDLE ev;
    if (!ev)
        ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/Reverse");
    return ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0;
}

/* host_send asks before passing AutoKit's own Command 1002 on. */
BOOL conn_block_connect(void)
{
    return g_started && g_autoconn && g_hold;
}

/* Whether a newly started phone audio stream may take SYNC's audio route. */
BOOL conn_route_allowed(void)
{
    if (g_power_down || g_closing)
        return FALSE;
    return !g_started || !g_focus || autokit_front() || reverse_flag() || g_rev_grace || akb_call_state();
}

static void connect_tick(DWORD now, BOOL front, BOOL was_front)
{
    BYTE open[sizeof(g_open)];
    DWORD open_len;
    char mac[18];
    const char *msg = NULL;
    int act = 0, v = 0;

    EnterCriticalSection(&g_cs);
    if (g_unplug_t && now - g_unplug_t > 2000) {
        g_unplug_t = 0;
        if (g_hold) {
            act = A_OPEN;
            msg = "conn: fresh Open for the dongle after the disconnect (no connect request)";
        }
    }
    if (!g_connected && !g_hold && g_t1004 && now - g_t1004 > 7000 && g_retries < RETRY_MAX) {
        g_t1004 = 0;
        g_retries++;
        act |= A_1002;
        msg = "conn: phone found but not connected after 7 s; retrying (1002)";
        v = (int)g_retries;
    }
    if (!g_connected && !g_hold && g_tfail && now - g_tfail > 4000 && g_retries < RETRY_MAX) {
        g_tfail = 0;
        g_retries++;
        act |= A_1002;
        msg = "conn: connect failed; retrying (1002)";
        v = (int)g_retries;
    }
    /* User opens AutoKit without a live session: kick the connect chain.
       Covers both "disconnected earlier" (g_hold set) and "cold boot never
       produced a session" (g_hold clear but g_session was never set). */
    if (!g_connected && !g_session && front && !was_front) {
        g_hold = FALSE;
        g_unplug_t = 0;
        g_stage = 1;
        g_stage_t = now;
        g_t1003 = 0;
        if (g_mac[0]) {
            act = A_MAC;
            msg = "conn: open: connect to last phone by address (type 17)";
        } else {
            act = A_1002;
            msg = "conn: open: 1002 (no phone address known)";
        }
    } else if (g_stage == 1 && !g_connected && !g_t1003 && now - g_stage_t > 6000) {
        g_stage = 2;
        g_stage_t = now;
        act = A_OPEN | A_1002;
        msg = "conn: reconnect: dongle not scanning; fresh Open + 1002";
    } else if (g_stage == 2 && !g_connected && !g_t1003 && now - g_stage_t > 10000) {
        g_stage = 0;
        act = A_REBOOT;
        msg = "conn: reconnect: dongle still not answering; rebooting it (type 206)";
    } else if (g_stage && (g_connected || g_t1003)) {
        g_stage = 0; /* it's scanning: the normal retries take over */
    }

    /* Cold-boot kick: the dongle sometimes comes up stuck - no messages at
       all, or 1001 fires once and then nothing - so AutoKit sits on "waiting
       for dongle" or "waiting for phone" until the user unplugs it.
       First kick: 20 s after the dongle first spoke, or 30 s after conn_start
       if it never spoke, send Command 206 (software reboot). Second kick: 25
       s later, replay Open + 1002 once. Then give up. */
    if (!g_session && !g_connected) {
        DWORD since = g_dongle_t0 ? now - g_dongle_t0 : (g_conn_t0 ? now - g_conn_t0 : 0);
        DWORD wait1 = g_dongle_t0 ? 20000 : 30000;
        if (g_boot_kicks == 0 && since > wait1) {
            g_boot_kicks = 1;
            g_stage_t = now;
            act |= A_REBOOT;
            msg = g_dongle_t0 ? "conn: cold boot: no phone session; rebooting dongle (206)"
                              : "conn: cold boot: dongle silent; rebooting it blindly (206)";
        } else if (g_boot_kicks == 1 && now - g_stage_t > 25000) {
            g_boot_kicks = 2;
            g_stage_t = now;
            act |= A_OPEN | A_1002;
            msg = "conn: cold boot: still no session; replaying Open + 1002";
        }
    } else if (g_session && g_boot_kicks) {
        g_boot_kicks = 0;
    }
    open_len = g_open_len;
    memcpy(open, g_open, sizeof(open));
    memcpy(mac, g_mac, sizeof(mac));
    LeaveCriticalSection(&g_cs);
    if (act)
        do_actions(act, open, open_len, mac);
    if (msg)
        say(msg, v);
}

/* On screen without the route (refused when AutoKit came to the front): try
   again when a phone session starts or phone audio starts flowing. */
static void route_tick(BOOL front)
{
    static BOOL pcm_was;
    DWORD pcm = akb_last_pcm();
    BOOL flowing = pcm && GetTickCount() - pcm < 1000;
    if (front && !g_power_down) {
        if (g_take_route && g_session) {
            g_take_route = FALSE;
            if (!akb_media_held()) {
                akb_media_route();
                say("focus: phone connected while AutoKit is on screen; audio route taken", 0);
            }
        }
        if (flowing && !pcm_was && !akb_media_held()) {
            akb_media_route();
            say("focus: phone audio started while AutoKit is on screen; audio route taken", 0);
        }
    }
    pcm_was = flowing;
}

/* A call ended while AutoKit is in the background: SYNC's source back. */
static void call_tick(BOOL front)
{
    static BOOL was;
    BOOL call = akb_call_state() != 0;
    if (was && !call && !front && !g_power_down && akb_media_release()) {
        say("focus: call over, AutoKit in the background; audio route handed back to SYNC", 0);
        g_resnap_at = (GetTickCount() + 1500) | 1;
    }
    was = call;
}

static void focus_tick(BOOL front, BOOL was_front)
{
    if (front == was_front)
        return;
    if (!front) {
        DWORD pcm = akb_last_pcm();
        BOOL playing = pcm && GetTickCount() - pcm < 2000;
        if (akb_call_state()) {
            say("focus: AutoKit left the screen during a call; keeping the call audio", 0);
            return; /* call_tick hands the route back after the call */
        }
        if (akb_media_release()) {
            say("focus: AutoKit left the screen; audio route handed back to SYNC", 0);
            if (!g_power_down)
                g_resnap_at = (GetTickCount() + 1500) | 1; /* SYNC's own source again */
        }
        if (playing && g_connected) {
            akb_send_command(202); /* pause */
            g_paused = TRUE;
            say("focus: phone media paused", 202);
        }
    } else if (!g_power_down) {
        akb_media_route();
        if (g_paused) {
            g_paused = FALSE;
            akb_send_command(201); /* play */
            say("focus: phone media resumed", 201);
        }
    }
}

/* ---- Power: give SYNC its source back before it goes down ----
   RAC saves the active source on power-down and restores it at the next
   start (RAC.SourceLast.0 etc. in DataManager), so if the car is switched off
   while AutoKit holds the WIFI route, SYNC comes back on the (silent) phone
   source instead of the radio. AppRunner hides its app on EVM 31000
   (power mode) with u32 payload[1] = 4, 6 or 9; we release the route then,
   and also on a CE power transition to suspend/off. After power comes back
   the route is only taken again once phone audio plays with AutoKit in
   front (the normal media-start path). "nopower" disables this. */
typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} AKQ_OPTIONS;
#define AKQ_NOPRECOMMIT 1
typedef struct { DWORD Message, Flags, Length; WCHAR SystemPowerState[1]; } AK_POWER_BROADCAST;
#define AK_PBT_TRANSITION 0x00000001
#define AK_PBT_RESUME 0x00000002
#define AK_POWER_STATE_ON 0x00010000
#define AK_POWER_STATE_OFF 0x00020000
#define AK_POWER_STATE_CRITICAL 0x00040000
#define AK_POWER_STATE_SUSPEND 0x00200000
#define AK_POWER_STATE_RESET 0x00800000
HANDLE WINAPI CreateMsgQueue(LPCWSTR, AKQ_OPTIONS *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);

/* RAC's saved "last source" (DataManager, what SYNC restores at the next
   start). It is written while our WIFI route is still active - the power
   mode broadcast reaches RAC and us at the same time - so releasing the route
   isn't enough: the values from just before AutoKit takes the audio are
   snapshotted and written back after power-down, only if RAC saved our route.
   Anything else is a source the user picked (AM/FM band is a Media.dll key of
   its own, RAC.LastAMFMBand, never touched here). */
typedef BOOL (*t_DPGetDW)(LPCWSTR, DWORD *);
typedef BOOL (*t_DPSetDW)(LPCWSTR, DWORD);
static const WCHAR *const g_rac_keys[4] = { L"RAC.SourceLast.0", L"RAC.PriorityLast.0", L"RAC.LastAuxSource.0",
                                            L"RAC.ValidLastUsedOnSuspend." };
static t_DPGetDW g_dpget;
static t_DPSetDW g_dpset;
static DWORD g_snap[4];
static BOOL g_snap_ok[4], g_snap_valid;


static BOOL dm_load(void)
{
    static int state;
    HMODULE dm;
    if (!state) {
        state = -1;
        if ((dm = LoadLibraryW(L"DataManager.dll")) != NULL) {
            g_dpget = (t_DPGetDW)(void *)GetProcAddressW(dm, L"DPGetValueDWORD");
            g_dpset = (t_DPSetDW)(void *)GetProcAddressW(dm, L"DPSetValueDWORD");
            if (g_dpget && g_dpset)
                state = 1;
        }
    }
    return state > 0;
}

/* RAC's saved source while our phone route is (or was last) active: source 8
   with aux source 0x1107 (WIFI) - run 14 logged "source 8 priority b aux
   1107" after each reverse. That must never become the snapshot, or the
   power-down restore writes the silent phone source back. */
#define RAC_AUX_WIFI 0x1107
static BOOL rac_is_ours(const DWORD *v, const BOOL *ok)
{
    return ok[2] && v[2] == RAC_AUX_WIFI;
}

/* Keeps the last snapshot of SYNC's own source (from before AutoKit took the
   audio); only replaced by a reading that isn't ours, taken with no route
   held. */
static void rac_snapshot(const char *when)
{
    char m[180];
    DWORD v[4];
    BOOL ok[4];
    int i;
    if (!dm_load())
        return;
    for (i = 0; i < 4; i++)
        ok[i] = g_dpget(g_rac_keys[i], &v[i]);
    if (!ok[0] || rac_is_ours(v, ok) || akb_media_held()) {
        _snprintf(m, sizeof(m),
                  "power: SYNC's saved source %s is ours (source %lx aux %lx%s); keeping the earlier snapshot (source %lx aux %lx)",
                  when, ok[0] ? v[0] : 0xFFFFFFFF, ok[2] ? v[2] : 0xFFFFFFFF, akb_media_held() ? ", route held" : "",
                  g_snap_valid ? g_snap[0] : 0xFFFFFFFF, g_snap_ok[2] ? g_snap[2] : 0xFFFFFFFF);
        say(m, (int)g_snap_valid);
        return;
    }
    for (i = 0; i < 4; i++) {
        g_snap[i] = v[i];
        g_snap_ok[i] = ok[i];
    }
    g_snap_valid = TRUE;
    _snprintf(m, sizeof(m), "power: SYNC's saved source %s: source %lx priority %lx aux %lx valid %lx", when,
              g_snap_ok[0] ? g_snap[0] : 0xFFFFFFFF, g_snap_ok[1] ? g_snap[1] : 0xFFFFFFFF,
              g_snap_ok[2] ? g_snap[2] : 0xFFFFFFFF, g_snap_ok[3] ? g_snap[3] : 0xFFFFFFFF);
    say(m, 1);
}

/* boxusb_proxy.c, right before requesting the route */
void conn_before_route(void)
{
    if (g_started)
        rac_snapshot("before AutoKit takes the audio");
}

/* If RAC saved our route as the last source, put the snapshot back; TRUE if written */
static BOOL rac_put_back(const char *why)
{
    char m[120];
    DWORD aux = 0;
    int i;
    if (!g_snap_valid || !dm_load() || !g_dpget(g_rac_keys[2], &aux) || aux != RAC_AUX_WIFI)
        return FALSE;
    for (i = 0; i < 4; i++)
        if (g_snap_ok[i])
            g_dpset(g_rac_keys[i], g_snap[i]);
    RegFlushKey(HKEY_LOCAL_MACHINE);
    _snprintf(m, sizeof(m), "power: SYNC saved our route as its source; put back %lx (%s)", g_snap[0], why);
    say(m, (int)g_snap[0]);
    return TRUE;
}

/* After power-down: for up to 60 s (or until power comes back) */
static DWORD WINAPI rac_restore_thread(LPVOID arg)
{
    DWORD start = GetTickCount();
    (void)arg;
    while (g_power_down && GetTickCount() - start < 60000) {
        rac_put_back("power-down");
        Sleep(200);
    }
    return 0;
}

static void signal_named(const WCHAR *name)
{
    HANDLE h = OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
    if (h) {
        SetEvent(h);
        CloseHandle(h);
    }
}

/* Leave the screen to Ford like an Eject exit, so its shutdown animation and
   the next start-up work: video lets go of overlay/VPU (AKTurbo/VideoPause),
   AutoKit's window is hidden (akstart then exits and AppRunner restores
   its state), and Ford's HMI is shown the way AppRunner does. */
static void show_ford_ui(void)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    signal_named(L"SYNC_DESKTOP_SHOW_UI");
    if (desk) {
        ShowWindow(desk, SW_SHOW);
        SetForegroundWindow((HWND)((DWORD)desk | 1));
    }
    signal_named(L"show");
    signal_named(L"HandleShow");
}

/* The display driver has one overlay owner: Desktop showing its HMI overlay
   fails while ours is still up (run 10: Ford's UI was shown at once, our
   overlay was released ~2 s later -> no shutdown animation). Our release
   happens asynchronously in the video code, so Ford's show sequence is
   repeated until well after it. */
static DWORD WINAPI ford_show_thread(LPVOID arg)
{
    static const DWORD at[] = { 300, 700, 1300, 2200 };
    DWORD t0 = GetTickCount();
    int i;
    (void)arg;
    for (i = 0; i < (int)(sizeof(at) / sizeof(*at)); i++) {
        DWORD el = GetTickCount() - t0;
        if (el < at[i])
            Sleep(at[i] - el);
        show_ford_ui();
    }
    return 0;
}

/* With show FALSE (Ford already in front) Ford's screen is left alone: its
   farewell movie is already up, and SHOW_UI would put the paused HMI back
   over it (s2h_try6: SHOW_UI 1.1 s into the movie, screen black) */
static void leave_screen_to_ford(BOOL show)
{
    HWND ak = FindWindowW(L"AutoPlay", NULL);
    HANDLE pause = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/VideoPause"), h;
    if (pause) {
        SetEvent(pause);
        CloseHandle(pause);
    }
    if (ak && IsWindowVisible(ak))
        ShowWindow(ak, SW_HIDE);
    if (!show)
        return;
    show_ford_ui();
    if ((h = CreateThread(NULL, 0, ford_show_thread, NULL, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
        CloseHandle(h);
    }
}

static BOOL reverse_active(void)
{
    typedef BOOL (*t_DPGetBool)(LPCWSTR, BYTE *);
    t_DPGetBool get = (t_DPGetBool)(void *)GetProcAddressW(GetModuleHandleW(L"DataManager.dll"), L"DPGetValueBool");
    DWORD v = 0;
    return get && get(L"Display.RVCActive", (BYTE *)&v) && (v & 0xFF);
}

/* After a power-down AutoKit really exits, so nothing of ours (video,
   dongle link, priority tweaks, threads) runs across SYNC's suspend: Ford's
   shutdown sequence and the next start then behave as without AutoKit
   (run 9: AutoKit left alive came back in front after wake, Ford's sleep
   animation broke and SYNC rebooted itself minutes after the next start).
   The delay lets the video release its overlay/VPU, the logger write, and
   RAC's last-source save get put back first. "nopowerexit" keeps
   AutoKit running in the background instead. */
#define POWER_EXIT_MS 3000
static DWORD WINAPI power_exit_thread(LPVOID arg)
{
    (void)arg;
    Sleep(POWER_EXIT_MS);
    rac_put_back("before exiting");
    say("power: AutoKit exits for the power-down", 0);
    if (g_held_screen)
        show_ford_ui();
    Sleep(300); /* let the line reach the log */
    TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

static void power_down(const char *why)
{
    DWORD pcm = akb_last_pcm();
    BOOL playing = pcm && GetTickCount() - pcm < 2000, released;
    HANDLE h;
    if (g_power_down)
        return;
    g_power_down = TRUE;
    g_held_screen = autokit_front();
    g_paused = FALSE; /* no automatic resume after power comes back */
    released = akb_media_release();
    say(why, released);
    if (playing && g_connected) {
        akb_send_command(202);
        say("power: phone media paused", 202);
    }
    {
        /* priorities, Flash animations, HMI idle, button grab, PTT override */
        typedef void (*t_exit)(void);
        t_exit ford = (t_exit)(void *)GetProcAddressW(GetModuleHandleW(L"akboost.dll"), L"akb_power_exit");
        if (ford)
            ford();
    }
    leave_screen_to_ford(g_held_screen);
    say(g_held_screen ? "power: AutoKit left the screen to Ford (Ford settings restored, video released, window hidden, Ford UI shown)"
                      : "power: AutoKit in the background; Ford settings restored, video released, Ford's screen left alone",
        0);
    if (g_snap_valid && (h = CreateThread(NULL, 0, rac_restore_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
    if (g_power_exit && (h = CreateThread(NULL, 0, power_exit_thread, NULL, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
        CloseHandle(h);
    }
}

static void power_up(const char *why)
{
    HANDLE pause;
    if (!g_power_down)
        return;
    g_power_down = FALSE;
    say(why, 0);
    /* AutoKit stays in the background; video works again when it's reopened. */
    if (!reverse_active() && (pause = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/VideoPause")) != NULL) {
        ResetEvent(pause);
        CloseHandle(pause);
    }
}

static DWORD WINAPI power_thread(LPVOID arg)
{
    typedef BOOL (*t_sub)(HANDLE, DWORD);
    typedef HANDLE (*t_rpn)(HANDLE, DWORD);
    HMODULE evm = LoadLibraryW(L"EVM.dll");
    t_sub sub = evm ? (t_sub)(void *)GetProcAddressW(evm, L"EVMSubscribeMsg") : NULL;
    t_rpn rpn = (t_rpn)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"RequestPowerNotifications");
    AKQ_OPTIONS o;
    HANDLE qe = NULL, qp = NULL, w[2];
    DWORD n = 0, last_mode = 0xFFFFFFFF;
    BYTE buf[512];
    (void)arg;

    memset(&o, 0, sizeof(o));
    o.dwSize = sizeof(o);
    o.dwFlags = AKQ_NOPRECOMMIT;
    o.cbMaxMessage = sizeof(buf);
    o.bReadAccess = TRUE;
    if (sub && (qe = CreateMsgQueue(NULL, &o)) != NULL && !sub(qe, 31000)) {
        CloseHandle(qe);
        qe = NULL;
    }
    if (rpn && (qp = CreateMsgQueue(NULL, &o)) != NULL && !rpn(qp, AK_PBT_TRANSITION | AK_PBT_RESUME)) {
        CloseHandle(qp);
        qp = NULL;
    }
    if (qe)
        w[n++] = qe;
    if (qp)
        w[n++] = qp;
    say(n == 2 ? "power: watching power mode (EVM 31000 + CE power notifications)"
               : "power: watching power mode (partly unavailable)", (int)n);
    while (n) {
        DWORD r = WaitForMultipleObjects(n, w, FALSE, INFINITE), got = 0, fl = 0;
        HANDLE q;
        if (r >= WAIT_OBJECT_0 + n)
            break;
        q = w[r - WAIT_OBJECT_0];
        if (!ReadMsgQueue(q, buf, sizeof(buf), &got, 0, &fl))
            continue;
        if (q == qe && got >= 12 + 8) {
            DWORD cb = rd32(buf + 8), mode = rd32(buf + 16);
            if (mode != last_mode) {
                char m[160];
                const BYTE *p = buf + 12;
                DWORD i, k = 0;
                k += (DWORD)_snprintf(m, sizeof(m), "power: EVM 31000 mode %lu (cb %lu):", mode, cb);
                for (i = 0; i + 4 <= cb && i < 40 && k < sizeof(m) - 10; i += 4)
                    k += (DWORD)_snprintf(m + k, sizeof(m) - k, " %lx", rd32(p + i));
                say(m, (int)mode);
                last_mode = mode;
            }
            if (mode == 4 || mode == 6 || mode == 9)
                power_down("power: SYNC going to sleep; audio route handed back to SYNC");
            else
                power_up("power: SYNC awake again");
        } else if (q == qp && got >= 12) {
            AK_POWER_BROADCAST *pb = (AK_POWER_BROADCAST *)buf;
            if (pb->Message & AK_PBT_TRANSITION &&
                pb->Flags & (AK_POWER_STATE_SUSPEND | AK_POWER_STATE_OFF | AK_POWER_STATE_CRITICAL | AK_POWER_STATE_RESET))
                power_down("power: system suspend/off; audio route handed back to SYNC");
            else if (pb->Message & AK_PBT_RESUME || (pb->Message & AK_PBT_TRANSITION && pb->Flags & AK_POWER_STATE_ON))
                say("power: CE reports resume (power mode decides; run 8 saw this while still in mode 4)", 0);
        }
    }
    return 0;
}

/* With AutoKit hidden for VF_RELEASE_MS during a session, tell the dongle to
   release video focus (Command 501, as the official app does) so the phone
   stops streaming ~30 fps that AutoKit only drops - read at priority 249,
   above Ford's UI thread. Back in front: request it again (500) and a
   keyframe (12). Unconfirmed on the CCPA: see the videofocus: log lines */
#define VF_RELEASE_MS 5000
static BOOL g_vf_released;
static DWORD g_vf_bg_since;

static void video_focus_tick(DWORD now, BOOL front)
{
    if (!g_session) {
        g_vf_released = FALSE; /* phone gone: nothing to give back */
        g_vf_bg_since = 0;
        return;
    }
    if (front) {
        g_vf_bg_since = 0;
        if (g_vf_released) {
            g_vf_released = FALSE;
            akb_send_command(500);
            akb_send_command(12);
            say("videofocus: AutoKit in front; video focus requested (500) + keyframe", 0);
        }
        return;
    }
    if (!g_vf_bg_since)
        g_vf_bg_since = now | 1;
    else if (!g_vf_released && now - g_vf_bg_since >= VF_RELEASE_MS) {
        g_vf_released = TRUE;
        akb_send_command(501);
        say("videofocus: AutoKit hidden; video focus released (501)", 0);
    }
}

#define REV_GRACE_MS 6000
static DWORD WINAPI conn_thread(LPVOID arg)
{
    BOOL was_front = FALSE;
    (void)arg;
    for (;;) {
        DWORD now;
        BOOL front;
        Sleep(250);
        if (g_closing)
            continue;
        now = GetTickCount();
        front = autokit_front();
        if (reverse_flag()) {
            /* the reverse camera is up over AutoKit: keep the audio, and for
               a while after, until rvc.c has brought AutoKit back */
            if (!g_rev_grace)
                say("focus: reverse in progress; keeping audio", 0);
            g_rev_grace = (now + REV_GRACE_MS) | 1;
            front = TRUE;
        } else if (g_rev_grace) {
            if (front || (int)(now - g_rev_grace) >= 0)
                g_rev_grace = 0;
            else
                front = TRUE;
        }
        if (g_autoconn)
            connect_tick(now, front, was_front);
        if (g_focus)
            focus_tick(front, was_front);
        if (g_focus)
            route_tick(front);
        if (g_focus)
            call_tick(front);
        video_focus_tick(now, front);
        if (g_end_release) {
            /* a call's route held with AutoKit in the background */
            g_end_release = FALSE;
            if (g_focus && !front && akb_media_held() && akb_media_release())
                say("session: ended; audio route handed back to SYNC", 0);
        }
        if (g_resnap_at && (int)(now - g_resnap_at) >= 0) {
            g_resnap_at = 0;
            if (!g_power_down)
                rac_snapshot("after AutoKit left the screen");
        }
        was_front = front;
    }
    return 0;
}

/* Focus and power; from akboost at AutoKit's start, or host_init, whichever is first */
void conn_focus_start(void)
{
    WCHAR path[MAX_PATH];
    HANDLE h;
    if (InterlockedExchange(&g_init, 1)) {
        while (!g_started)
            Sleep(5);
        return;
    }
    g_focus = !akb_app_file(L"nofocus", path);
    g_power_exit = !akb_app_file(L"nopowerexit", path);
    InitializeCriticalSection(&g_cs);
    g_nosess_ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/NoSession");
    g_started = TRUE;
    rac_snapshot("at AutoKit start");
    if ((h = CreateThread(NULL, 0, conn_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
    if (!akb_app_file(L"nopower", path) && (h = CreateThread(NULL, 0, power_thread, NULL, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
        CloseHandle(h);
    }
}

void conn_start(void)
{
    WCHAR path[MAX_PATH];
    conn_focus_start();
    if (g_conn_t0)
        return;
    g_conn_t0 = GetTickCount() | 1;
    g_autoconn = !akb_app_file(L"noautoconn", path);
}

/* akboost's held Eject, step 1: everything back to Ford; akboost terminates
   AutoKit once the key is up (until then the grab keeps Eject from Ford). */
__declspec(dllexport) void akb_close_begin(void)
{
    DWORD pcm = akb_last_pcm();
    g_closing = TRUE;
    if (pcm && GetTickCount() - pcm < 2000 && g_connected) {
        akb_send_command(202);
        say("close: phone media paused", 202);
    }
    if (akb_media_release())
        say("close: audio route handed back to SYNC", 0);
    signal_named(L"AKTurbo/AkstartQuit");
    leave_screen_to_ford(TRUE);
    say("close: AutoKit closing (Eject held); video released, window hidden, Ford UI shown", 0);
}

/* Step 2, just before TerminateProcess: RAC may have saved our route by now */
__declspec(dllexport) void akb_close_end(void)
{
    rac_put_back("AutoKit closed");
    show_ford_ui();
}

/* For akboost's header clock: TRUE from the moment a phone links (BT
   connected: AutoKit switches to its header-less "Connecting..." page) and
   while it projects (the phone's screen, not AutoKit's pages). */
__declspec(dllexport) BOOL akb_phone_session(void)
{
    return g_session || g_connected;
}
