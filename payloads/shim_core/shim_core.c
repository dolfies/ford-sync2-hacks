/*
 * Shim core.
 *
 * Reads a manifest produced by `sync2hacks build` from the stick, lets the
 * user tick things with the on-screen chooser, and applies the ticked
 * actions.
 */
#include "shim_int.h"
#include "../common/ford_ui.h"

#define MAX_ENABLED 32

WCHAR g_stick[MAX_PATH], g_chooser[MAX_PATH], g_manifest[MAX_PATH], g_choices[MAX_PATH],
    g_install_log[MAX_PATH], g_finish_log[MAX_PATH];

/* sync2hacks_svc's HKLM\init Depend98: device.exe (0x14) only, REG_BINARY like
   every stock DependNN. It watches for the rescue stick, so it must run even
   when services.exe (60, which mishell 61 waits for) or the HMI never comes up. */
const BYTE SVC_DEPEND[] = { 0x14, 0x00 };
const WCHAR *const k_svc[] = { L"sync2hacks_svc.exe", NULL };

void shim_set_stick(const WCHAR *dir)
{
    size_t n;
    wcsncpy(g_stick, dir, MAX_PATH - 1);
    g_stick[MAX_PATH - 1] = 0;
    n = wcslen(g_stick);
    while (n && g_stick[n - 1] == L'\\')
        g_stick[--n] = 0;
    _snwprintf(g_chooser, MAX_PATH, L"%s\\chooser.exe", g_stick);
    _snwprintf(g_manifest, MAX_PATH, L"%s\\manifest.txt", g_stick);
    _snwprintf(g_choices, MAX_PATH, L"%s\\choices.txt", g_stick);
    _snwprintf(g_install_log, MAX_PATH, L"%s\\install.log", g_stick);
    _snwprintf(g_finish_log, MAX_PATH, L"%s\\uninstall.log", g_stick);
}

