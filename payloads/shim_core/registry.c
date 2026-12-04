#include "shim_int.h"

#define ATTR_INROM 0x40

static HKEY reg_root(const WCHAR *key, const WCHAR **sub)
{
    if (!_wcsnicmp(key, L"HKCU\\", 5)) {
        *sub = key + 5;
        return HKEY_CURRENT_USER;
    }
    *sub = key;
    return HKEY_LOCAL_MACHINE;
}

BOOL do_reg(const char *key_a, const char *name_a,
            const char *type_a, const char *val_a)
{
    WCHAR key[MAX_PATH], name[128];
    const WCHAR *sub;
    HKEY k, root; DWORD disp; LONG r;
    DWORD type;
    BYTE buf[1024];
    DWORD size = 0;

    a2w(key_a, key, MAX_PATH); a2w(name_a, name, 128);

    if (!strcmp(type_a, "dword")) {
        DWORD v = (DWORD)strtoul(val_a, NULL, 0);
        type = REG_DWORD;
        memcpy(buf, &v, 4); size = 4;
    } else if (!strcmp(type_a, "sz")) {
        WCHAR w[MAX_PATH];
        a2w(val_a, w, MAX_PATH);
        size = (DWORD)(wcslen(w) + 1) * 2;
        if (size > sizeof(buf)) size = sizeof(buf);
        memcpy(buf, w, size);
        type = REG_SZ;
    } else if (!strcmp(type_a, "multi_sz_bytes") || !strcmp(type_a, "binary")) {
        size_t vl = strlen(val_a), i;
        if (vl % 2) {
            sc_logw(L"reg: odd-length hex for %hs!%hs", key_a, name_a);
            return FALSE;
        }
        if (vl / 2 > sizeof(buf)) vl = sizeof(buf) * 2;
        for (i = 0; i < vl / 2; i++) {
            char hi = val_a[2*i], lo = val_a[2*i+1];
            unsigned h = hi >= '0' && hi <= '9' ? hi - '0'
                       : hi >= 'a' && hi <= 'f' ? hi - 'a' + 10
                       : hi >= 'A' && hi <= 'F' ? hi - 'A' + 10 : 0;
            unsigned l = lo >= '0' && lo <= '9' ? lo - '0'
                       : lo >= 'a' && lo <= 'f' ? lo - 'a' + 10
                       : lo >= 'A' && lo <= 'F' ? lo - 'A' + 10 : 0;
            buf[i] = (BYTE)((h << 4) | l);
        }
        size = (DWORD)(vl / 2);
        type = !strcmp(type_a, "binary") ? REG_BINARY : REG_MULTI_SZ;
    } else {
        sc_logw(L"reg: unknown type %hs", type_a);
        return FALSE;
    }

    root = reg_root(key, &sub);
    r = RegCreateKeyExW(root, sub, 0, NULL, 0, 0, NULL, &k, &disp);
    if (r != ERROR_SUCCESS) {
        sc_logw(L"reg: RegCreateKeyEx %s failed (%ld)", key, r);
        return FALSE;
    }
    r = RegSetValueExW(k, name, 0, type, buf, size);
    RegFlushKey(k); RegCloseKey(k);
    if (r != ERROR_SUCCESS) {
        sc_logw(L"reg: RegSetValueEx %s!%s (type %lu, %lu bytes) failed (%ld)",
                key, name, type, size, r);
        return FALSE;
    }
    sc_logw(L"reg: %s!%s (type %lu, %lu bytes) set", key, name, type, size);
    return TRUE;
}

