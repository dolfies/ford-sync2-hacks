/*
 * Starts AutoKit hidden in the background once SYNC is in Infotainment (its
 * running power mode, reached after the startup animation), at boot and on
 * every wake, so Car Auto opens instantly with the dongle link and phone
 * already connected.
 *
 * Started at boot from HKLM\init (Launch97, Depend97 = mishell 0x3D, which
 * starts Ford's HMI); the installer adds/removes those two values. Nothing
 * depends on this process and it never needs to signal init, so a missing
 * file, a crash or a hang can't delay or block SYNC's start-up.
 */
#include <windows.h>
#include "akt_stick.h"

#define AKDIR L"\\Sync2Hacks\\AutoKit"
#define RUN_MARGIN_MS 2000 /* after SYNC reports Infotainment */

#define ABSENT_MS 10000
#define NO_MODE_MS 20000
#define MAX_LAUNCHES_PER_WAKE 2

/* EVM 31000 payload, 10 u32 (VNIGeneralSvc): APIM_Mode, CCPU_Mode,
   PowerStatus, VoltageError, TempError, InfotainmentPowered, LoadShedActive,
   transport, WakeSource, RebootSource. CCPU_Mode: 0 Infotainment, 1 VHM,
   3 WaitOn, 4 WaitSuspend, 6 Suspend, 9 DisplayOnly (door/entry wake,
   ten-minute clock). SMService copies every payload to DataManager
   SYNC.PowerMode; EVM does not replay to late subscribers. */
#define CCPU_INFOTAINMENT 0
enum { SRC_EVM = 1, SRC_DM, SRC_ASSUMED };

typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} MSGQUEUEOPTIONS;
#define MSGQUEUE_NOPRECOMMIT 1
HANDLE WINAPI CreateMsgQueue(LPCWSTR, MSGQUEUEOPTIONS *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);
BOOL WINAPI SetEventData(HANDLE, DWORD);
typedef BOOL (*t_sub)(HANDLE, DWORD);
typedef BOOL (*t_dpget)(LPCWSTR, DWORD *, void *, DWORD *);

static t_dpget g_dpget;
static HANDLE g_child; /* our last launch, until it exits */

static BOOL exists(const WCHAR *p)
{
    return GetFileAttributesW(p) != 0xFFFFFFFF;
}

static const WCHAR *exe_to_run(void)
{
    WCHAR dir[MAX_PATH], stick[MAX_PATH];
    BYTE raw[2 * MAX_PATH];
    DWORD got = 0;
    size_t n;
    HANDLE h;

    if (!exists(AKDIR L"\\AutoKit_real.exe"))
        return AKDIR L"\\AutoKit.exe";
    h = CreateFileW(AKDIR L"\\akdebug.cfg", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        ReadFile(h, raw, sizeof(raw) - 2, &got, NULL);
        CloseHandle(h);
        if (got >= 4 && raw[1] == 0) {
            memcpy(dir, raw, got & ~1u);
            dir[got / 2] = 0;
            n = wcslen(dir);
            while (n && (dir[n - 1] == L'\n' || dir[n - 1] == L'\r' || dir[n - 1] == L'\\'))
                dir[--n] = 0;
            if (n && (_wcsicmp(dir, L"auto") ? exists(dir) : akt_find_stick(stick)))
                return AKDIR L"\\AutoKit.exe";
        }
    }
    return AKDIR L"\\AutoKit_real.exe";
}

static HANDLE g_plugin, g_plugout;
static int g_box_state; /* 0 unknown, 1 attached, 2 detached */

static void idle(HANDLE q, DWORD wait_ms)
{
    if (q)
        WaitForSingleObject(q, wait_ms);
    else
        Sleep(wait_ms);
}

static void box_events_tidy(DWORD wait_ms, HANDLE q)
{
    HANDLE w[2];
    if (!g_plugin)
        g_plugin = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"box_plugin");
    if (!g_plugout)
        g_plugout = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"box_plugout");
    if (!g_plugin || !g_plugout) {
        idle(q, wait_ms);
        return;
    }
    if (FindWindowW(L"AutoPlay", NULL))
        return;
    if (g_box_state != 1 && WaitForSingleObject(g_plugin, 0) == WAIT_OBJECT_0 &&
        (g_box_state == 0 || WaitForSingleObject(g_plugout, 0) != WAIT_OBJECT_0)) {
        ResetEvent(g_plugout); /* attached (or both set: the dongle is normally there) */
        g_box_state = 1;
    } else if (g_box_state != 2 && WaitForSingleObject(g_plugout, 0) == WAIT_OBJECT_0 &&
               WaitForSingleObject(g_plugin, 0) != WAIT_OBJECT_0) {
        g_box_state = 2;
    }
    /* wait for the opposite transition only (the set one would return at once) */
    w[0] = g_box_state == 1 ? g_plugout : g_plugin;
    w[1] = q;
    if (WaitForMultipleObjects(q ? 2 : 1, w, FALSE, wait_ms) != WAIT_OBJECT_0 ||
        FindWindowW(L"AutoPlay", NULL))
        return;
    if (g_box_state == 1) {
        ResetEvent(g_plugin); /* detached */
        g_box_state = 2;
    } else {
        ResetEvent(g_plugout); /* attached again */
        g_box_state = 1;
    }
}

static BOOL akstart_running(void)
{
    HANDLE h = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/AkstartAlive");
    if (h)
        CloseHandle(h);
    return h != NULL;
}