BOOL shim_find_stick(HMODULE self)
{
    WCHAR me[MAX_PATH], cand[MAX_PATH], f[MAX_PATH], first[MAX_PATH] = L"";
    WIN32_FIND_DATAW fd;
    DWORD my_crc = 0;
    HANDLE h;
    int pass;
    if (self && GetModuleFileNameW(self, me, MAX_PATH))
        my_crc = file_crc32(me);
    for (pass = 0; pass < 2; pass++) {
        if ((h = FindFirstFileW(L"\\*", &fd)) == INVALID_HANDLE_VALUE)
            break;
        do {
            BOOL mount = (fd.dwFileAttributes & FILE_ATTRIBUTE_TEMPORARY) != 0;
            /* "." would be the root, i.e. our own \Sync2Hacks (names compare without case) */
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || mount != (pass == 0) ||
                fd.cFileName[0] == L'.')
                continue;
            _snwprintf(cand, MAX_PATH, L"\\%s\\sync2hacks", fd.cFileName);
            _snwprintf(f, MAX_PATH, L"%s\\manifest.txt", cand);
            if (GetFileAttributesW(f) == INVALID_FILE_ATTRIBUTES)
                continue;
            if (!first[0])
                wcscpy(first, cand);
            _snwprintf(f, MAX_PATH, L"%s\\boot_shim.dll", cand);
            if (my_crc && file_crc32(f) == my_crc) {
                wcscpy(first, cand);
                pass = 2;
                break;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!first[0])
        return FALSE;
    shim_set_stick(first);
    return TRUE;
}

/* See chooser.c */
#define CHOOSER_APPLY_EV L"Sync2Hacks/ChooserApply"
#define CHOOSER_QUIT_EV  L"Sync2Hacks/ChooserQuit"
static HANDLE g_chooser_proc, g_chooser_quit;

static void chooser_end(void)
{
    if (g_chooser_proc) {
        if (g_chooser_quit)
            SetEvent(g_chooser_quit);
        if (WaitForSingleObject(g_chooser_proc, 3000) != WAIT_OBJECT_0)
            TerminateProcess(g_chooser_proc, 0);
        CloseHandle(g_chooser_proc);
        g_chooser_proc = NULL;
    }
    ford_ui_show();
}

static void retire_reconfig(void)
{
    WCHAR s[MAX_PATH], d[MAX_PATH];
    _snwprintf(s, MAX_PATH, L"%s\\reconfig", g_stick);
    _snwprintf(d, MAX_PATH, L"%s\\reconfig.done", g_stick);
    if (!MoveFileW(s, d) && GetLastError() == ERROR_ALREADY_EXISTS && DeleteFileW(d))
        MoveFileW(s, d);
}

static BOOL run_chooser(DWORD *exit_code)
{
    const WCHAR *path = CHOOSER_STICK;
    PROCESS_INFORMATION pi;
    HANDLE apply, h[2];
    DWORD r;
    BOOL car_copy = FALSE;
    *exit_code = 1;
    /* Prefer stick chooser */
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) {
        path = CHOOSER_CAR;
        car_copy = TRUE;
    }
    apply = CreateEventW(NULL, TRUE, FALSE, CHOOSER_APPLY_EV);
    if (!g_chooser_quit)
        g_chooser_quit = CreateEventW(NULL, TRUE, FALSE, CHOOSER_QUIT_EV);
    if (apply)
        ResetEvent(apply);
    if (g_chooser_quit)
        ResetEvent(g_chooser_quit);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(path, g_stick, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        sc_logw(L"chooser: CreateProcess %s failed (%lu)", path, GetLastError());
        if (apply) CloseHandle(apply);
        return FALSE;
    }
    CloseHandle(pi.hThread);
    sc_logw(L"chooser: %s pid %lu", path, pi.dwProcessId);
    h[0] = pi.hProcess;
    h[1] = apply;
    r = WaitForMultipleObjects(apply ? 2 : 1, h, FALSE, 10 * 60 * 1000);
    if (apply)
        CloseHandle(apply);
    if (r == WAIT_OBJECT_0 + 1) {
        *exit_code = 0;
        g_chooser_proc = pi.hProcess;
        sc_logw(L"chooser: install picked");
        if (car_copy) {
            TerminateProcess(g_chooser_proc, 0);
            CloseHandle(g_chooser_proc);
            g_chooser_proc = NULL;
        }
        return TRUE;
    }
    if (r != WAIT_OBJECT_0) {
        sc_logw(L"chooser: wait %lu; killing", r);
        TerminateProcess(pi.hProcess, 2);
        CloseHandle(pi.hProcess);
        return FALSE;
    }
    GetExitCodeProcess(pi.hProcess, exit_code);
    CloseHandle(pi.hProcess);
    sc_logw(L"chooser: exit %lu", *exit_code);
    return TRUE;
}

static char g_enabled[MAX_ENABLED][32];
static int g_nenabled;

static BOOL load_choices(void)
{
    char *buf; DWORD size; char *line, *next;
    g_nenabled = 0;
    if (!read_file_text(CHOICES_TXT, &buf, &size)) {
        sc_logw(L"load_choices: cannot read %s", CHOICES_TXT);
        return FALSE;
    }
    line = buf;
    while (line < buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (*line && line[0] != '#' && g_nenabled < MAX_ENABLED) {
            strncpy(g_enabled[g_nenabled], line, 31);
            g_enabled[g_nenabled][31] = 0;
            g_nenabled++;
        }
        line = next ? next + 1 : buf + size;
    }
    free(buf);
    sc_logw(L"load_choices: %d units enabled", g_nenabled);
    return g_nenabled > 0;
}

BOOL is_enabled(const char *name)
{
    int i;
    for (i = 0; i < g_nenabled; i++)
        if (!strcmp(g_enabled[i], name)) return TRUE;
    return FALSE;
}