static LONG reg_delete_tree(HKEY root, const WCHAR *path)
{
    WCHAR sub[MAX_PATH], name[128];
    DWORD nl;
    HKEY k;
    if (RegOpenKeyExW(root, path, 0, 0, &k) != ERROR_SUCCESS)
        return ERROR_FILE_NOT_FOUND;
    for (;;) {
        nl = 128;
        if (RegEnumKeyExW(k, 0, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        _snwprintf(sub, MAX_PATH, L"%s\\%s", path, name);
        if (reg_delete_tree(root, sub) != ERROR_SUCCESS)
            break;
    }
    RegCloseKey(k);
    return RegDeleteKeyW(root, path);
}

/* reg_del=key|name: that value, or the key with its subkeys if name is empty */
void do_reg_del(const char *spec)
{
    WCHAR w[MAX_PATH], *name;
    const WCHAR *sub;
    HKEY root, k;
    a2w(spec, w, MAX_PATH);
    if ((name = wcschr(w, L'|')) == NULL)
        return;
    *name++ = 0;
    root = reg_root(w, &sub);
    if (!*name) {
        if (reg_delete_tree(root, sub) == ERROR_SUCCESS)
            sc_logw(L"reg: deleted %s", w);
    } else if (RegOpenKeyExW(root, sub, 0, 0, &k) == ERROR_SUCCESS) {
        WCHAR v[8];
        DWORD vn = 8;
        BOOL deleted = RegDeleteValueW(k, name) == ERROR_SUCCESS, empty;
        if (deleted)
            sc_logw(L"reg: deleted %s!%s", w, name);
        empty = RegEnumValueW(k, 0, v, &vn, NULL, NULL, NULL, NULL) == ERROR_NO_MORE_ITEMS &&
                (vn = 8, RegEnumKeyExW(k, 0, v, &vn, NULL, NULL, NULL, NULL) == ERROR_NO_MORE_ITEMS);
        RegFlushKey(k);
        RegCloseKey(k);
        if (g_reverting && deleted && empty && RegDeleteKeyW(root, sub) == ERROR_SUCCESS)
            sc_logw(L"reg: deleted empty %s", w);
    }
    RegFlushKey(root);
}

/* reg_repl=key|name|old|new on a REG_SZ */
void do_reg_repl(const char *spec)
{
    WCHAR w[MAX_PATH * 2], *f[4], cur[MAX_PATH];
    const WCHAR *sub;
    DWORD n = sizeof(cur) - 2, type = 0;
    HKEY root, k;
    int i;
    a2w(spec, w, MAX_PATH * 2);
    f[0] = w;
    for (i = 1; i < 4; i++)
        if ((f[i] = wcschr(f[i - 1], L'|')) == NULL)
            return;
        else
            *f[i]++ = 0;
    root = reg_root(f[0], &sub);
    if (RegOpenKeyExW(root, sub, 0, 0, &k) != ERROR_SUCCESS)
        return;
    memset(cur, 0, sizeof(cur));
    if (RegQueryValueExW(k, f[1], NULL, &type, (BYTE *)cur, &n) == ERROR_SUCCESS && type == REG_SZ &&
        !_wcsicmp(cur, f[2]) &&
        RegSetValueExW(k, f[1], 0, REG_SZ, (const BYTE *)f[3], (DWORD)(wcslen(f[3]) + 1) * 2) == ERROR_SUCCESS)
        sc_logw(L"reg: %s!%s %s -> %s", f[0], f[1], f[2], f[3]);
    RegFlushKey(k);
    RegCloseKey(k);
}

typedef BOOL (*t_dpget_dword)(LPCWSTR, DWORD *);

/* Returns the vehicle brand (0=Ford, 2=Lincoln, -1=unknown) */
static int vehicle_brand(void)
{
    static int brand = -2;
    HMODULE dm;
    t_dpget_dword get;
    DWORD v = 0;
    if (brand != -2)
        return brand;
    brand = -1;
    if ((dm = LoadLibraryW(L"DataManager.dll")) != NULL &&
        (get = (t_dpget_dword)(void *)GetProcAddressW(dm, L"DPGetValueDWORD")) != NULL &&
        get(L"InboundDiag.VehicleBrand", &v) == TRUE)
        brand = (int)v;
    sc_logw(L"vehicle brand: %d", brand);
    return brand;
}

BOOL do_reg_brand(const char *spec)
{
    char key[260], name[64], val[260];
    const char *a = strchr(spec, '|'), *b = a ? strchr(a + 1, '|') : NULL, *c = b ? strchr(b + 1, '|') : NULL;
    int want;
    if (!c || a - spec >= 260 || b - a - 1 >= 64)
        return FALSE;
    memcpy(key, spec, a - spec); key[a - spec] = 0;
    memcpy(name, a + 1, b - a - 1); name[b - a - 1] = 0;
    want = atoi(b + 1);
    strncpy(val, c + 1, 259); val[259] = 0;
    if (vehicle_brand() == want) {
        _snprintf(key + strlen(key), 260 - strlen(key) - 1, "|%s", name);
        do_reg_del(key);
        sc_logw(L"  %hs: this car's own default; left stock", name);
        return TRUE;
    }
    return do_reg(key, name, "sz", val);
}

static BOOL launch_in_rom(const WCHAR *v)
{
    WCHAR p[MAX_PATH];
    DWORD a;
    if (wcsistr(v, SEP_ROOT L"\\") || wcsistr(v, CAR_ROOT L"\\"))
        return FALSE;
    if (v[0] == L'\\')
        wcsncpy(p, v, MAX_PATH - 1), p[MAX_PATH - 1] = 0;
    else
        _snwprintf(p, MAX_PATH, L"\\windows\\%s", v);
    a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & ATTR_INROM);
}

/* Drop every other LaunchNN (+ DependNN) that isn't a ROM program, and DependNN left without its LaunchNN */
void do_init_sweep(const char *keep_a)
{
    DWORD keep[32], num[64], vn, blen, type, idx;
    WCHAR names[64][32], buf[MAX_PATH];
    BOOL launch[64], drop[64];
    int nkeep = 0, n = 0, i, j;
    const char *p = keep_a;
    HKEY k;
    while (*p && nkeep < 32) {
        keep[nkeep++] = strtoul(p, (char **)&p, 10);
        while (*p == ',' || *p == ' ')
            p++;
    }
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"init", 0, 0, &k) != ERROR_SUCCESS)
        return;
    for (idx = 0; n < 64; idx++) {
        vn = 32;
        blen = sizeof(buf) - 2;
        memset(buf, 0, sizeof(buf));
        if (RegEnumValueW(k, idx, names[n], &vn, NULL, &type, (BYTE *)buf, &blen) != ERROR_SUCCESS)
            break;
        if (_wcsnicmp(names[n], L"Launch", 6) && _wcsnicmp(names[n], L"Depend", 6))
            continue;
        launch[n] = !_wcsnicmp(names[n], L"Launch", 6);
        num[n] = wcstoul(names[n] + 6, NULL, 10);
        for (j = 0; j < nkeep && keep[j] != num[n]; j++)
            ;
        drop[n] = j == nkeep && !(launch[n] && type == REG_SZ && launch_in_rom(buf));
        n++;
    }

    for (i = 0; i < n; i++)
        if (!launch[i] && drop[i])
            for (j = 0; j < n; j++)
                if (launch[j] && num[j] == num[i] && !drop[j])
                    drop[i] = FALSE;
    for (i = 0; i < n; i++)
        if (drop[i] && RegDeleteValueW(k, names[i]) == ERROR_SUCCESS)
            sc_logw(L"reg: deleted HKLM\\init!%s", names[i]);
    RegFlushKey(k);
    RegCloseKey(k);
}
