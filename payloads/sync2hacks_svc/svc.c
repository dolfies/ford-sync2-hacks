/*
 * ford-sync2-hacks persistent service. Watches for plugged in sticks and magic keybinds.
 */
#include <windows.h>
#include "../shim_core/shim_core.h"

typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} MSGQUEUEOPTIONS;
#define MSGQUEUE_NOPRECOMMIT 1
HANDLE WINAPI CreateMsgQueue(LPCWSTR, MSGQUEUEOPTIONS *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);
typedef BOOL (*t_EVMSubscribe)(HANDLE, DWORD);

#define KEY_POWER 11041
#define KEY_SEEK_PREV 11006
#define COMBO_HOLD_MS 3000  /* both held this long */
#define COMBO_PAIR_MS 3000  /* second press this soon after the first */
#define RUNNER L"\\Sync2Hacks\\AppRunner.exe"
#define RUNNER_MUTEX L"Sync2Hacks/RunnerMutex"
#define TC_EXE L"\\Sync2Hacks\\TotalCommander\\TotalCmd.exe"
#define TC_ARG L"/Sync2Hacks/TotalCommander/TotalCmd.exe"

void uart_boot(void);  /* uart.c: debug UART off with tweak_no_debug_uart */
void klog_start(void); /* klog.c: kernel debug log to the stick with debug logging */

static BOOL exists(const WCHAR *p)
{
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

static BOOL find_on_stick(const WCHAR *file, WCHAR *dir)
{
    WIN32_FIND_DATAW fd;
    WCHAR p[MAX_PATH];
    HANDLE h = FindFirstFileW(L"\\*", &fd);
    BOOL found = FALSE;
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    do {
        if ((fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_TEMPORARY)) !=
            (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_TEMPORARY) || fd.cFileName[0] == L'.')
            continue;
        _snwprintf(dir, MAX_PATH, L"\\%s\\sync2hacks", fd.cFileName);
        _snwprintf(p, MAX_PATH, L"%s\\%s", dir, file);
        found = exists(p);
    } while (!found && FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

static BOOL hand_off(const WCHAR *dir, const WCHAR *args)
{
    PROCESS_INFORMATION pi;
    WCHAR exe[MAX_PATH], cmd[16];
    _snwprintf(exe, MAX_PATH, L"%s\\apply.exe", dir);
    wcsncpy(cmd, args ? args : L"", 15);
    cmd[15] = 0;
    if (!exists(exe) || !CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi))
        return FALSE;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

static void mark_done(const WCHAR *dir, const WCHAR *name)
{
    WCHAR s[MAX_PATH], done[MAX_PATH];
    _snwprintf(s, MAX_PATH, L"%s\\%s", dir, name);
    _snwprintf(done, MAX_PATH, L"%s\\%s.done", dir, name);
    DeleteFileW(done);
    MoveFileW(s, done);
}

static void open_tc(void)
{
    PROCESS_INFORMATION pi;
    HANDLE m;
    if (!exists(TC_EXE) || !exists(RUNNER))
        return;
    if ((m = CreateMutexW(NULL, FALSE, RUNNER_MUTEX)) != NULL) {
        BOOL busy = GetLastError() == ERROR_ALREADY_EXISTS;
        CloseHandle(m);
        if (busy)
            return;
    }
    if (CreateProcessW(RUNNER, TC_ARG, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

static BOOL c_power, c_seek, c_fired, c_paired;
static DWORD c_t_power, c_t_seek, c_t_both;

static BOOL combo_key(DWORD id, BOOL down, DWORD now)
{
    if (id == KEY_POWER) {
        if (down && !c_power) c_t_power = now;
        c_power = down;
    } else if (id == KEY_SEEK_PREV) {
        if (down && !c_seek) c_t_seek = now;
        c_seek = down;
    } else {
        return FALSE;
    }
    if (!c_power && !c_seek)
        c_fired = FALSE;
    c_paired = c_power && c_seek &&
               (c_t_power > c_t_seek ? c_t_power - c_t_seek : c_t_seek - c_t_power) <= COMBO_PAIR_MS;
    c_t_both = c_t_power > c_t_seek ? c_t_power : c_t_seek;
    return TRUE;
}

static BOOL combo_due(DWORD now)
{
    if (c_fired || !c_paired || (LONG)(now - c_t_both) < COMBO_HOLD_MS)
        return FALSE;
    c_fired = TRUE;
    return TRUE;
}

static DWORD WINAPI combo_thread(LPVOID arg)
{
    static BYTE buf[0x1000];
    MSGQUEUEOPTIONS o;
    t_EVMSubscribe sub = NULL;
    HANDLE q = NULL;
    HMODULE evm;
    (void)arg;
    for (;;) {
        if (!sub && (evm = LoadLibraryW(L"EVM.dll")) != NULL)
            sub = (t_EVMSubscribe)(void *)GetProcAddressW(evm, L"EVMSubscribe");
        if (sub && !q) {
            memset(&o, 0, sizeof(o));
            o.dwSize = sizeof(o);
            o.dwFlags = MSGQUEUE_NOPRECOMMIT;
            o.cbMaxMessage = sizeof(buf);
            o.bReadAccess = TRUE;
            q = CreateMsgQueue(NULL, &o);
        }
        if (q && sub(q, 11))
            break;
        Sleep(5000);
    }
    for (;;) {
        DWORD got = 0, fl = 0;
        if (ReadMsgQueue(q, buf, sizeof(buf), &got, c_paired && !c_fired ? 50 : INFINITE, &fl) && got >= 12) {
            DWORD id = buf[0] | buf[1] << 8 | buf[2] << 16 | (DWORD)buf[3] << 24;
            DWORD cb = buf[8] | buf[9] << 8;
            combo_key(id, cb > 0 && (buf[12] & 1), GetTickCount());
        }
        if (combo_due(GetTickCount()))
            open_tc();
    }
    return 0;
}

#define SERVICES_SETTLE_MS 30000 /* after the HMI appears */

/* Recover from a dead patched service */
static DWORD WINAPI services_check_thread(LPVOID arg)
{
    int i;
    (void)arg;
    for (i = 0; i < 600 && !FindWindowW(L"DESKTOP", NULL); i++)
        Sleep(1000);
    Sleep(SERVICES_SETTLE_MS);
    if (shim_dead_services() && shim_restore_services(L"patched DLL not running"))
        shim_reboot();
    return 0;
}

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    WCHAR dir[MAX_PATH];
    HANDLE t;
    (void)a; (void)b; (void)c; (void)d;
    if (shim_uninstall_pending())
        shim_finish();
    else
        shim_boot_tidy();
    if ((t = CreateThread(NULL, 0, combo_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(t);
    if (!shim_uninstall_pending()) {
        uart_boot();
        klog_start();
        if ((t = CreateThread(NULL, 0, services_check_thread, NULL, 0, NULL)) != NULL)
            CloseHandle(t);
    }
    for (;;) {
        if (find_on_stick(L"rescue", dir)) {
            int n = shim_restore_services(L"rescue stick");
            mark_done(dir, L"rescue");
            if (n)
                shim_reboot();
        } else if (shim_uninstall_pending()) {
            if (find_on_stick(L"apply.exe", dir) && hand_off(dir, L"/finish"))
                return 0;
        } else if (FindWindowW(L"DESKTOP", NULL) && find_on_stick(L"reconfig", dir)) {
            Sleep(1000);
            mark_done(dir, L"reconfig");
            if (hand_off(dir, NULL))
                return 0;
            shim_set_stick(dir);
            shim_run_once();
        }
        Sleep(2000);
    }
}
