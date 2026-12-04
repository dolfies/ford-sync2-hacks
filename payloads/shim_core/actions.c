#include "shim_int.h"

#define MAX_APP_TILES  16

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
            "      <iconPath>Apps/Info/SyncApps/Sync2Hacks/%s</iconPath>\r\n"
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
    return install_file(src, dst);
}

static int b64v(char c)
{
    return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26
         : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
}

static BOOL do_write(const char *path_abs, const char *b64)
{
    WCHAR path[MAX_PATH], dir[MAX_PATH], *last;
    BYTE buf[1024];
    DWORD n = 0, acc = 0, got = 0;
    int bits = 0, v;
    HANDLE f;
    for (; *b64 && n < sizeof(buf); b64++) {
        if ((v = b64v(*b64)) < 0)
            continue; /* '=' padding */
        acc = acc << 6 | (DWORD)v;
        if ((bits += 6) >= 8) {
            bits -= 8;
            buf[n++] = (BYTE)(acc >> bits);
            acc &= (1u << bits) - 1;
        }
    }
    path_a2w(path_abs, path, MAX_PATH);
    wcscpy(dir, path);
    if ((last = wcsrchr(dir, L'\\')) != NULL) { *last = 0; ensure_dir(dir); }
    SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        sc_logw(L"write: %s failed (%lu)", path, GetLastError());
        return FALSE;
    }
    WriteFile(f, buf, n, &got, NULL);
    CloseHandle(f);
    sc_logw(L"write: %s (%lu bytes)", path, n);
    return got == n;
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
            if (DeleteFileW(sub))
                n++;
            else if (!gone()) /* a loaded driver */
                in_use(sub);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(dir);
    return n;
}

