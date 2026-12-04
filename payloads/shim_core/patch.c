#include "shim_int.h"

static void backup_path_for(const WCHAR *file, WCHAR *out, int cap)
{
    _snwprintf(out, cap, L"%s%s", BACKUP_ROOT, file);
}

static BOOL crc_in(DWORD crc, const DWORD *list, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (list[i] == crc) return TRUE;
    return FALSE;
}

/* Feeds one manifest line */
BOOL patch_line(PatchAct *p, const char *line)
{
    const char *v = strchr(line, '=');
    DWORD crc;
    if (!v) return FALSE;
    crc = (DWORD)strtoul(++v, NULL, 0);
    if (starts_with(line, "patch=")) {
        memset(p, 0, sizeof(*p));
        strncpy(p->file, v, 259);
    } else if (starts_with(line, "patch_src=")) {
        strncpy(p->src, v, 259);
    } else if (starts_with(line, "patch_stock_crc=")) {
        if (p->nstock < MAX_PATCH_CRCS) p->stock[p->nstock++] = crc;
    } else if (starts_with(line, "patch_prev_crc=")) {
        if (p->nprev < MAX_PATCH_CRCS) p->prev[p->nprev++] = crc;
    } else if (starts_with(line, "patch_end=")) {
        return p->file[0] && p->src[0] && p->nstock;
    }
    return FALSE;
}

BOOL do_patch(const PatchAct *p)
{
    WCHAR file[MAX_PATH], src[MAX_PATH], backup[MAX_PATH];
    DWORD actual, src_crc, bak_crc;
    BOOL have_backup;
    path_a2w(p->file, file, MAX_PATH);
    path_a2w(p->src, src, MAX_PATH);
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
    backup_path_for(file, backup, MAX_PATH);
    have_backup = GetFileAttributesW(backup) != INVALID_FILE_ATTRIBUTES;
    bak_crc = have_backup ? file_crc32(backup) : 0;
    if (have_backup && !crc_in(bak_crc, p->stock, p->nstock))
        /* Backups may be tainted by SyncExtPack, or the firmware version is not recognized */
        sc_logw(L"backup: %s CRC %08lx is not a known stock version; ignored", backup, bak_crc);
    if (crc_in(actual, p->stock, p->nstock)) {
        if (have_backup) {
            sc_logw(L"backup: %s already present; kept", backup);
        } else if (copy_file(file, backup) && file_crc32(backup) == actual) {
            sc_logw(L"backup: %s -> %s", file, backup);
        } else {
            sc_logw(L"backup: FAILED %s (%lu); not patched", file, GetLastError());
            return FALSE;
        }
    } else if (crc_in(actual, p->prev, p->nprev)) {
        /* not stock (earlier build, SyncExtPack): replaced */
    } else if (have_backup && crc_in(bak_crc, p->stock, p->nstock)) {
        /* our stock backup: what's there is an earlier build's patch */
    } else {
        sc_logw(L"patch: %s CRC %08lx is neither stock (%08lx, %d more) nor a known earlier version; skipped",
                file, actual, p->stock[0], p->nstock - 1);
        return FALSE;
    }
    sc_logw(L"patch: %s CRC %08lx -> replacing", file, actual);
    return copy_file(src, file);
}

BOOL do_restore(const RestoreAct *r)
{
    WCHAR file[MAX_PATH], src[MAX_PATH], bak[MAX_PATH];
    const WCHAR *from = NULL;
    DWORD cur, want = 0, c;
    BOOL have_bak;
    path_a2w(r->file, file, MAX_PATH);
    if (!wexists(file)) {
        sc_logw(L"restore: %s missing; left alone", file);
        return TRUE;
    }
    if (crc_in(cur = file_crc32(file), r->stock, r->nstock))
        return TRUE;
    backup_path_for(file, bak, MAX_PATH);
    have_bak = wexists(bak);
    if (!crc_in(cur, r->mod, r->nmod) && !have_bak) {
        sc_logw(L"restore: %s CRC %08lx is neither stock (%08lx, %d more) nor a known modification; left alone",
                file, cur, r->stock[0], r->nstock - 1);
        return FALSE;
    }
    if (have_bak) {
        if (crc_in(c = file_crc32(bak), r->stock, r->nstock)) {
            from = bak;
            want = c;
        } else {
            sc_logw(L"restore: backup %s CRC %08lx not a known stock version; ignored", bak, c);
        }
    }
    if (!from && r->src[0]) {
        path_a2w(r->src, src, MAX_PATH);
        if (crc_in(c = file_crc32(src), r->stock, r->nstock)) {
            from = src;
            want = c;
        } else {
            sc_logw(L"restore: stock copy %s missing or not stock (%08lx)", src, c);
        }
    }
    if (!from) {
        sc_logw(L"restore: %s (CRC %08lx): no stock backup; left alone", file, cur);
        return FALSE;
    }
    SetFileAttributesW(file, FILE_ATTRIBUTE_NORMAL);
    if (!copy_file(from, file) || file_crc32(file) != want) {
        sc_logw(L"restore: FAILED %s", file);
        return FALSE;
    }
    sc_logw(L"restore: %s %08lx -> stock %08lx (%s)", file, cur, want, from == bak ? L"backup" : L"stick copy");
    return TRUE;
}
