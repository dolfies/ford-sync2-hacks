/*
 * Reverse camera handling.
 *
 * How SYNC brings the camera up:
 *   1. SMService sets DataManager Display.RVCActive, then sends EVM 66102
 *      (PRIMARY_BLANK) and has AppConsole start the DriverAssist screen.
 *   2. MiniMedia arms the display driver (ExtEscape 0x18731 = 1, ddraw_ipu
 *      +0x661c) and starts the stream: UpdateOverlay(show) on its video.
 *      surface, once, no retry.
 *   3. DriverAssist sends EVM 66101 0x80000003; Desktop shows its HMI overlay
 *      (the camera screen) on its next Flash tick, once.
 *
 * ddraw_ipu UpdateOverlay:
 *   - Every show of a surface that isn't the full-screen 32-bpp HMI takes the
 *     full update path (c08aa26c) and, if armed, consumes the arm (c08aa6d4):
 *     the HMI layer gets global alpha 0 + alpha mode (+0x50 = 0, +0x5c = 1),
 *     i.e. it becomes invisible and only the camera shows.
 *   - A show of the HMI layer itself puts it back to opaque / colour key
 *     (c08aa254: +0x50 = 0xff, +0x5c = 0): the camera screen's UI is drawn
 *     over the feed, which shows through the key colour.
 *   - A show is refused while 2 other layers are visible (c08aa220).
 *   - An update without the show flag is a no-op (c08aa1f8 -> c08aa764), so
 *     our per-picture refresh can't avoid any of this.
 *   Stock order: MiniMedia's show (arm used, HMI invisible) then Desktop's
 *   show (HMI opaque + keyed) = camera with Ford's UI.
 *
 * With AutoKit in front our YV12 overlay is up and refreshed per picture, so
 * by the time Display.RVCActive tells us, the arm went to our refresh and
 * MiniMedia's single video show was refused or hidden: Ford's UI over black.
 * Restarting the camera (RCAForceResync: camera.dll reports the signal lost
 * and found, MiniMedia stops/re-arms/re-shows) brings the feed, but now
 * MiniMedia's show comes AFTER Desktop's, so the HMI ends up invisible (no UI).
 *
 * So, one sequence:
 *   t0       AKTurbo/Reverse set, video stops + hides its overlay, AutoKit's
 *            window hidden, Ford's UI shown.
 *   66101+300 ms (>= t0+700, or t0+1500 without 66101; only once RVCActive
 *            is set): RCAForceResync -> MiniMedia restarts the camera.
 *   restart +300 / +700 / +1300 / +2500 ms: Desktop re-shows its HMI overlay
 *            (EVM 66101 0x80000003 as DriverAssist sends it, plus
 *            SYNC_DESKTOP_SHOW_UI), which puts Ford's UI back over the feed
 *            whenever MiniMedia's show lands.
 *   RVCActive clears: Ford's HMI hidden, AutoKit's exe re-run, video resumed;
 *            AKTurbo/Reverse stays set until AutoKit is really in front again
 *            (or 4 s passed / AutoKit gone).
 */
#include <windows.h>
#include "akt_files.h"

typedef BOOL (*t_DPGetBool)(LPCWSTR, BYTE *);
typedef BOOL (*t_EVMSubscribe)(HANDLE, DWORD);
typedef BOOL (*t_EVMWritePubQ)(const void *);

/* CE message queues */
typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} RVC_MSGQUEUEOPTIONS;
HANDLE WINAPI CreateMsgQueue(LPCWSTR, void *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);
BOOL WINAPI SetEventData(HANDLE, DWORD);

#define EVM_DESKTOP_RESUME_FLASH 66101
#define FROM_DRIVER_ASSIST 0x80000003u
#define OUR_MARK 0x414B5442u /* data[0] of the 66101 we send ourselves */
#define FALSE_ALARM_MS 2000
#define RESTORE_FOR_MS 4000 /* AutoKit's own reopen (second instance) takes a moment */
#define LOG_AFTER_KICK_MS 5000
#define LOG_MAX 60 /* EVM lines logged per reverse */
#define VID_HIDE 2 /* AKTurbo/VideoPause data: stop writing + hide the overlay, keep it */

