/*
 * Shim core.
 *
 * Reads a manifest produced by `sync2hacks build` from the stick, lets the
 * user tick things with the on-screen chooser, and applies the ticked
 * actions. Stock Ford SWFs that the HMI-patch units replace are backed up
 * to \SyncExtendedPack\sync2hacks\backup\ before being overwritten so the
 * `revert` unit can put them back.
 */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "shim_core.h"

#define STICK_ROOT     L"\\USB Disk\\sync2hacks"
#define CHOOSER_STICK  STICK_ROOT L"\\chooser.exe"
#define MANIFEST_TXT   STICK_ROOT L"\\manifest.txt"
#define CHOICES_TXT    STICK_ROOT L"\\choices.txt"
#define INSTALL_LOG    STICK_ROOT L"\\install.log"

#define CAR_ROOT       L"\\SyncExtendedPack\\sync2hacks"
#define BACKUP_ROOT    CAR_ROOT L"\\backup"
#define CHOOSER_CAR    CAR_ROOT L"\\chooser.exe"
#define SVC_EXE_CAR    CAR_ROOT L"\\sync2hacks_svc.exe"
#define SHIM_DLL_CAR   CAR_ROOT L"\\boot_shim.dll"
#define SENTINEL       CAR_ROOT L"\\.installed"
#define APPS_XML_FORD  L"\\8inchSkins\\Ford\\Sync\\Apps\\Info\\SyncApps\\SyncApps.xml"
#define APPS_XML_LN    L"\\8inchSkins\\Lincoln\\Sync\\Apps\\Info\\SyncApps\\SyncApps.xml"

#define MAX_ENABLED    32
#define MAX_APP_TILES  16

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void sc_logw(const WCHAR *fmt, ...)
{
    WCHAR w[1024];
    char a[1536];
    va_list ap;
    DWORD n, got;
    va_start(ap, fmt);
    _vsnwprintf(w, 1023, fmt, ap);
    va_end(ap);
    w[1023] = 0;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, a, sizeof(a) - 2, NULL, NULL);
    if (!n) return;
    a[n - 1] = '\r';
    a[n] = '\n';
    if (g_log != INVALID_HANDLE_VALUE)
        WriteFile(g_log, a, n + 1, &got, NULL);
    OutputDebugStringW(w);
}

