/*
 * Starts AutoKit hidden in the background once SYNC is up, so
 * Car Auto opens instantly with the dongle link and phone already connected.
 *
 * Started at boot from HKLM\init (Launch97, Depend97 = mishell 0x3D, which
 * starts Ford's HMI); the installer adds/removes those two values. Nothing
 * depends on this process and it never needs to signal init, so a missing
 * file, a crash or a hang can't delay or block SYNC's start-up.
 */
#include <windows.h>

#define AKDIR L"\\SyncExtendedPack\\Apps\\Media\\AutoKit"
#define HMI_SETTLE_MS 20000
#define ABSENT_MS 20000
#define MAX_LAUNCHES_PER_WAKE 2

typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} MSGQUEUEOPTIONS;
#define MSGQUEUE_NOPRECOMMIT 1
HANDLE WINAPI CreateMsgQueue(LPCWSTR, MSGQUEUEOPTIONS *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);
typedef BOOL (*t_sub)(HANDLE, DWORD);

static BOOL exists(const WCHAR *p)
{
    return GetFileAttributesW(p) != 0xFFFFFFFF;
}

static const WCHAR *exe_to_run(void)
{
    WCHAR dir[MAX_PATH];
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
            if (n && exists(dir))
                return AKDIR L"\\AutoKit.exe";
        }
    }
    return AKDIR L"\\AutoKit_real.exe";
}

/* The dongle's USB driver (ceusbbox.dll) sets the named manual-reset events
   box_plugin on attach and box_plugout on detach and never clears either, so
   after a boot (or a re-enumeration) both can be set when AutoKit starts.
   AutoKit's plugout handler runs first and resets both, and then waits on the
   "connect box" page for an attach that already happened. */
static HANDLE g_plugin, g_plugout;
static int g_box_state; /* 0 unknown, 1 attached, 2 detached */

static void box_events_tidy(DWORD wait_ms)
{
    HANDLE w;
    if (!g_plugin)
        g_plugin = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"box_plugin");
    if (!g_plugout)
        g_plugout = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"box_plugout");
    if (!g_plugin || !g_plugout) {
        Sleep(wait_ms);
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
    w = g_box_state == 1 ? g_plugout : g_plugin;
    if (WaitForSingleObject(w, wait_ms) != WAIT_OBJECT_0 || FindWindowW(L"AutoPlay", NULL))
        return;
    if (g_box_state == 1) {
        ResetEvent(g_plugin); /* detached */
        g_box_state = 2;
    } else {
        ResetEvent(g_plugout); /* attached again */
        g_box_state = 1;
    }
}

static BOOL launch(HANDLE ev)
{
    PROCESS_INFORMATION pi;
    SetEvent(ev);
    if (!CreateProcessW(exe_to_run(), NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        ResetEvent(ev);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

/* Power mode from EVM 31000 (u32 at payload+4; 4/6/9 = going down, as
   SyncAppsRunner treats them). Returns -1 if no new message */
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

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    HANDLE ev, q = NULL;
    HMODULE evm;
    t_sub sub;
    MSGQUEUEOPTIONS o;
    DWORD awake_since, absent_since, now;
    BOOL awake = TRUE;
    int launches = 0, t, mode;

    (void)a; (void)b; (void)c; (void)d;
    if (!exists(AKDIR L"\\AutoKit.exe"))
        return 0;
    /* Ford's HMI up (up to 5 min), then let it settle */
    for (t = 0; t < 300 && !FindWindowW(L"DESKTOP", NULL); t++)
        Sleep(1000);
    Sleep(HMI_SETTLE_MS);

    if (!(ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/Background")))
        return 0;
    if ((evm = LoadLibraryW(L"EVM.dll")) != NULL &&
        (sub = (t_sub)(void *)GetProcAddressW(evm, L"EVMSubscribeMsg")) != NULL) {
        memset(&o, 0, sizeof(o));
        o.dwSize = sizeof(o);
        o.dwFlags = MSGQUEUE_NOPRECOMMIT;
        o.cbMaxMessage = 256;
        o.bReadAccess = TRUE;
        if ((q = CreateMsgQueue(NULL, &o)) != NULL && !sub(q, 31000)) {
            CloseHandle(q);
            q = NULL;
        }
    }
    awake_since = GetTickCount() - ABSENT_MS;
    absent_since = awake_since;
    for (;;) {
        now = GetTickCount();
        if ((mode = read_power_mode(q)) >= 0) {
            BOOL down = mode == 4 || mode == 6 || mode == 9;
            if (awake && down)
                awake = FALSE;
            else if (!awake && !down) {
                awake = TRUE;
                awake_since = now;
                launches = 0;
            }
        }
        if (FindWindowW(L"AutoPlay", NULL)) {
            absent_since = 0;
        } else {
            if (!absent_since)
                absent_since = now;
            if (awake && now - awake_since >= ABSENT_MS && now - absent_since >= ABSENT_MS &&
                launches < MAX_LAUNCHES_PER_WAKE && !exists(AKDIR L"\\noprelaunch") &&
                !exists(AKDIR L"\\installing")) { /* install.exe is replacing files */
                launches++;
                if (launch(ev))
                    absent_since = 0; /* give it time to create its window */
            }
        }
        if (FindWindowW(L"AutoPlay", NULL)) {
            g_box_state = 0; /* AutoKit's handlers own the events now */
            Sleep(2000);
        } else {
            box_events_tidy(2000);
        }
    }
    return 0;
}
