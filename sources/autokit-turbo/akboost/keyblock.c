/*
 * Keep car buttons away from Ford while AutoKit is in front, and keep Ford's
 * hidden HMI quiet.
 *
 * Buttons are EVM broadcasts, so they can't be consumed.
 * Instead the kernel driver akbtn.dll (akbtn/akbtn.c) hooks the button
 * service's publish call and, while we hold a "grab", renumbers presses to
 * 199xxx, which only keys.c listens to. Volume, power and mute always reach
 * Ford. The driver is loaded here on first use (HKLM\Drivers\AKBtn +
 * ActivateDeviceEx; not at boot) and the grab is a 2 s lease renewed every
 * 250 ms while AutoKit is in front, so buttons go back to Ford by themselves
 * if AutoKit dies. After AutoKit leaves the front the grab is held while any
 * button is still down and for another 600 ms, so the release of the button
 * that exited (Eject) doesn't run.
 *
 * Also while AutoKit is in front: Desktop.exe's HMI booster (priority 230)
 * wakes on every touch  and raises the hidden Flash thread to 248,
 * causing touches to lag AutoKit. Its settings live in Desktop's
 * FlashHost object. They're modified and put back when AutoKit leaves the front.
 */
#include <windows.h>
#include "akt_files.h"
#include "akt_toolhelp.h"

void akb_say(const char *fmt, ...);
BOOL akb_reverse(void);
BOOL akb_keys_any_down(void);

typedef BOOL (*t_rpm)(HANDLE, LPCVOID, LPVOID, DWORD, LPDWORD);
typedef BOOL (*t_wpm)(HANDLE, LPVOID, LPCVOID, DWORD, LPDWORD);
typedef HANDLE (*t_activate)(LPCWSTR, DWORD, DWORD, LPVOID);

static t_rpm g_rpm;
static t_wpm g_wpm;
static AKT_TOOLHELP g_th;
static DWORD g_desktop_pid;
static HMODULE g_self;

static DWORD find_desktop(void)
{
    AKT_PROCESSENTRY pe;
    DWORD pid = 0;
    HANDLE s;
    BOOL more;

    if (!g_th.snapshot || (s = g_th.snapshot(AKT_TH32CS_SNAPPROCESS, 0)) == INVALID_HANDLE_VALUE)
        return 0;
    pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    for (more = g_th.proc_first(s, &pe); more; more = g_th.proc_next(s, &pe)) {
        if (!_wcsicmp(pe.szExeFile, L"Desktop.exe")) {
            pid = pe.th32ProcessID;
            break;
        }
        pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    }
    akt_th_close(&g_th, s);
    return pid;
}

#define IOCTL_AKB_GRAB 0x80002000u
#define IOCTL_AKB_STATUS 0x80002004u
#define GRAB_LEASE_MS 2000

typedef struct { DWORD ms, npass, pass[4]; } AkbGrab;
typedef struct { DWORD version, hooked, grabbing, grabbed, passed; } AkbStatus;

static HANDLE g_akb = INVALID_HANDLE_VALUE;
static BOOL g_blocked;

static BOOL akb_status(AkbStatus *st)
{
    DWORD got = 0;
    memset(st, 0, sizeof(*st));
    return DeviceIoControl(g_akb, IOCTL_AKB_STATUS, NULL, 0, st, sizeof(*st), &got, NULL);
}