static int do_remove(const char *path_abs, BOOL recursive)
{
    WCHAR path[MAX_PATH];
    size_t pl = strlen(path_abs);
    path_a2w(path_abs, path, MAX_PATH);
    if (recursive) {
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
    if (!gone())
        in_use(path);
    return 0;
}

BOOL sc_apply(int mode)
{
    char *buf; DWORD size; char *line, *next;
    char cur_unit[32] = {0};
    BOOL cur_enabled = FALSE, in_rev = FALSE, cur_skip = FALSE;
    int done = 0, failed = 0;
    RestoreAct ra;

    PatchAct pa;
    char run_path[260] = {0}, run_args[260] = {0};
    BOOL run_wait = TRUE;
    char reg_key[260] = {0}, reg_name[64] = {0};
    char reg_type[16] = "dword";
    char write_path[260] = {0};

    if (!read_file_text(MANIFEST_TXT, &buf, &size)) {
        sc_logw(L"sc_apply: cannot read manifest.txt");
        return FALSE;
    }
    pick_exclusive(buf, size);
    if (mode == SC_APPLY)
        g_ntiles = 0;
    g_reverting = mode == SC_REVERT;
    memset(&pa, 0, sizeof(pa));
    memset(&ra, 0, sizeof(ra));

    line = buf;
    while (line < buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (!*line || line[0] == '#') {}
        else if (starts_with(line, "unit=")) {
            strncpy(cur_unit, line + 5, 31); cur_unit[31] = 0;
            in_rev = FALSE;
            cur_enabled = mode == SC_APPLY ? applying(cur_unit) : reverting(cur_unit);
            cur_skip = mode == SC_APPLY && skipping(cur_unit);
            if (cur_enabled && !cur_skip && mode == SC_APPLY) {
                sc_logw(L"==== applying unit %hs ====", cur_unit);
                progress_unit(cur_unit, FALSE);
            }
        } else if (!strcmp(line, "revert=1")) {
            in_rev = TRUE;
            if (cur_enabled && mode == SC_REVERT) {
                sc_logw(L"==== reverting unit %hs (unticked) ====", cur_unit);
                progress_unit(cur_unit, TRUE);
            }
        } else if (!cur_enabled || in_rev != (mode == SC_REVERT) ||
                   (cur_skip && !starts_with(line, "app_entry="))) {
            /* a skipped unit still lists its tile for tiles.xml */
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
        } else if (starts_with(line, "patch")) {
            if (patch_line(&pa, line)) {
                if (do_patch(&pa)) done++;
                else failed++;
                memset(&pa, 0, sizeof(pa));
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
                if (do_rename(src, dst, TRUE)) done++;
                else failed++;
            }
        } else if (starts_with(line, "rename_skip_if_dst=")) {
        } else if (starts_with(line, "remove=")) {
            int n = do_remove(line + 7, FALSE);
            if (n > 0) done += n;
        } else if (starts_with(line, "remove_tree=")) {
            int n = do_remove(line + 12, TRUE);
            if (n > 0) done += n;
            ak_hold_prelaunch();
        } else if (starts_with(line, "stop_autokit=1")) {
            stop_autokit();
            done++;
        } else if (starts_with(line, "write=")) {
            strncpy(write_path, line + 6, 259); write_path[259] = 0;
        } else if (starts_with(line, "write_b64=")) {
            if (write_path[0]) {
                if (do_write(write_path, line + 10)) done++;
                else failed++;
            }
            write_path[0] = 0;
        } else if (starts_with(line, "restore=")) {
            memset(&ra, 0, sizeof(ra));
            strncpy(ra.file, line + 8, 259);
        } else if (starts_with(line, "restore_src=")) {
            strncpy(ra.src, line + 12, 259);
        } else if (starts_with(line, "restore_mod=")) {
            if (ra.nmod < MAX_RESTORE_MODS)
                ra.mod[ra.nmod++] = (DWORD)strtoul(line + 12, NULL, 0);
        } else if (starts_with(line, "restore_stock_crc=")) {
            if (ra.nstock < MAX_PATCH_CRCS)
                ra.stock[ra.nstock++] = (DWORD)strtoul(line + 18, NULL, 0);
        } else if (starts_with(line, "restore_end=")) {
            if (ra.file[0] && ra.nstock) {
                if (do_restore(&ra)) done++;
                else failed++;
            }
            memset(&ra, 0, sizeof(ra));
        } else if (starts_with(line, "reg_del=")) {
            do_reg_del(line + 8);
            done++;
        } else if (starts_with(line, "reg_repl=")) {
            do_reg_repl(line + 9);
            done++;
        } else if (starts_with(line, "svc_dll=")) {
            if (do_svc_dll(line + 8)) done++;
            else failed++;
        } else if (starts_with(line, "reg_brand=")) {
            if (do_reg_brand(line + 10)) done++;
            else failed++;
        } else if (starts_with(line, "svc_restore=")) {
            WCHAR only[64];
            a2w(line + 12, only, 64);
            sc_logw(L"  svc_restore: %d service(s) back on their own DLL",
                    restore_services(wcscmp(only, L"1") ? only : NULL, g_reverting ? L"unticked" : L"uninstall"));
            done++;
        } else if (starts_with(line, "init_keep=")) {
            do_init_sweep(line + 10);
            done++;
        } else if (starts_with(line, "release_locks=1")) {
            release_locks();
            done++;
        } else if (starts_with(line, "uninstall_finish=1")) {
            uninstall_finish();
            done++;
        }
        line = next ? next + 1 : buf + size;
    }

    free(buf);
    g_reverting = FALSE;
    if (mode == SC_REVERT) {
        sc_logw(L"sc_revert: %d ok, %d failed", done, failed);
        return failed == 0;
    }

    if (g_ntiles && !g_uninstalled) {
        sc_logw(L"writing tiles.xml with %d tiles", g_ntiles);
        write_syncapps_xml(TILES_XML);
    }

    ak_release_prelaunch();
    sc_logw(L"sc_apply: %d ok, %d failed", done, failed);
    return failed == 0;
}