/* Desktop's HMI re-shows after the camera restart, ms after it. */
static const DWORD k_reshow[] = { 300, 700, 1300, 2500 };
#define K_RESHOW ((int)(sizeof(k_reshow) / sizeof(*k_reshow)))

void akb_say(const char *fmt, ...);
void akb_ford_restore(const char *why);
BOOL akb_prelaunch_busy(void);

static volatile BOOL g_reverse;
static HANDLE g_pause, g_rev_ev;
static t_EVMWritePubQ g_pub;
static BOOL g_hidden_by_us; /* AutoPlay hidden during reverse */
static BOOL g_own_session;  /* reopened by us after reverse */
static int g_count;         /* reverses with AutoKit on screen since AutoKit started */

/* The reverse in progress. */
static struct {
    int n;           /* reverse number (0: AutoKit wasn't in front) */
    BOOL active;     /* Display.RVCActive seen */
    DWORD t0;        /* tick reverse began */
    DWORD da_at;     /* DriverAssist's 66101 seen */
    DWORD ui_at;     /* Ford's UI shown again at this tick (0 = done) */
    DWORD kicked;    /* tick of the camera restart */
    int reshown;     /* Desktop re-shows done after the restart */
    int logged;      /* EVM lines logged */
} R;

/* The last few group 66/67 messages */
static struct {
    DWORD tick, id, d0, d1;
} g_ring[12];
static int g_ring_pos;

/* Also TRUE during prelaunch.c's off-screen show/hide blink, so nothing treats that as "AutoKit in front" */
BOOL akb_reverse(void)
{
    return g_reverse || akb_prelaunch_busy();
}

static BOOL autokit_visible(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    return w && IsWindowVisible(w);
}

static BOOL set_named_event(const WCHAR *name)
{
    HANDLE h = OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
    if (!h)
        return FALSE;
    SetEvent(h);
    CloseHandle(h);
    return TRUE;
}
/* Reverse with AutoKit on screen */
static void hide_ak(void)
{
    HWND ak = FindWindowW(L"AutoPlay", NULL);
    if (ak && !g_hidden_by_us) {
        ShowWindow(ak, SW_HIDE);
        g_hidden_by_us = TRUE;
    }
    set_named_event(L"AKTurbo/AkstartQuit");
}

/* Reopen the way akstart does */
static void reopen_autokit(void)
{
    WCHAR exe[MAX_PATH];
    PROCESS_INFORMATION pi;
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        HWND ak = FindWindowW(L"AutoPlay", NULL);
        akb_say("rvc: re-running %ls failed (%lu); showing the window directly", exe, GetLastError());
        if (ak)
            ShowWindow(ak, SW_SHOW);
    }
    g_hidden_by_us = FALSE;
}

/* Hide Ford's HMI first, then AutoKit back in place and in front. TRUE once AutoKit is foreground and the HMI hidden */
static BOOL restore_autokit(void)
{
    HWND ak = FindWindowW(L"AutoPlay", NULL), desk = FindWindowW(L"DESKTOP", NULL);
    DWORD pid = 0;

    if (!ak)
        return TRUE;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (IsWindowVisible(ak) && pid == GetCurrentProcessId() && !(desk && IsWindowVisible(desk)))
        return TRUE;
    set_named_event(L"SYNC_DESKTOP_HIDE_UI");
    if (desk && IsWindowVisible(desk))
        ShowWindow(desk, SW_HIDE);
    if (!IsWindowVisible(ak))
        return FALSE;
    SetWindowPos(ak, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow((HWND)((DWORD)ak | 1));
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId() && !(desk && IsWindowVisible(desk));
}

/* Show Ford's HMI exactly as AppRunner does */
static void show_ford_ui(void)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    set_named_event(L"SYNC_DESKTOP_SHOW_UI");
    if (desk) {
        ShowWindow(desk, SW_SHOW);
        SetForegroundWindow((HWND)((DWORD)desk | 1));
    }
    set_named_event(L"show");
    set_named_event(L"HandleShow");
}