/* Opens AKB1:, loading the driver first if needed. FALSE = unavailable */
static BOOL driver_open(void)
{
    WCHAR dll[MAX_PATH], marker[MAX_PATH];
    t_activate act;
    HANDLE mf;
    AkbStatus st;
    HANDLE dev;
    HKEY k;
    DWORD disp, v;

    g_akb = CreateFileW(L"AKB1:", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_akb == INVALID_HANDLE_VALUE) {
        /* the installer stages akbtn.dll.new while the loaded driver locks akbtn.dll */
        if (akt_path(g_self, marker, L"akbtn.dll.new") && GetFileAttributesW(marker) != 0xFFFFFFFF &&
            akt_path(g_self, dll, L"akbtn.dll")) {
            SetFileAttributesW(dll, FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(dll);
            akb_say("keyblock: staged akbtn.dll %s", MoveFileW(marker, dll) ? "installed" : "NOT installed");
        }
        if (!akt_path(g_self, dll, L"akbtn.dll") || GetFileAttributesW(dll) == 0xFFFFFFFF) {
            akb_say("keyblock: akbtn.dll missing");
            return FALSE;
        }
        if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"Drivers\\AKBtn", 0, NULL, 0, 0, NULL, &k, &disp) != ERROR_SUCCESS)
            return FALSE;
        RegSetValueExW(k, L"Dll", 0, REG_SZ, (const BYTE *)dll, (DWORD)(wcslen(dll) + 1) * 2);
        RegSetValueExW(k, L"Prefix", 0, REG_SZ, (const BYTE *)L"AKB", 8);
        v = 1;
        RegSetValueExW(k, L"Index", 0, REG_DWORD, (const BYTE *)&v, 4);
        v = 0; /* kernel mode: the button service it hooks lives in the kernel */
        RegSetValueExW(k, L"Flags", 0, REG_DWORD, (const BYTE *)&v, 4);
        RegCloseKey(k);
        /* If loading the driver ever takes SYNC down, this marker survives the restart and the driver isn't tried again */
        if (akt_path(g_self, marker, L"akbtn_loading") && GetFileAttributesW(marker) != 0xFFFFFFFF) {
            akb_say("keyblock: akbtn.dll was being loaded when SYNC last went down; not loading it again");
            return FALSE;
        }
        mf = CreateFileW(marker, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (mf != INVALID_HANDLE_VALUE) {
            FlushFileBuffers(mf);
            CloseHandle(mf);
        }
        act = (t_activate)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"ActivateDeviceEx");
        dev = act ? act(L"Drivers\\AKBtn", 0, 0, NULL) : NULL;
        DeleteFileW(marker);
        if (!dev || dev == INVALID_HANDLE_VALUE) {
            akb_say("keyblock: loading akbtn.dll failed (%lu)", GetLastError());
            return FALSE;
        }
        akb_say("keyblock: akbtn.dll driver loaded");
        g_akb = CreateFileW(L"AKB1:", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
        if (g_akb == INVALID_HANDLE_VALUE) {
            akb_say("keyblock: can't open AKB1: (%lu)", GetLastError());
            return FALSE;
        }
    }
    if (!akb_status(&st) || !st.hooked) {
        akb_say("keyblock: driver loaded but the button service isn't the expected version; not hooked");
        CloseHandle(g_akb);
        g_akb = INVALID_HANDLE_VALUE;
        return FALSE;
    }
    akb_say("keyblock: button hook active (driver v%lu)", st.version);
    return TRUE;
}

static BOOL driver_grab(BOOL on)
{
    AkbGrab g = { on ? GRAB_LEASE_MS : 0, 4, { 11008, 11009, 11041, 11047 } }; /* volume -/+, power, mute */
    DWORD got = 0;
    return DeviceIoControl(g_akb, IOCTL_AKB_GRAB, &g, sizeof(g), NULL, 0, &got, NULL);
}

/* HMI idle: Desktop's FlashHost settings */
#define FH_NORMAL_TIMER 0xe2c
#define FH_FAST_TIMER 0xe30
#define FH_PRIO 0xe38
#define FH_FAST_PRIO 0xe3c
#define FH_MIN_WAIT 0x10bc
#define FH_MAX_WAIT 0x10c0
#define FH_TRANSITION_WAIT 0x10c4

typedef struct { DWORD off, orig, idle; } FhField;
static const FhField g_fh[] = {
    { FH_NORMAL_TIMER, 500, 500 }, { FH_FAST_TIMER, 66, 500 }, { FH_PRIO, 250, 252 }, { FH_FAST_PRIO, 248, 252 },
    { FH_MIN_WAIT, 5, 200 },       { FH_MAX_WAIT, 500, 500 },  { FH_TRANSITION_WAIT, 10, 10 },
};
#define NFH (sizeof(g_fh) / sizeof(*g_fh))
static BOOL g_hmi_idle;
/* keyblock_thread vs akb_keyblock_release (rvc / power-down threads) */
static CRITICAL_SECTION g_kb_cs;
static BOOL g_kb_cs_ok;

/* 1 = done / already so, 0 = failed (retry), -1 = unknown layout */
static int set_hmi_idle(BOOL idle)
{
    HWND w = FindWindowW(L"DESKTOP", NULL);
    DWORD obj = w ? (DWORD)GetWindowLongW(w, GWL_USERDATA) : 0, cur[NFH], n;
    BOOL is_orig = TRUE, is_idle = TRUE;
    HANDLE h;
    unsigned i;
    int ret = 0;

    if (!obj)
        return 0;
    if (!g_desktop_pid && !(g_desktop_pid = find_desktop()))
        return 0;
    if (!(h = OpenProcess(PROCESS_ALL_ACCESS, FALSE, g_desktop_pid))) {
        g_desktop_pid = 0;
        return 0;
    }
    for (i = 0; i < NFH; i++) {
        if (!g_rpm(h, (LPCVOID)(obj + g_fh[i].off), &cur[i], 4, &n) || n != 4) {
            akb_say("hmiidle: can't read Desktop's FlashHost at %08lx (%lu)", obj, GetLastError());
            ret = -1;
            goto out;
        }
        is_orig &= cur[i] == g_fh[i].orig;
        is_idle &= cur[i] == g_fh[i].idle;
    }
    if (idle ? is_idle : is_orig) {
        ret = 1;
        goto out;
    }
    if (!is_orig && !is_idle) {
        akb_say("hmiidle: unexpected FlashHost values %lu %lu %lu %lu %lu %lu %lu; left alone", cur[0], cur[1], cur[2],
                cur[3], cur[4], cur[5], cur[6]);
        ret = -1;
        goto out;
    }
    ret = 1;
    for (i = 0; i < NFH; i++) {
        DWORD v = idle ? g_fh[i].idle : g_fh[i].orig;
        if (cur[i] != v && (!g_wpm(h, (LPVOID)(obj + g_fh[i].off), &v, 4, &n) || n != 4))
            ret = 0;
    }
out:
    CloseHandle(h);
    return ret;
}