static void install_persistence(void)
{
    HKEY k; DWORD disp;
    LONG r;
    int i;
    static const WCHAR *copy_names[] = {
        L"boot_shim.dll", L"chooser.exe", L"sync2hacks_svc.exe", L"manifest.txt",
    };

    ensure_dir(CAR_ROOT);
    kill_by_name(k_svc);
    for (i = 0; i < (int)(sizeof(copy_names) / sizeof(*copy_names)); i++) {
        WCHAR src[MAX_PATH], dst[MAX_PATH];
        _snwprintf(src, MAX_PATH, L"%s\\%s", STICK_ROOT, copy_names[i]);
        _snwprintf(dst, MAX_PATH, L"%s\\%s", CAR_ROOT, copy_names[i]);
        if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) continue;
        copy_file(src, dst);
    }

    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"init", 0, NULL, 0, 0, NULL, &k, &disp);
    if (r == ERROR_SUCCESS) {
        WCHAR path[MAX_PATH];
        wcscpy(path, SVC_EXE_CAR);
        RegSetValueExW(k, L"Launch98", 0, REG_SZ, (const BYTE *)path,
                       (DWORD)(wcslen(path) + 1) * 2);
        RegSetValueExW(k, L"Depend98", 0, REG_BINARY, SVC_DEPEND, sizeof(SVC_DEPEND));
        RegFlushKey(k); RegCloseKey(k);
        sc_logw(L"persistence: HKLM\\init\\Launch98 = %s", path);
    } else {
        sc_logw(L"persistence: HKLM\\init open failed (%ld)", r);
    }

    nuke_updateservice();
}

static void mark_installed(void)
{
    HANDLE h = CreateFileW(SENTINEL, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

typedef DWORD (WINAPI *t_SSPS)(LPCWSTR, DWORD, DWORD);
static void reboot_now(void)
{
    HMODULE c = GetModuleHandleW(L"coredll.dll");
    t_SSPS SSPS = (t_SSPS)GetProcAddressW(c, L"SetSystemPowerState");
    sc_logw(L"rebooting APIM");
    Sleep(500);
    if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    if (SSPS) SSPS(NULL, 0x00800000, 0x1000);
}

void shim_reboot(void)
{
    reboot_now();
}

void shim_run_once(void)
{
    DWORD rc;
    ScRunResult result;

    if (!g_stick[0] && !shim_find_stick(NULL)) {
        OutputDebugStringW(L"sync2hacks: no stick with sync2hacks\\manifest.txt");
        return;
    }
    sc_open_log();
    sc_logw(L"ford-sync2-hacks shim: tick %lu, stick %s", GetTickCount(), g_stick);
    tidy_loaders();

    if (GetFileAttributesW(MANIFEST_TXT) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"missing manifest.txt on stick; nothing to do");
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    g_prog = s2h_progress_map();
    if (!run_chooser(&rc) || rc != 0) {
        retire_reconfig();
        sc_logw(L"chooser rc=%lu; cancelled, no changes", rc);
        chooser_end();
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    if (GetFileAttributesW(CHOICES_TXT) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"chooser exited OK but wrote no choices.txt");
        chooser_end();
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    if (!load_choices()) {
        chooser_end();
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    retire_reconfig();
    result = sc_run();
    if (result != SC_RUN_OK) {
        chooser_end();
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        g_log = INVALID_HANDLE_VALUE;
        if (result == SC_RUN_BACKUP_FAILED)
            MessageBoxW(NULL, L"Update cancelled: could not back up Car Auto.\nSee install.log on the USB stick.",
                        L"SYNC 2 Hacks", MB_OK | MB_ICONEXCLAMATION | MB_TOPMOST | MB_SETFOREGROUND);
        return;
    }
    if (!g_uninstalled) {
        install_persistence();
        mark_installed();
    }
    chooser_end();
    reboot_now();
}