/* EVM 66101 0x80000003 as DriverAssist sends it */
static void send_driver_assist_show(void)
{
    DWORD m[5] = { EVM_DESKTOP_RESUME_FLASH, 0, 8, OUR_MARK, FROM_DRIVER_ASSIST };
    if (g_pub)
        g_pub(m);
}

/* Restart the camera stream as SMService's ForceSignalResync does */
static void kick_camera(void)
{
    BOOL ok = set_named_event(L"RCAForceResync");
    R.kicked = GetTickCount() | 1;
    akb_say("rvc: camera restart at +%lu ms: %s", R.kicked - R.t0,
            ok ? "RCAForceResync set" : "RCAForceResync not found (camera not restarted)");
}

/* Desktop shows its HMI overlay again: back to opaque + colour key over
   whatever MiniMedia's restart did to it */
static void reshow_hmi(void)
{
    BOOL ok = set_named_event(L"SYNC_DESKTOP_SHOW_UI");
    send_driver_assist_show();
    R.reshown++;
    akb_say("rvc: Ford's camera screen re-shown (%d/%d) at +%lu ms after the restart%s", R.reshown, K_RESHOW,
            GetTickCount() - R.kicked, ok ? "" : " (SYNC_DESKTOP_SHOW_UI not found, EVM only)");
}

static void reverse_on(const char *why, BOOL early)
{
    BOOL front = autokit_visible();
    int i;

    memset(&R, 0, sizeof(R));
    R.t0 = GetTickCount();
    if (front) {
        R.n = ++g_count;
        if (g_rev_ev)
            SetEvent(g_rev_ev); /* before the window moves: audio route stays */
    }
    g_reverse = TRUE;
    if (g_pause) {
        SetEventData(g_pause, VID_HIDE);
        SetEvent(g_pause); /* video stops at once (it waits on this event) */
    }
    akb_ford_restore("reverse camera");
    if (!front) {
        akb_say("rvc: reverse camera on (%s) with AutoKit in the background", why);
        return;
    }
    akb_say("rvc: reverse #%d on (%s) at tick %lu with AutoKit in front",
            R.n, why, R.t0);
    if (early)
        R.da_at = R.t0;
    hide_ak();
    show_ford_ui();
    R.ui_at = (R.t0 + 400) | 1; /* again, after our overlay is surely hidden */
    /* What led up to it (EVM groups 66/67, oldest first). */
    for (i = 0; i < 12; i++) {
        int k = (g_ring_pos + i) % 12;
        if (g_ring[k].tick && R.t0 - g_ring[k].tick < 5000)
            akb_say("rvc:   before: EVM %lu (%08lx %08lx) at -%lu ms", g_ring[k].id, g_ring[k].d0, g_ring[k].d1,
                    R.t0 - g_ring[k].tick);
    }
}

/* Called every loop while reversing with AutoKit on screen. */
static void reverse_tick(void)
{
    DWORD now = GetTickCount();

    if (!R.n)
        return;
    if (R.ui_at && (int)(now - R.ui_at) >= 0) {
        R.ui_at = 0;
        show_ford_ui();
        akb_say("rvc: Ford's UI shown again at +%lu ms", now - R.t0);
    }
    /* Restart the camera once Desktop has handled DriverAssist's 66101 (its
       show would otherwise land in the middle of the restart), or after 1.5 s if no 66101 came */
    if (!R.kicked && R.active && now - R.t0 >= 700 && ((R.da_at && now - R.da_at >= 300) || now - R.t0 >= 1500))
        kick_camera();
    if (R.kicked && R.reshown < K_RESHOW && now - R.kicked >= k_reshow[R.reshown])
        reshow_hmi();
}

