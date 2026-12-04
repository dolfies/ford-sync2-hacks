#include "shim_int.h"

#define ORIG_DLL L"Sync2HacksOrigDll"
#define SERVICES_LOG L"services.log"

/* Service redirect events */
static void svc_note(const WCHAR *fmt, ...)
{
    WCHAR w[512], path[MAX_PATH];
    char a[768];
    SYSTEMTIME st;
    va_list ap;
    int n;
    GetLocalTime(&st);
    n = _snwprintf(w, 512, L"%04u-%02u-%02u %02u:%02u:%02u ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                   st.wSecond);
    va_start(ap, fmt);
    _vsnwprintf(w + n, 511 - n, fmt, ap);
    va_end(ap);
    w[511] = 0;
    sc_logw(L"%s", w + n);
    if (!(n = WideCharToMultiByte(CP_UTF8, 0, w, -1, a, sizeof(a) - 2, NULL, NULL)))
        return;
    a[n - 1] = '\r';
    a[n] = '\n';
    append_file(CAR_ROOT L"\\" SERVICES_LOG, a, n + 1);
    if (g_stick[0] || shim_find_stick(NULL)) {
        _snwprintf(path, MAX_PATH, L"%s\\%s", g_stick, SERVICES_LOG);
        append_file(path, a, n + 1);
    }
}

static DWORD rd32(const BYTE *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
}

static DWORD pe_code_crc(const WCHAR *path)
{
    BYTE hdr[1024];
    DWORD got = 0, lfa, ns, opt, i, crc = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    if (ReadFile(h, hdr, sizeof(hdr), &got, NULL) && got >= 0x40 &&
        (lfa = rd32(hdr + 0x3c)) + 24 <= got && !memcmp(hdr + lfa, "PE\0\0", 4)) {
        ns = hdr[lfa + 6] | hdr[lfa + 7] << 8;
        opt = hdr[lfa + 20] | hdr[lfa + 21] << 8;
        for (i = 0; i < ns && lfa + 24 + opt + 40 * (i + 1) <= got; i++) {
            const BYTE *s = hdr + lfa + 24 + opt + 40 * i;
            DWORD vs = rd32(s + 8), raw = rd32(s + 16);
            if (!(rd32(s + 36) & 0x20)) /* IMAGE_SCN_CNT_CODE */
                continue;
            if (SetFilePointer(h, rd32(s + 20), NULL, FILE_BEGIN) != 0xFFFFFFFF)
                crc = crc32_read(h, vs < raw ? vs : raw);
            break;
        }
    }
    CloseHandle(h);
    return crc;
}

static BOOL reg_sz(HKEY k, const WCHAR *name, WCHAR *out, DWORD cap)
{
    DWORD n = (cap - 1) * sizeof(WCHAR), type = 0;
    memset(out, 0, cap * sizeof(WCHAR));
    return RegQueryValueExW(k, name, NULL, &type, (BYTE *)out, &n) == ERROR_SUCCESS && type == REG_SZ;
}

BOOL do_svc_dll(const char *spec)
{
    char f[6][260];
    WCHAR svc[64], src[MAX_PATH], dst[MAX_PATH], rom[MAX_PATH], build[32], cur[MAX_PATH], key[96];
    WCHAR pat[MAX_PATH], old[MAX_PATH], *stem;
    WIN32_FIND_DATAW fd;
    HANDLE fh;
    DWORD want, crc;
    HKEY k;
    int i, j = 0;
    const char *p = spec;

    for (i = 0; i < 6; i++) {
        for (j = 0; *p && *p != '|' && j < 259; p++)
            f[i][j++] = *p;
        f[i][j] = 0;
        if (*p == '|')
            p++;
    }
    a2w(f[0], svc, 64);
    path_a2w(f[1], src, MAX_PATH);
    path_a2w(f[2], dst, MAX_PATH);
    a2w(f[4], build, 32);
    want = strtoul(f[5], NULL, 0);
    _snwprintf(rom, MAX_PATH, L"\\windows\\%hs", f[3]);

    cur[0] = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Software\\Ford\\BuildVersion", 0, 0, &k) == ERROR_SUCCESS) {
        reg_sz(k, L"EB_BuildNumber", cur, 32);
        RegCloseKey(k);
    }
    if (wcscmp(cur, build)) {
        sc_logw(L"  svc_dll: firmware build '%s', the copy is for %s; %s left alone", cur, build, svc);
        return TRUE;
    }
    crc = pe_code_crc(rom);
    if (crc && crc != want) {
        sc_logw(L"  svc_dll: %s code crc %08lx, the copy is for %08lx; %s left alone", rom, crc, want, svc);
        return TRUE;
    }
    if (!crc)
        sc_logw(L"  svc_dll: %s not readable as a PE; going by the build number", rom);

    crc = file_crc32(src);
    if (!crc || (file_crc32(dst) != crc && (!copy_file(src, dst) || file_crc32(dst) != crc))) {
        sc_logw(L"  svc_dll: could not install %s; %s left alone", dst, svc);
        return FALSE;
    }
    _snwprintf(key, 96, L"Services\\%s", svc);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, 0, &k) != ERROR_SUCCESS) {
        sc_logw(L"  svc_dll: no HKLM\\%s", key);
        return FALSE;
    }
    if (!reg_sz(k, ORIG_DLL, old, MAX_PATH) && reg_sz(k, L"Dll", old, MAX_PATH) &&
        _wcsnicmp(old, CAR_ROOT L"\\", wcslen(CAR_ROOT) + 1))
        RegSetValueExW(k, ORIG_DLL, 0, REG_SZ, (const BYTE *)old, (DWORD)(wcslen(old) + 1) * 2);
    RegSetValueExW(k, L"Dll", 0, REG_SZ, (const BYTE *)dst, (DWORD)(wcslen(dst) + 1) * 2);
    RegFlushKey(k);
    RegCloseKey(k);
    sc_logw(L"  svc_dll: HKLM\\%s Dll = %s (takes effect after the reboot)", key, dst);

    wcsncpy(pat, dst, MAX_PATH - 1);
    pat[MAX_PATH - 1] = 0;
    stem = wcsrchr(pat, L'_');
    if (stem && stem > wcsrchr(pat, L'\\')) {
        wcscpy(stem + 1, L"*.dll");
        if ((fh = FindFirstFileW(pat, &fd)) != INVALID_HANDLE_VALUE) {
            *(wcsrchr(pat, L'\\') + 1) = 0;
            do {
                _snwprintf(old, MAX_PATH, L"%s%s", pat, fd.cFileName);
                if (_wcsicmp(old, dst) && DeleteFileW(old))
                    sc_logw(L"  svc_dll: removed old %s", old);
            } while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
    }
    return TRUE;
}

