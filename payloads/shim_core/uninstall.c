#include "shim_int.h"

#define PENDING CAR_ROOT L"\\uninstall.pending"

BOOL g_uninstalled;

typedef struct {
    DWORD dwSize;
    HANDLE hDevice, hParentDevice;
    WCHAR szLegacyName[6], szDeviceKey[MAX_PATH], szDeviceName[MAX_PATH], szBusName[MAX_PATH];
} SC_DEVMGR_DEVICE_INFORMATION;
typedef HANDLE (*t_finddev)(DWORD, LPCVOID, SC_DEVMGR_DEVICE_INFORMATION *);
typedef BOOL (*t_onhandle)(HANDLE);
typedef HANDLE (*t_getsvc)(LPWSTR, LPWSTR, LPDWORD);

/* SyncExtPack service */
static void deregister_updateservice(void)
{
    HMODULE c = GetModuleHandleW(L"coredll.dll");
    t_getsvc getsvc = (t_getsvc)(void *)GetProcAddressW(c, L"GetServiceHandle");
    t_onhandle dereg = (t_onhandle)(void *)GetProcAddressW(c, L"DeregisterService");
    WCHAR sub[128], dll[MAX_PATH], pfx[16], inst[24];
    DWORD idx, nl, n, type, index;
    HKEY k, sk;
    HANDLE h;
    if (!getsvc || !dereg || RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Services", 0, 0, &k) != ERROR_SUCCESS)
        return;
    for (idx = 0;; idx++) {
        nl = 128;
        if (RegEnumKeyExW(k, idx, sub, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (RegOpenKeyExW(k, sub, 0, 0, &sk) != ERROR_SUCCESS)
            continue;
        n = sizeof(dll);
        memset(pfx, 0, sizeof(pfx));
        if (RegQueryValueExW(sk, L"Dll", NULL, &type, (BYTE *)dll, &n) == ERROR_SUCCESS && type == REG_SZ &&
            wcsistr(dll, L"UpdateService")) {
            n = sizeof(pfx) - 2;
            RegQueryValueExW(sk, L"Prefix", NULL, &type, (BYTE *)pfx, &n);
            n = sizeof(index);
            if (RegQueryValueExW(sk, L"Index", NULL, &type, (BYTE *)&index, &n) != ERROR_SUCCESS)
                index = 0;
            _snwprintf(inst, 24, L"%s%lu:", pfx, index);
            if (pfx[0] && (h = getsvc(inst, NULL, NULL)) != NULL && h != INVALID_HANDLE_VALUE)
                sc_logw(L"uninstall: stopping %s (%s): %s", sub, inst, dereg(h) ? L"ok" : L"FAILED");
        }
        RegCloseKey(sk);
    }
    RegCloseKey(k);
}

void release_locks(void)
{
    HMODULE c = GetModuleHandleW(L"coredll.dll");
    t_finddev finddev = (t_finddev)(void *)GetProcAddressW(c, L"FindFirstDevice");
    t_onhandle deact = (t_onhandle)(void *)GetProcAddressW(c, L"DeactivateDevice");
    SC_DEVMGR_DEVICE_INFORMATION di;
    HANDLE s;
    kill_by_name(k_svc);
    memset(&di, 0, sizeof(di));
    di.dwSize = sizeof(di);
    if (finddev && deact && (s = finddev(0 /* DeviceSearchByLegacyName */, L"AKB1:", &di)) != INVALID_HANDLE_VALUE) {
        FindClose(s);
        sc_logw(L"uninstall: unloading akbtn.dll: %s", deact(di.hDevice) ? L"ok" : L"FAILED");
        Sleep(200);
    }
    deregister_updateservice();
    nuke_updateservice();
}

void nuke_updateservice(void)
{
    HKEY k;
    int i;

    if (GetFileAttributesW(L"\\windows\\UpdateService.dll") == INVALID_FILE_ATTRIBUTES)
        return;

    sc_logw(L"nuking SyncExtPack's proprietary update mechanism...");
    if (DeleteFileW(L"\\windows\\UpdateService.dll"))
        sc_logw(L"removed \\windows\\UpdateService.dll");

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Services", 0, 0, &k) == ERROR_SUCCESS) {
        WCHAR names[16][128];
        int n = 0;
        DWORD idx = 0, nl;
        WCHAR sub[128];
        while (n < 16) {
            HKEY sk;
            WCHAR dll[MAX_PATH];
            DWORD dlen = sizeof(dll), type = 0;
            nl = 128;
            if (RegEnumKeyExW(k, idx++, sub, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
                break;
            if (RegOpenKeyExW(k, sub, 0, 0, &sk) != ERROR_SUCCESS)
                continue;
            if (RegQueryValueExW(sk, L"Dll", NULL, &type, (BYTE *)dll, &dlen) == ERROR_SUCCESS
                && type == REG_SZ && wcsistr(dll, L"UpdateService") != NULL)
                wcscpy(names[n++], sub);
            RegCloseKey(sk);
        }
        for (i = 0; i < n; i++) {
            RegDeleteKeyW(k, names[i]);
            sc_logw(L"removed HKLM\\Services\\%s", names[i]);
        }
        RegCloseKey(k);
    }

    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"init", 0, 0, &k) == ERROR_SUCCESS) {
        WCHAR launches[8][64];
        int ln = 0;
        DWORD idx = 0;
        WCHAR vname[64], buf[MAX_PATH];
        DWORD vn, blen, type;
        while (ln < 8) {
            vn = 64; blen = sizeof(buf); type = 0;
            if (RegEnumValueW(k, idx++, vname, &vn, NULL, &type, (BYTE *)buf, &blen) != ERROR_SUCCESS)
                break;
            if (type != REG_SZ || wcsncmp(vname, L"Launch", 6) != 0)
                continue;
            if (wcsistr(buf, L"UpdateService") != NULL)
                wcscpy(launches[ln++], vname);
        }
        for (i = 0; i < ln; i++) {
            WCHAR dep[64];
            _snwprintf(dep, 64, L"Depend%s", launches[i] + 6);
            RegDeleteValueW(k, launches[i]);
            RegDeleteValueW(k, dep);
            sc_logw(L"removed HKLM\\init\\%s (UpdateService)", launches[i]);
        }
        RegFlushKey(k);
        RegCloseKey(k);
    }
}

static void wipe(const WCHAR *dir, const WCHAR *keep)
{
    WCHAR pat[MAX_PATH], sub[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    if (keep && !_wcsicmp(dir, keep))
        return;
    _snwprintf(pat, MAX_PATH, L"%s\\*", dir);
    if ((h = FindFirstFileW(pat, &fd)) != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
                continue;
            _snwprintf(sub, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                wipe(sub, keep);
            } else {
                SetFileAttributesW(sub, FILE_ATTRIBUTE_NORMAL);
                if (!DeleteFileW(sub) && !gone())
                    in_use(sub);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!RemoveDirectoryW(dir) && !gone() && !keep) {
        _snwprintf(sub, MAX_PATH, L"%s\\", dir);
        in_use(sub);
    }
}

static void pending_add(HANDLE f, const WCHAR *p)
{
    char a[MAX_PATH * 3];
    DWORD got;
    int n = WideCharToMultiByte(CP_UTF8, 0, p, -1, a, sizeof(a) - 3, NULL, NULL);
    if (n <= 0)
        return;
    a[n - 1] = '\r';
    a[n] = '\n';
    WriteFile(f, a, n + 1, &got, NULL);
}

static void uninstall_arm(WCHAR (*left)[MAX_PATH], int nleft)
{
    WCHAR src[MAX_PATH];
    HANDLE f;
    HKEY k;
    DWORD disp;
    int i;
    ensure_dir(CAR_ROOT);
    _snwprintf(src, MAX_PATH, L"%s\\sync2hacks_svc.exe", STICK_ROOT);
    if (!wexists(SVC_EXE_CAR) && !copy_file(src, SVC_EXE_CAR)) {
        sc_logw(L"uninstall: could not keep sync2hacks_svc; run the uninstall again");
        return;
    }
    f = CreateFileW(PENDING, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    for (i = 0; i < nleft; i++)
        pending_add(f, left[i]);
    CloseHandle(f);
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"init", 0, NULL, 0, 0, NULL, &k, &disp) == ERROR_SUCCESS) {
        RegSetValueExW(k, L"Launch98", 0, REG_SZ, (const BYTE *)SVC_EXE_CAR, sizeof(SVC_EXE_CAR));
        RegSetValueExW(k, L"Depend98", 0, REG_BINARY, SVC_DEPEND, sizeof(SVC_DEPEND));
        RegFlushKey(k);
        RegCloseKey(k);
    }
    sc_logw(L"uninstall: %d path(s) in use: sync2hacks_svc deletes them at the next boot, "
            L"then a sync2hacks stick's apply.exe removes it (this one, if left in)", nleft);
}

void uninstall_finish(void)
{
    wipe(CAR_ROOT, NULL);
    wipe(SEP_ROOT, NULL);
    g_uninstalled = TRUE;
    tidy_loaders();
    if (!g_nleft) {
        sc_logw(L"uninstall: everything removed");
        return;
    }
    uninstall_arm(g_left, g_nleft);
}

BOOL shim_uninstall_pending(void)
{
    return wexists(PENDING);
}

void tidy_loaders(void)
{
    WIN32_FIND_DATAW fd;
    WCHAR p[MAX_PATH];
    HANDLE h = FindFirstFileW(L"\\windows\\S2HBoot*.dll", &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    do {
        _snwprintf(p, MAX_PATH, L"\\windows\\%s", fd.cFileName);
        SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(p) && !gone())
            in_use(p);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static void delete_queued(void)
{
    char *buf, *line, *next, *left;
    DWORD size, n = 0;
    WCHAR p[MAX_PATH];
    if (!read_file_text(DELETE_LATER, &buf, &size))
        return;
    left = malloc(size + 64);
    for (line = buf; left && line < buf + size; line = next ? next + 1 : buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (!*line) continue;
        if (!MultiByteToWideChar(CP_UTF8, 0, line, -1, p, MAX_PATH)) continue;
        SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(p) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
            n += _snprintf(left + n, size + 64 - n, "%s\r\n", line);
    }
    DeleteFileW(DELETE_LATER);
    if (left && n)
        append_file(DELETE_LATER, left, n);
    free(left);
    free(buf);
}

void shim_boot_tidy(void)
{
    static const WCHAR *const f[] = {
        L"\\windows\\UpdateInstaller.dll",
        L"\\8inchSkins\\Ford\\Sync\\Apps\\Home\\Wallpapers\\Installer.jpg",
        L"\\8inchSkins\\Lincoln\\Sync\\Apps\\Home\\Wallpapers\\Installer.jpg", NULL,
    };
    int i;
    tidy_loaders();
    delete_queued();
    for (i = 0; f[i]; i++)
        if (wexists(f[i])) {
            SetFileAttributesW(f[i], FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(f[i]);
        }
    do_reg_repl("SOFTWARE\\Ford\\DataManager\\gns\\Wallpaper|CurrentWallpaper|Installer.jpg|Default.png");
}

void shim_finish(void)
{
    WCHAR self[MAX_PATH], path[MAX_PATH], v[MAX_PATH];
    char *buf, *line, *next;
    DWORD size, n, type;
    BOOL as_svc;
    HKEY k;
    int len;
    GetModuleFileNameW(NULL, self, MAX_PATH);
    as_svc = !_wcsicmp(self, SVC_EXE_CAR);
    if (!as_svc) {
        if (g_stick[0] || shim_find_stick(NULL))
            g_log = CreateFileW(FINISH_LOG, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, NULL);
        kill_by_name(k_svc);
        Sleep(500);
    }
    sc_logw(L"uninstall finish (%s)", as_svc ? L"sync2hacks_svc at boot" : L"apply.exe");
    if (read_file_text(PENDING, &buf, &size)) {
        for (line = buf; line < buf + size; line = next ? next + 1 : buf + size) {
            if ((next = strchr(line, '\n')) != NULL)
                *next = 0;
            trim(line);
            if (!*line)
                continue;
            a2w(line, path, MAX_PATH);
            len = (int)wcslen(path);
            if (len > 1 && path[len - 1] == L'\\') {
                path[len - 1] = 0;
                wipe(path, as_svc ? CAR_ROOT : NULL);
            } else {
                SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(path);
            }
            sc_logw(L"  %s %s", path, wexists(path) ? L"still there" : L"removed");
        }
        free(buf);
    }
    if (as_svc)
        return;
    wipe(CAR_ROOT, NULL);
    wipe(SEP_ROOT, NULL);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"init", 0, 0, &k) == ERROR_SUCCESS) {
        n = sizeof(v) - 2;
        memset(v, 0, sizeof(v));
        if (RegQueryValueExW(k, L"Launch98", NULL, &type, (BYTE *)v, &n) == ERROR_SUCCESS &&
            !_wcsicmp(v, SVC_EXE_CAR)) {
            RegDeleteValueW(k, L"Launch98");
            RegDeleteValueW(k, L"Depend98");
        }
        RegFlushKey(k);
        RegCloseKey(k);
    }
    sc_logw(L"uninstall finish: %s", wexists(CAR_ROOT) || wexists(SEP_ROOT) ? L"something is still there" : L"done");
    if (g_log != INVALID_HANDLE_VALUE)
        CloseHandle(g_log);
    g_log = INVALID_HANDLE_VALUE;
}