static void sc_open_log(void)
{
    g_log = CreateFileW(INSTALL_LOG, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
}

static void a2w(const char *a, WCHAR *w, int cap)
{
    MultiByteToWideChar(CP_UTF8, 0, a, -1, w, cap);
}

static int starts_with(const char *s, const char *pfx)
{
    return !strncmp(s, pfx, strlen(pfx));
}

static void trim(char *s)
{
    char *end = s + strlen(s);
    while (end > s && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ' || end[-1] == '\t'))
        *--end = 0;
    while (*s == ' ' || *s == '\t') memmove(s, s + 1, strlen(s));
}

static BOOL read_file_text(const WCHAR *path, char **out, DWORD *out_size)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    DWORD size, got;
    char *buf;
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    size = GetFileSize(f, NULL);
    buf = malloc(size + 1);
    if (!buf || !ReadFile(f, buf, size, &got, NULL)) {
        CloseHandle(f); free(buf); return FALSE;
    }
    buf[size] = 0;
    CloseHandle(f);
    *out = buf; *out_size = size;
    return TRUE;
}

static void path_a2w(const char *s, WCHAR *out, int cap)
{
    char tmp[260];
    int i;
    if (s[0] == '/' || s[0] == '\\') {
        strncpy(tmp, s, 259); tmp[259] = 0;
    } else {
        _snprintf(tmp, 259, "\\USB Disk\\sync2hacks\\payload\\%s", s);
        tmp[259] = 0;
    }
    for (i = 0; tmp[i]; i++)
        if (tmp[i] == '/') tmp[i] = '\\';
    a2w(tmp, out, cap);
}

static void ensure_dir(const WCHAR *path)
{
    WCHAR p[MAX_PATH], *s;
    wcsncpy(p, path, MAX_PATH - 1);
    p[MAX_PATH - 1] = 0;
    for (s = p + 1; *s; s++) {
        if (*s == L'\\') { *s = 0; CreateDirectoryW(p, NULL); *s = L'\\'; }
    }
    CreateDirectoryW(p, NULL);
}

static BOOL copy_file(const WCHAR *src, const WCHAR *dst)
{
    WCHAR tmp[MAX_PATH], *last;
    wcsncpy(tmp, dst, MAX_PATH - 1); tmp[MAX_PATH - 1] = 0;
    last = wcsrchr(tmp, L'\\');
    if (last) { *last = 0; ensure_dir(tmp); }
    if (!CopyFileW(src, dst, FALSE)) {
        sc_logw(L"copy: %s -> %s failed (%lu)", src, dst, GetLastError());
        return FALSE;
    }
    return TRUE;
}

static BOOL copy_tree(const WCHAR *src_dir, const WCHAR *dst_dir)
{
    WCHAR pat[MAX_PATH], src[MAX_PATH], dst[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    BOOL ok = TRUE;
    ensure_dir(dst_dir);
    _snwprintf(pat, MAX_PATH, L"%s\\*", src_dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        sc_logw(L"copy_tree: cannot open %s", src_dir);
        return FALSE;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        _snwprintf(src, MAX_PATH, L"%s\\%s", src_dir, fd.cFileName);
        _snwprintf(dst, MAX_PATH, L"%s\\%s", dst_dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copy_tree(src, dst)) ok = FALSE;
        } else {
            if (!copy_file(src, dst)) ok = FALSE;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

static DWORD file_crc32(const WCHAR *path)
{
    static DWORD table[256];
    BYTE buf[4096];
    DWORD crc = 0xFFFFFFFFu, got, i;
    HANDLE h;
    if (!table[1]) {
        for (i = 0; i < 256; i++) {
            DWORD c = i; int j;
            for (j = 0; j < 8; j++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
            table[i] = c;
        }
    }
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    while (ReadFile(h, buf, sizeof(buf), &got, NULL) && got) {
        for (i = 0; i < got; i++)
            crc = (crc >> 8) ^ table[(crc ^ buf[i]) & 0xFF];
    }
    CloseHandle(h);
    return ~crc;
}

static BOOL run_chooser(DWORD *exit_code)
{
    const WCHAR *path = CHOOSER_STICK;
    PROCESS_INFORMATION pi;
    DWORD r;
    *exit_code = 1;
    /* Prefer stick-side chooser. Fall back to the persistent one at CHOOSER_CAR if the stick does not have one. */
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        path = CHOOSER_CAR;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(path, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        sc_logw(L"chooser: CreateProcess %s failed (%lu)", path, GetLastError());
        return FALSE;
    }
    sc_logw(L"chooser: %s pid %lu", path, pi.dwProcessId);
    r = WaitForSingleObject(pi.hProcess, 10 * 60 * 1000);
    if (r != WAIT_OBJECT_0) {
        sc_logw(L"chooser: wait %lu; killing", r);
        TerminateProcess(pi.hProcess, 2);
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        return FALSE;
    }
    GetExitCodeProcess(pi.hProcess, exit_code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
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

static BOOL is_enabled(const char *name)
{
    int i;
    for (i = 0; i < g_nenabled; i++)
        if (!strcmp(g_enabled[i], name)) return TRUE;
    return FALSE;
}

typedef struct {
    char name[64]; char plugin[48]; char icon[48]; int index;
} AppTile;
static AppTile g_tiles[MAX_APP_TILES];
static int g_ntiles;

static void app_add(const char *name, const char *plugin, const char *icon, int idx)
{
    int i;
    if (g_ntiles >= MAX_APP_TILES) return;
    for (i = 0; i < g_ntiles; i++)
        if (!strcmp(g_tiles[i].name, name) && !strcmp(g_tiles[i].plugin, plugin)) return;
    strncpy(g_tiles[g_ntiles].name,   name,   63); g_tiles[g_ntiles].name[63] = 0;
    strncpy(g_tiles[g_ntiles].plugin, plugin, 47); g_tiles[g_ntiles].plugin[47] = 0;
    strncpy(g_tiles[g_ntiles].icon,   icon,   47); g_tiles[g_ntiles].icon[47] = 0;
    g_tiles[g_ntiles].index = idx;
    g_ntiles++;
}

static int tile_cmp(const void *a, const void *b)
{
    int ai = ((const AppTile *)a)->index, bi = ((const AppTile *)b)->index;
    if (ai == -1 && bi == -1) return 0;
    if (ai == -1) return 1;
    if (bi == -1) return -1;
    return ai - bi;
}

static BOOL write_syncapps_xml(const WCHAR *path)
{
    HANDLE f;
    char buf[2048];
    DWORD got; int n = 0, i;
    WCHAR dir[MAX_PATH], *last;
    wcsncpy(dir, path, MAX_PATH - 1); dir[MAX_PATH - 1] = 0;
    last = wcsrchr(dir, L'\\');
    if (last) { *last = 0; ensure_dir(dir); }
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        sc_logw(L"write_syncapps_xml: %s (%lu)", path, GetLastError());
        return FALSE;
    }
    qsort(g_tiles, g_ntiles, sizeof(AppTile), tile_cmp);
    n += _snprintf(buf + n, sizeof(buf) - n,
                   "<?xml version=\"1.0\" ?>\r\n<root>\r\n  <apps>\r\n");
    for (i = 0; i < g_ntiles && n < (int)sizeof(buf) - 160; i++) {
        n += _snprintf(buf + n, sizeof(buf) - n,
            "    <app name=\"%s\">\r\n"
            "      <native>%s</native>\r\n"
            "      <iconPath>Apps/Info/SyncApps/Icons/%s</iconPath>\r\n"
            "    </app>\r\n",
            g_tiles[i].name, g_tiles[i].plugin, g_tiles[i].icon);
    }
    n += _snprintf(buf + n, sizeof(buf) - n, "  </apps>\r\n</root>\r\n");
    WriteFile(f, buf, n, &got, NULL);
    CloseHandle(f);
    return TRUE;
}

static BOOL do_copy(const char *src_rel, const char *dst_abs)
{
    WCHAR src[MAX_PATH], dst[MAX_PATH];
    size_t slen = strlen(src_rel);
    path_a2w(src_rel, src, MAX_PATH);
    path_a2w(dst_abs, dst, MAX_PATH);
    if (slen && src_rel[slen - 1] == '/') {
        int n = (int)wcslen(dst);
        if (n && dst[n - 1] == L'\\') dst[n - 1] = 0;
        n = (int)wcslen(src);
        if (n && src[n - 1] == L'\\') src[n - 1] = 0;
        return copy_tree(src, dst);
    }
    return copy_file(src, dst);
}

/* Build a backup path from an on-car absolute path */
static void backup_path_for(const WCHAR *file, WCHAR *out, int cap)
{
    /* file always starts with '\'. */
    _snwprintf(out, cap, L"%s%s", BACKUP_ROOT, file);
}

/* PatchSwf: CRC-checked whole-file replace, with backup */
static BOOL do_patch(const char *file_abs, const char *src_rel,
                     DWORD pre_crc, DWORD alt_crc)
{
    WCHAR file[MAX_PATH], src[MAX_PATH], backup[MAX_PATH];
    DWORD actual, src_crc;
    path_a2w(file_abs, file, MAX_PATH);
    path_a2w(src_rel, src, MAX_PATH);
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"patch: source missing: %s", src);
        return FALSE;
    }
    if (GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"patch: target missing: %s (skipped)", file);
        return FALSE;
    }
    actual = file_crc32(file);
    src_crc = file_crc32(src);
    if (actual == src_crc) {
        sc_logw(L"patch: %s already matches payload CRC %08lx; skipped", file, actual);
        return TRUE;
    }
    if (actual != pre_crc && (!alt_crc || actual != alt_crc)) {
        sc_logw(L"patch: %s CRC %08lx != expected %08lx (alt %08lx); skipped",
                file, actual, pre_crc, alt_crc);
        return FALSE;
    }
    if (actual == pre_crc) {
        backup_path_for(file, backup, MAX_PATH);
        if (GetFileAttributesW(backup) == INVALID_FILE_ATTRIBUTES) {
            if (copy_file(file, backup))
                sc_logw(L"backup: %s -> %s", file, backup);
            else
                sc_logw(L"backup: FAILED %s (%lu); installing anyway",
                        file, GetLastError());
        } else {
            sc_logw(L"backup: %s already present; keeping it", backup);
        }
    }
    sc_logw(L"patch: %s CRC %08lx -> replacing", file, actual);
    return copy_file(src, file);
}

static DWORD run_exe(const char *path_a, const char *args_a, BOOL wait)
{
    WCHAR path[MAX_PATH], cmd[MAX_PATH + 300];
    PROCESS_INFORMATION pi;
    DWORD rc = 0, r;
    path_a2w(path_a, path, MAX_PATH);
    if (args_a && *args_a) {
        WCHAR args[260]; a2w(args_a, args, 260);
        _snwprintf(cmd, MAX_PATH + 299, L"\"%s\" %s", path, args);
    } else {
        _snwprintf(cmd, MAX_PATH + 299, L"\"%s\"", path);
    }
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(path, cmd, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
        sc_logw(L"run: CreateProcess %s failed (%lu)", path, GetLastError());
        return ~0u;
    }
    sc_logw(L"run: %s %hs (pid %lu)", path, args_a ? args_a : "", pi.dwProcessId);
    if (wait) {
        r = WaitForSingleObject(pi.hProcess, 10 * 60 * 1000);
        if (r != WAIT_OBJECT_0) {
            sc_logw(L"run: wait %lu; killing", r);
            TerminateProcess(pi.hProcess, 2); rc = ~0u;
        } else {
            GetExitCodeProcess(pi.hProcess, &rc);
            sc_logw(L"run: exit %lu", rc);
        }
    }
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return rc;
}

static BOOL do_reg(const char *key_a, const char *name_a,
                   const char *type_a, const char *val_a)
{
    WCHAR key[MAX_PATH], name[128];
    HKEY k; DWORD disp; LONG r;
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

    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, key, 0, NULL, 0, 0, NULL, &k, &disp);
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

/* file -> other-file. If skip_if_dst_exists and dst already exists, no-op */
static BOOL do_rename(const char *src_abs, const char *dst_abs, BOOL skip_if_dst)
{
    WCHAR src[MAX_PATH], dst[MAX_PATH];
    path_a2w(src_abs, src, MAX_PATH);
    path_a2w(dst_abs, dst, MAX_PATH);
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"rename: source missing: %s (skipped)", src);
        return TRUE;
    }
    if (skip_if_dst && GetFileAttributesW(dst) != INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"rename: dst exists: %s (skipped)", dst);
        return TRUE;
    }
    if (!MoveFileW(src, dst)) {
        sc_logw(L"rename: %s -> %s failed (%lu)", src, dst, GetLastError());
        return FALSE;
    }
    sc_logw(L"rename: %s -> %s", src, dst);
    return TRUE;
}