int restore_services(const WCHAR *only, const WCHAR *why)
{
    WCHAR name[64], key[96], orig[MAX_PATH], cur[MAX_PATH];
    DWORD nl, i = 0;
    HKEY s, k;
    int n = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Services", 0, 0, &s) != ERROR_SUCCESS)
        return 0;
    for (;; i++) {
        nl = 64;
        if (RegEnumKeyExW(s, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        if (only && _wcsicmp(name, only))
            continue;
        _snwprintf(key, 96, L"Services\\%s", name);
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, 0, &k) != ERROR_SUCCESS)
            continue;
        if (!reg_sz(k, L"Dll", cur, MAX_PATH))
            cur[0] = 0;
        if (reg_sz(k, ORIG_DLL, orig, MAX_PATH) &&
            RegSetValueExW(k, L"Dll", 0, REG_SZ, (const BYTE *)orig, (DWORD)(wcslen(orig) + 1) * 2) == ERROR_SUCCESS) {
            RegDeleteValueW(k, ORIG_DLL);
            svc_note(L"%s: HKLM\\%s Dll %s -> %s (from the next boot)", why, key, cur, orig);
            n++;
        }
        RegFlushKey(k);
        RegCloseKey(k);
    }
    RegCloseKey(s);
    return n;
}

int shim_restore_services(const WCHAR *why)
{
    return restore_services(NULL, why);
}

/* Recovers when a patched DLL is crashing */
int shim_dead_services(void)
{
    WCHAR name[64], key[96], orig[MAX_PATH], pfx[8], dev[16];
    DWORD nl, i = 0, idx, n2, t;
    HKEY s, k;
    HANDLE h;
    int n = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"Services", 0, 0, &s) != ERROR_SUCCESS)
        return 0;
    for (;; i++) {
        nl = 64;
        if (RegEnumKeyExW(s, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        _snwprintf(key, 96, L"Services\\%s", name);
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, 0, &k) != ERROR_SUCCESS)
            continue;
        idx = 0;
        n2 = sizeof(idx);
        if (reg_sz(k, ORIG_DLL, orig, MAX_PATH) && reg_sz(k, L"Prefix", pfx, 8)) {
            if (RegQueryValueExW(k, L"Index", NULL, &t, (BYTE *)&idx, &n2) != ERROR_SUCCESS || t != REG_DWORD)
                idx = 0;
            _snwprintf(dev, 16, L"%s%lu:", pfx, idx);
            h = CreateFileW(dev, 0, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            if (h == INVALID_HANDLE_VALUE) {
                svc_note(L"service %s not running on its patched DLL (%s: error %lu)", name, dev, GetLastError());
                n++;
            } else {
                CloseHandle(h);
            }
        }
        RegCloseKey(k);
    }
    RegCloseKey(s);
    return n;
}