static HANDLE subscribe(void)
{
    HMODULE evm = LoadLibraryW(L"EVM.dll");
    t_EVMSubscribe sub = evm ? (t_EVMSubscribe)(void *)GetProcAddressW(evm, L"EVMSubscribe") : NULL;
    RVC_MSGQUEUEOPTIONS o;
    HANDLE q;

    if (evm)
        g_pub = (t_EVMWritePubQ)(void *)GetProcAddressW(evm, L"EVMWritePubQ");
    if (!sub)
        return NULL;
    memset(&o, 0, sizeof(o));
    o.dwSize = sizeof(o);
    o.dwFlags = 1; /* MSGQUEUE_NOPRECOMMIT */
    o.cbMaxMessage = 0x400;
    o.bReadAccess = TRUE;
    if (!(q = CreateMsgQueue(NULL, &o)))
        return NULL;
    if (!sub(q, 66)) { /* Desktop: pause/resume Flash, primary blank */
        CloseHandle(q);
        return NULL;
    }
    if (!sub(q, 67)) /* MiniMedia status (live video, camera) */
        akb_say("rvc: EVM group 67 subscription failed (log only)");
    return q;
}

/* Drain the queue; TRUE if DriverAssist (not we) sent 66101 0x80000003 */
static BOOL read_evm(HANDLE q)
{
    DWORD buf[0x100], got = 0, fl = 0, now;
    BOOL hit = FALSE;
    while (q && ReadMsgQueue(q, buf, sizeof(buf), &got, 0, &fl) && got >= 12) {
        DWORD d0 = got >= 16 ? buf[3] : 0, d1 = got >= 20 ? buf[4] : 0;
        now = GetTickCount();
        if (buf[0] == EVM_DESKTOP_RESUME_FLASH && d1 == FROM_DRIVER_ASSIST && d0 != OUR_MARK)
            hit = TRUE;
        g_ring[g_ring_pos].tick = now;
        g_ring[g_ring_pos].id = buf[0];
        g_ring[g_ring_pos].d0 = d0;
        g_ring[g_ring_pos].d1 = d1;
        g_ring_pos = (g_ring_pos + 1) % 12;
        if (g_reverse && R.n && R.logged < LOG_MAX && (!R.kicked || now - R.kicked < LOG_AFTER_KICK_MS)) {
            R.logged++;
            akb_say("rvc:   EVM %lu (%08lx %08lx) at +%lu ms", buf[0], d0, d1, now - R.t0);
        }
    }
    return hit;
}

/* Reverse over with AutoKit in front before: libBoxUSB's audio focus may
   follow the screen again once AutoKit really is in front (or it's gone, or
   the restore gave up) */
static void release_route(const char *why)
{
    if (g_rev_ev && WaitForSingleObject(g_rev_ev, 0) == WAIT_OBJECT_0) {
        ResetEvent(g_rev_ev);
        akb_say("rvc: AKTurbo/Reverse cleared (%s): normal audio focus rules again", why);
    }
}