static BOOL launch(HANDLE ev, int src, int n, DWORD since_ms)
{
    PROCESS_INFORMATION pi;
    SetEventData(ev, 0x80000000u | (DWORD)src << 24 | (DWORD)(n & 15) << 20 |
                         (since_ms < 0xFFFFF ? since_ms : 0xFFFFF));
    SetEvent(ev);
    if (!CreateProcessW(exe_to_run(), NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        ResetEvent(ev);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    if (g_child)
        CloseHandle(g_child);
    g_child = pi.hProcess;
    return TRUE;
}

static HANDLE subscribe(void)
{
    HMODULE evm = LoadLibraryW(L"EVM.dll");
    t_sub sub = evm ? (t_sub)(void *)GetProcAddressW(evm, L"EVMSubscribeMsg") : NULL;
    MSGQUEUEOPTIONS o;
    HANDLE q;

    if (!sub)
        return NULL;
    memset(&o, 0, sizeof(o));
    o.dwSize = sizeof(o);
    o.dwFlags = MSGQUEUE_NOPRECOMMIT;
    o.cbMaxMessage = 256;
    o.bReadAccess = TRUE;
    if ((q = CreateMsgQueue(NULL, &o)) != NULL && !sub(q, 31000)) {
        CloseHandle(q);
        q = NULL;
    }
    return q;
}

/* CCPU_Mode of the newest EVM 31000 on q, -1 if none */
static int read_power_mode(HANDLE q)
{
    BYTE buf[256];
    DWORD got, fl;
    int mode = -1;
    while (q && ReadMsgQueue(q, buf, sizeof(buf), &got, 0, &fl)) {
        DWORD id = buf[0] | buf[1] << 8 | buf[2] << 16 | (DWORD)buf[3] << 24;
        DWORD cb = buf[8] | buf[9] << 8;
        if (id == 31000 && cb >= 8 && got >= 20)
            mode = (int)(buf[16] | buf[17] << 8 | buf[18] << 16 | (DWORD)buf[19] << 24);
    }
    return mode;
}

/* CCPU_Mode of the last EVM 31000 SMService saw this boot, -1 if none yet */
static int dm_power_mode(void)
{
    DWORD v[10], type = 0, cb = sizeof(v);
    if (!g_dpget || g_dpget(L"SYNC.PowerMode", &type, v, &cb) != TRUE || type != 3 || cb != sizeof(v))
        return -1;
    return (int)v[1];
}

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    HANDLE ev, q, closed;
    HMODULE dm;
    DWORD t0, now, wait, absent_since, running_since = 0;
    BOOL running = FALSE;
    int launches = 0, t, mode, ccpu = -1, src = 0;

    (void)a; (void)b; (void)c; (void)d;
    if (!exists(AKDIR L"\\AutoKit.exe"))
        return 0;
    closed = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/Closed");
    if (!(ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/Background")))
        return 0;
    q = subscribe();
    if ((dm = LoadLibraryW(L"DataManager.dll")) != NULL)
        g_dpget = (t_dpget)(void *)GetProcAddressW(dm, L"DPGetValue");

    /* Ford's HMI up (up to 5 min) */
    for (t = 0; t < 300 && !FindWindowW(L"DESKTOP", NULL); t++)
        Sleep(1000);
    if (!q)
        q = subscribe();

    t0 = GetTickCount();
    absent_since = t0 - ABSENT_MS;
    for (;;) {
        now = GetTickCount();
        if ((mode = read_power_mode(q)) >= 0) {
            ccpu = mode;
            src = SRC_EVM;
        } else if ((ccpu < 0 || !q) && (mode = dm_power_mode()) >= 0) {
            ccpu = mode;
            src = SRC_DM;
        } else if (ccpu < 0 && now - t0 >= NO_MODE_MS) {
            ccpu = CCPU_INFOTAINMENT;
            src = SRC_ASSUMED;
        }
        if (ccpu >= 0 && (ccpu == CCPU_INFOTAINMENT) != running) {
            running = !running;
            if (running) {
                running_since = now;
                launches = 0;
                if (absent_since)
                    absent_since = now - ABSENT_MS; /* it had a whole power cycle to exit */
                if (closed)
                    ResetEvent(closed);
            }
        }
        if (g_child && WaitForSingleObject(g_child, 0) != WAIT_TIMEOUT) {
            CloseHandle(g_child);
            g_child = NULL;
        }
        wait = 2000;
        if (FindWindowW(L"AutoPlay", NULL)) {
            absent_since = 0;
        } else {
            if (!absent_since || g_child || akstart_running())
                absent_since = now;
            if (running && launches < MAX_LAUNCHES_PER_WAKE && !exists(AKDIR L"\\noprelaunch") &&
                !(closed && WaitForSingleObject(closed, 0) == WAIT_OBJECT_0) &&
                !exists(AKDIR L"\\installing")) { /* the installer is replacing files */
                if (now - running_since < RUN_MARGIN_MS) {
                    wait = RUN_MARGIN_MS - (now - running_since);
                } else if (now - absent_since >= ABSENT_MS) {
                    launches++;
                    if (launch(ev, src, launches, now - running_since))
                        absent_since = 0;
                }
            }
        }
        if (FindWindowW(L"AutoPlay", NULL)) {
            g_box_state = 0; /* AutoKit's handlers own the events now */
            idle(q, wait);
        } else {
            box_events_tidy(wait, q);
        }
    }
    return 0;
}