static BOOL autokit_in_front(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD pid = 0;
    if (!w || !IsWindowVisible(w) || akb_reverse())
        return FALSE;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static DWORD WINAPI keyblock_thread(LPVOID arg)
{
    int hfails = 0, r;
    BOOL first = TRUE; /* also undoes changes left by a crashed AutoKit */
    BOOL grab_on, hmi_on = !arg;
    (void)arg;

    Sleep(3000); /* debug strings at process start are lost */
    grab_on = driver_open();
    while (grab_on || hmi_on) {
        BOOL front = autokit_in_front(), want;
        static DWORD last_front;
        if (front)
            last_front = GetTickCount();
        /* Hold the grab past leaving the front until keys are up + 600 ms */
        want = front || (!akb_reverse() && g_blocked &&
                         (akb_keys_any_down() || GetTickCount() - last_front < 600));
        EnterCriticalSection(&g_kb_cs);
        if (grab_on && (want || g_blocked)) {
            if (!driver_grab(want)) {
                akb_say("keyblock: grab failed (%lu)", GetLastError());
                grab_on = FALSE;
            } else if (want != g_blocked) {
                AkbStatus st;
                akb_status(&st);
                akb_say("keyblock: car buttons %s (%lu presses kept from Ford so far)",
                        want ? "kept from Ford (AutoKit in front)" : "back to Ford", st.grabbed);
                g_blocked = want;
            }
        }
        if (hmi_on && (front || g_hmi_idle || first)) {
            r = set_hmi_idle(front);
            if (r < 0) {
                hmi_on = FALSE;
            } else if (r == 0) {
                if (++hfails >= 20) {
                    akb_say("hmiidle: giving up");
                    hmi_on = FALSE;
                }
            } else {
                hfails = 0;
                if (front != g_hmi_idle)
                    akb_say("hmiidle: Ford HMI %s", front ? "idling, no touch boost (AutoKit in front)" : "back to normal");
                g_hmi_idle = front;
            }
        }
        LeaveCriticalSection(&g_kb_cs);
        first = FALSE;
        Sleep(front || g_blocked ? 100 : 500);
    }
    return 0;
}

/* Buttons and Desktop's FlashHost back to Ford right now */
void akb_keyblock_release(const char *why)
{
    if (!g_kb_cs_ok)
        return;
    EnterCriticalSection(&g_kb_cs);
    if (g_blocked && g_akb != INVALID_HANDLE_VALUE && driver_grab(FALSE)) {
        g_blocked = FALSE;
        akb_say("keyblock: car buttons back to Ford (%s)", why);
    }
    if (g_hmi_idle && set_hmi_idle(FALSE) > 0) {
        g_hmi_idle = FALSE;
        akb_say("hmiidle: Ford HMI back to normal (%s)", why);
    }
    LeaveCriticalSection(&g_kb_cs);
}

void akb_keyblock_stop(void)
{
    if (g_blocked && g_akb != INVALID_HANDLE_VALUE && driver_grab(FALSE))
        g_blocked = FALSE;
    if (g_hmi_idle && set_hmi_idle(FALSE) > 0)
        g_hmi_idle = FALSE;
}

void akb_keyblock_start(HMODULE self)
{
    HMODULE k = GetModuleHandleW(L"coredll.dll");
    HANDLE h;

    if (akt_has(self, L"nokeyblock"))
        return;
    g_self = self;
    InitializeCriticalSection(&g_kb_cs);
    g_kb_cs_ok = TRUE;
    g_rpm = (t_rpm)(void *)GetProcAddressW(k, L"ReadProcessMemory");
    g_wpm = (t_wpm)(void *)GetProcAddressW(k, L"WriteProcessMemory");
    if (!g_rpm || !g_wpm || !akt_toolhelp(&g_th) || !g_th.proc_first)
        return;
    if ((h = CreateThread(NULL, 0, keyblock_thread, (LPVOID)(akt_has(self, L"nohmiidle") ? 1 : 0), 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL);
        CloseHandle(h);
    }
}