static DWORD WINAPI rvc_thread(LPVOID arg)
{
    HMODULE dm = LoadLibraryW(L"DataManager.dll");
    t_DPGetBool get = dm ? (t_DPGetBool)(void *)GetProcAddressW(dm, L"DPGetValueBool") : NULL;
    BOOL was_front = FALSE;
    DWORD restore_until = 0;
    int restore_tries = 0;
    HANDLE q;
    (void)arg;

    Sleep(3000);
    if (!get) {
        akb_say("rvc: DataManager not available; reverse camera not handled");
        return 0;
    }
    q = subscribe();
    if (!q)
        akb_say("rvc: EVM subscription failed; relying on Display.RVCActive only");
    for (;;) {
        DWORD v = 0, pid = 0, poll;
        BOOL active, early;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        poll = g_reverse || restore_until || pid == GetCurrentProcessId() ? 50 : 200;
        if (q)
            WaitForSingleObject(q, poll); /* wakes at once on a Desktop/MMedia message */
        else
            Sleep(poll);
        early = read_evm(q);
        active = get(L"Display.RVCActive", (BYTE *)&v) && (v & 0xFF);
        if (!g_reverse && (active || early)) {
            if (restore_until) {
                release_route("new reverse before the last restore finished");
                restore_until = 0;
            }
            reverse_on(active && early ? "Display.RVCActive + EVM 66101"
                       : active        ? "Display.RVCActive"
                                       : "EVM 66101 from DriverAssist",
                       early);
            was_front = R.n != 0;
            R.active = active;
        } else if (g_reverse) {
            if (early && !R.da_at) {
                R.da_at = GetTickCount();
                if (R.n)
                    akb_say("rvc: DriverAssist's EVM 66101 at +%lu ms", R.da_at - R.t0);
            }
            if (active && !R.active) {
                R.active = TRUE;
                if (R.n)
                    akb_say("rvc: Display.RVCActive at +%lu ms", GetTickCount() - R.t0);
            }
            if (!active && (R.active || GetTickCount() - R.t0 > FALSE_ALARM_MS)) {
                BOOL left = g_hidden_by_us;
                g_reverse = FALSE;
                if (!R.active && R.n)
                    g_count--; /* not a reverse */
                akb_say(R.active ? "rvc: reverse camera off after %lu ms"
                                 : "rvc: DriverAssist screen without camera after %lu ms; resuming",
                        GetTickCount() - R.t0);
                if (was_front) {
                    /* HMI hidden first, then AutoKit back: no flash */
                    set_named_event(L"SYNC_DESKTOP_HIDE_UI");
                    if (left) {
                        reopen_autokit();
                        g_own_session = TRUE;
                    }
                    if (restore_autokit())
                        release_route("AutoKit back in front at once");
                    restore_until = GetTickCount() + RESTORE_FOR_MS;
                    restore_tries = 1;
                }
                R.n = 0;
                ResetEvent(g_pause); /* video comes back on the next keyframe */
            } else {
                reverse_tick();
            }
        }
        /* A session we reopened isn't AppRunner's */
        if (g_own_session && !g_reverse && !restore_until) {
            static DWORD gone_since;
            if (autokit_visible() || akb_prelaunch_busy()) {
                gone_since = 0;
            } else if (!gone_since) {
                gone_since = GetTickCount() | 1;
            } else if (GetTickCount() - gone_since > 750) {
                show_ford_ui();
                g_own_session = FALSE;
                gone_since = 0;
                akb_say("rvc: AutoKit left (session reopened after reverse); Ford's UI shown");
            }
        }
        if (restore_until) {
            /* The HMI may come back late: keep re-checking */
            BOOL ok = restore_autokit();
            restore_tries++;
            if (ok)
                release_route(FindWindowW(L"AutoPlay", NULL) ? "AutoKit back in front" : "AutoKit is gone");
            if ((int)(GetTickCount() - restore_until) >= 0) {
                akb_say(ok ? "rvc: AutoKit back in front (%d checks)" : "rvc: couldn't bring AutoKit back in front (%d checks)",
                        restore_tries);
                release_route("restore window over");
                restore_until = 0;
            }
        }
    }
    return 0;
}

void akb_rvc_start(HMODULE self)
{
    HANDLE h;
    g_pause = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/VideoPause");
    g_rev_ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/Reverse");
    if (g_rev_ev)
        ResetEvent(g_rev_ev);
    if (g_pause)
        ResetEvent(g_pause);
    if (akt_has(self, L"norvc"))
        return;
    if ((h = CreateThread(NULL, 0, rvc_thread, NULL, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
        CloseHandle(h);
    }
}