/* rm -rf <dir> */
static int remove_tree(const WCHAR *dir)
{
    WCHAR pat[MAX_PATH], sub[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int n = 0;
    _snwprintf(pat, MAX_PATH, L"%s\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L".."))
            continue;
        _snwprintf(sub, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            n += remove_tree(sub);
        } else {
            SetFileAttributesW(sub, FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(sub)) n++;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(dir);
    return n;
}

/* Remove path, directory (ends with /), glob (contains *), or dir+contents
   (recursive=1). Missing files are a no-op */
static int do_remove(const char *path_abs, BOOL recursive)
{
    WCHAR path[MAX_PATH];
    size_t pl = strlen(path_abs);
    path_a2w(path_abs, path, MAX_PATH);
    if (recursive) {
        /* Strip trailing \ if any; remove_tree walks the dir */
        int n = (int)wcslen(path);
        if (n && path[n - 1] == L'\\') path[n - 1] = 0;
        int r = remove_tree(path);
        sc_logw(L"  rm -rf %s (%d deleted)", path, r);
        return r;
    }
    if (strchr(path_abs, '*')) {
        WCHAR dir[MAX_PATH], *last, full[MAX_PATH];
        WIN32_FIND_DATAW fd;
        HANDLE h;
        int n = 0;
        wcsncpy(dir, path, MAX_PATH - 1); dir[MAX_PATH - 1] = 0;
        last = wcsrchr(dir, L'\\');
        if (!last) return 0;
        *last = 0;
        h = FindFirstFileW(path, &fd);
        if (h == INVALID_HANDLE_VALUE) return 0;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            _snwprintf(full, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
            SetFileAttributesW(full, FILE_ATTRIBUTE_NORMAL);
            if (DeleteFileW(full)) { sc_logw(L"  remove ok: %s", full); n++; }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        return n;
    }
    if (pl && path_abs[pl - 1] == '/') {
        return RemoveDirectoryW(path) ? 1 : 0;
    }
    SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    if (DeleteFileW(path)) { sc_logw(L"  remove ok: %s", path); return 1; }
    return 0;
}

/* Walk the backup tree, copy each file back to its original path */
static int restore_dir(const WCHAR *backup_dir, const WCHAR *car_dir)
{
    WCHAR pat[MAX_PATH], src[MAX_PATH], dst[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    int n = 0;
    _snwprintf(pat, MAX_PATH, L"%s\\*", backup_dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        _snwprintf(src, MAX_PATH, L"%s\\%s", backup_dir, fd.cFileName);
        _snwprintf(dst, MAX_PATH, L"%s\\%s", car_dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            n += restore_dir(src, dst);
        } else if (copy_file(src, dst)) {
            sc_logw(L"revert: %s -> %s", src, dst);
            n++;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return n;
}

static int do_revert_all(void)
{
    if (GetFileAttributesW(BACKUP_ROOT) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"revert: nothing to revert (no backup dir)");
        return 0;
    }
    sc_logw(L"revert: restoring from %s", BACKUP_ROOT);
    return restore_dir(BACKUP_ROOT, L"");
}

static BOOL sc_apply(void)
{
    char *buf; DWORD size; char *line, *next;
    char cur_unit[32] = {0};
    BOOL cur_enabled = FALSE;
    int done = 0, failed = 0;

    char patch_file[260] = {0}, patch_src[260] = {0};
    DWORD patch_pre = 0, patch_alt = 0;
    char run_path[260] = {0}, run_args[260] = {0};
    BOOL run_wait = TRUE;
    char reg_key[260] = {0}, reg_name[64] = {0};
    char reg_type[16] = "dword";

    if (!read_file_text(MANIFEST_TXT, &buf, &size)) {
        sc_logw(L"sc_apply: cannot read manifest.txt");
        return FALSE;
    }
    g_ntiles = 0;

    line = buf;
    while (line < buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (!*line || line[0] == '#') { /* blank/comment */ }
        else if (starts_with(line, "unit=")) {
            strncpy(cur_unit, line + 5, 31); cur_unit[31] = 0;
            cur_enabled = is_enabled(cur_unit);
            if (cur_enabled) sc_logw(L"==== applying unit %hs ====", cur_unit);
        } else if (!cur_enabled) {
        } else if (starts_with(line, "copy=")) {
            const char *rest = line + 5;
            const char *sep = strstr(rest, " -> ");
            if (sep) {
                char src[260], dst[260]; int n = (int)(sep - rest);
                if (n >= 260) n = 259;
                memcpy(src, rest, n); src[n] = 0;
                strncpy(dst, sep + 4, 259); dst[259] = 0;
                if (do_copy(src, dst)) { sc_logw(L"  copy ok: %hs -> %hs", src, dst); done++; }
                else { sc_logw(L"  copy FAILED: %hs -> %hs", src, dst); failed++; }
            }
        } else if (starts_with(line, "patch=")) {
            strncpy(patch_file, line + 6, 259); patch_file[259] = 0;
            patch_src[0] = 0; patch_pre = patch_alt = 0;
        } else if (starts_with(line, "patch_src=")) {
            strncpy(patch_src, line + 10, 259); patch_src[259] = 0;
        } else if (starts_with(line, "patch_pre_crc=")) {
            patch_pre = (DWORD)strtoul(line + 14, NULL, 0);
        } else if (starts_with(line, "patch_pre_crc_alt=")) {
            patch_alt = (DWORD)strtoul(line + 18, NULL, 0);
            if (patch_file[0] && patch_src[0]) {
                if (do_patch(patch_file, patch_src, patch_pre, patch_alt)) done++;
                else failed++;
                patch_file[0] = patch_src[0] = 0; patch_pre = patch_alt = 0;
            }
        } else if (starts_with(line, "app_entry=")) {
            char parts[4][80] = {{0}}; int pi = 0, pj = 0; const char *p;
            for (p = line + 10; *p && pi < 4; p++) {
                if (*p == '|') { parts[pi++][pj] = 0; pj = 0; }
                else if (pj < 79) parts[pi][pj++] = *p;
            }
            if (pi < 4) parts[pi++][pj] = 0;
            app_add(parts[0], parts[1], parts[2], atoi(parts[3]));
            sc_logw(L"  app_entry: %hs (%hs, %hs)", parts[0], parts[1], parts[2]);
            done++;
        } else if (starts_with(line, "run=")) {
            strncpy(run_path, line + 4, 259); run_path[259] = 0;
            run_args[0] = 0; run_wait = TRUE;
        } else if (starts_with(line, "run_args=")) {
            strncpy(run_args, line + 9, 259); run_args[259] = 0;
        } else if (starts_with(line, "run_wait=")) {
            run_wait = line[9] == '1';
        } else if (starts_with(line, "run_phase=")) {
            if (run_path[0]) {
                DWORD rc = run_exe(run_path, run_args, run_wait);
                if (rc == 0) done++;
                else { sc_logw(L"  run FAILED (%lu)", rc); failed++; }
                run_path[0] = 0;
            }
        } else if (starts_with(line, "reg_key=")) {
            strncpy(reg_key, line + 8, 259); reg_key[259] = 0;
        } else if (starts_with(line, "reg_name=")) {
            strncpy(reg_name, line + 9, 63); reg_name[63] = 0;
        } else if (starts_with(line, "reg_type=")) {
            strncpy(reg_type, line + 9, 15); reg_type[15] = 0;
        } else if (starts_with(line, "reg_val=")) {
            if (reg_key[0] && reg_name[0]) {
                if (do_reg(reg_key, reg_name, reg_type, line + 8)) done++;
                else failed++;
            }
            reg_key[0] = reg_name[0] = 0;
            strcpy(reg_type, "dword");
        } else if (starts_with(line, "rename=")) {
            const char *rest = line + 7;
            const char *sep = strstr(rest, " -> ");
            if (sep) {
                char src[260], dst[260]; int n = (int)(sep - rest);
                if (n >= 260) n = 259;
                memcpy(src, rest, n); src[n] = 0;
                strncpy(dst, sep + 4, 259); dst[259] = 0;
                /* rename_skip_if_dst defaults to 1 unless the next manifest
                   line turns it off; apply now using the current flag */
                if (do_rename(src, dst, TRUE)) done++;
                else failed++;
            }
        } else if (starts_with(line, "rename_skip_if_dst=")) {
        } else if (starts_with(line, "revert=1")) {
            int n = do_revert_all();
            sc_logw(L"  revert: %d files restored", n);
            done++;
        } else if (starts_with(line, "remove=")) {
            int n = do_remove(line + 7, FALSE);
            if (n > 0) done += n;
        } else if (starts_with(line, "remove_tree=")) {
            int n = do_remove(line + 12, TRUE);
            if (n > 0) done += n;
        }
        line = next ? next + 1 : buf + size;
    }

    free(buf);

    if (g_ntiles) {
        sc_logw(L"writing SyncApps.xml with %d tiles", g_ntiles);
        write_syncapps_xml(APPS_XML_FORD);
        write_syncapps_xml(APPS_XML_LN);
    }

    sc_logw(L"sc_apply: %d ok, %d failed", done, failed);
    return failed == 0;
}

static const WCHAR *wcsistr(const WCHAR *h, const WCHAR *n)
{
    size_t nl = wcslen(n);
    for (; *h; h++)
        if (_wcsnicmp(h, n, nl) == 0)
            return h;
    return NULL;
}

/* Delete /windows/UpdateService.dll, every HKLM\Services\* subkey whose Dll
   names it, and every HKLM\init\LaunchNN (+ matching DependNN) that does. */
static void nuke_updateservice(void)
{
    HKEY k;
    int i;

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

static void install_persistence(void)
{
    HKEY k; DWORD disp;
    LONG r;
    WCHAR fromdir[MAX_PATH];
    int i;
    static const WCHAR *copy_names[] = {
        L"boot_shim.dll", L"chooser.exe", L"sync2hacks_svc.exe", L"manifest.txt",
    };

    ensure_dir(CAR_ROOT);
    /* STICK_ROOT ends without a trailing slash, so append one by index */
    for (i = 0; i < (int)(sizeof(copy_names) / sizeof(*copy_names)); i++) {
        WCHAR src[MAX_PATH], dst[MAX_PATH];
        _snwprintf(src, MAX_PATH, L"%s\\%s", STICK_ROOT, copy_names[i]);
        _snwprintf(dst, MAX_PATH, L"%s\\%s", CAR_ROOT, copy_names[i]);
        if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES) continue;
        copy_file(src, dst);
    }

    r = RegCreateKeyExW(HKEY_LOCAL_MACHINE, L"init", 0, NULL, 0, 0, NULL, &k, &disp);
    if (r == ERROR_SUCCESS) {
        const WORD depend[] = { 97 /* after akpre */ };
        WCHAR path[MAX_PATH];
        wcscpy(path, SVC_EXE_CAR);
        RegSetValueExW(k, L"Launch98", 0, REG_SZ, (const BYTE *)path,
                       (DWORD)(wcslen(path) + 1) * 2);
        RegSetValueExW(k, L"Depend98", 0, REG_MULTI_SZ, (const BYTE *)depend,
                       sizeof(depend));
        RegFlushKey(k); RegCloseKey(k);
        sc_logw(L"persistence: HKLM\\init\\Launch98 = %s", path);
    } else {
        sc_logw(L"persistence: HKLM\\init open failed (%ld)", r);
    }

    /* Our service replaces SyncExtPack's UpdateService.dll - wipe the DLL and
     * every registry entry that still references it so services.exe and init
     * don't try to load a missing module next boot. */
    nuke_updateservice();
    (void)fromdir;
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

void shim_run_once(void)
{
    DWORD rc;

    sc_open_log();
    sc_logw(L"ford-sync2-hacks shim: tick %lu", GetTickCount());

    if (GetFileAttributesW(MANIFEST_TXT) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"missing manifest.txt on stick; nothing to do");
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    if (!run_chooser(&rc) || rc != 0) {
        sc_logw(L"chooser rc=%lu; cancelled, no changes", rc);
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    if (GetFileAttributesW(CHOICES_TXT) == INVALID_FILE_ATTRIBUTES) {
        sc_logw(L"chooser exited OK but wrote no choices.txt");
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    if (!load_choices()) {
        if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
        return;
    }

    sc_apply();
    install_persistence();
    mark_installed();
    reboot_now();
}
