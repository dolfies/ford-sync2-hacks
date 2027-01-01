#include "shim_int.h"

static const WCHAR *const k_akdirs[] = { AKDIR, SEP_AKDIR, NULL };
static BOOL g_ak_stopped;

#define AK_BACKUP_PARENT BACKUP_ROOT CAR_ROOT
#define AK_BACKUP AK_BACKUP_PARENT L"\\AutoKit"
#define AK_BACKUP_STAGE AK_BACKUP L".new"
#define AK_BACKUP_READY L"\\.complete"

static const WCHAR *const k_backup_files[] = {
    L"AutoKit.exe", L"AutoKit_real.exe", L"akpre.exe",
    L"Uigeardll2.dll", L"PAL2.dll", L"PALinterface2.dll", L"Thread2.dll", L"libFreetypeFont2.dll",
    L"akdiag.dll", L"akdebug.cfg",
};
#define AK_BACKUP_COUNT (sizeof(k_backup_files) / sizeof(k_backup_files[0]))

static BOOL flush_and_close(HANDLE f)
{
    BOOL flushed;

    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    flushed = FlushFileBuffers(f);
    return CloseHandle(f) && flushed;
}

static BOOL copy_backup_file(const WCHAR *src, const WCHAR *dst)
{
    HANDLE f;

    if (!CopyFileW(src, dst, TRUE) || !SetFileAttributesW(dst, FILE_ATTRIBUTE_NORMAL))
        return FALSE;
    f = CreateFileW(dst, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    return flush_and_close(f) && file_crc32(src) == file_crc32(dst);
}

/* The staging directory contains only files written by this backup step. */
static BOOL clear_backup_stage(void)
{
    WCHAR path[MAX_PATH];
    size_t i;

    if (GetFileAttributesW(AK_BACKUP_STAGE) == INVALID_FILE_ATTRIBUTES)
        return gone();
    for (i = 0; i < AK_BACKUP_COUNT; i++) {
        _snwprintf(path, MAX_PATH, AK_BACKUP_STAGE L"\\%s", k_backup_files[i]);
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path);
    }
    DeleteFileW(AK_BACKUP_STAGE AK_BACKUP_READY);
    if (!RemoveDirectoryW(AK_BACKUP_STAGE) && !gone()) {
        sc_logw(L"backup: could not clean up %s (%lu)", AK_BACKUP_STAGE, GetLastError());
        return FALSE;
    }
    return TRUE;
}

static BOOL keep_incomplete_backup(void)
{
    WCHAR path[MAX_PATH] = AK_BACKUP L".incomplete";
    DWORD i = 0, err;

    while (!MoveFileW(AK_BACKUP, path)) {
        err = GetLastError();
        if (err != ERROR_ALREADY_EXISTS && err != ERROR_FILE_EXISTS) {
            sc_logw(L"backup: could not set aside %s (%lu)", AK_BACKUP, err);
            return FALSE;
        }
        _snwprintf(path, MAX_PATH, AK_BACKUP L".incomplete.%lu", ++i);
    }
    sc_logw(L"backup: kept incomplete backup in %s", path);
    return TRUE;
}

static BOOL backup_autokit_files(void)
{
    /* Allow for allocation rounding and directory/marker metadata. */
    const DWORD allocation_slack = 64u << 10;
    WCHAR src[MAX_PATH], dst[MAX_PATH];
    BOOL present[AK_BACKUP_COUNT] = {0}, incomplete = FALSE;
    ULARGE_INTEGER available, total;
    ULONGLONG needed = allocation_slack;
    DWORD attrs;
    size_t i;
    int saved = 0;

    attrs = GetFileAttributesW(AKDIR);
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return gone();
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return FALSE;

    attrs = GetFileAttributesW(AK_BACKUP);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            DWORD ready_attrs = GetFileAttributesW(AK_BACKUP AK_BACKUP_READY);
            if (ready_attrs == INVALID_FILE_ATTRIBUTES) {
                if (!gone())
                    return FALSE;
            } else if (!(ready_attrs & FILE_ATTRIBUTE_DIRECTORY)) {
                sc_logw(L"backup: keeping %s", AK_BACKUP);
                return TRUE;
            }
        }
        incomplete = TRUE;
    } else if (!gone()) {
        return FALSE;
    }

    if (!clear_backup_stage())
        return FALSE;
    for (i = 0; i < AK_BACKUP_COUNT; i++) {
        WIN32_FIND_DATAW fd;
        HANDLE h;
        _snwprintf(src, MAX_PATH, AKDIR L"\\%s", k_backup_files[i]);
        h = FindFirstFileW(src, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            if (gone())
                continue;
        } else {
            FindClose(h);
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                needed += (((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow) + allocation_slack;
                present[i] = TRUE;
                saved++;
                continue;
            }
        }
        sc_logw(L"backup: could not size %s", src);
        return FALSE;
    }
    if (!saved)
        return TRUE;
    ensure_dir(AK_BACKUP_PARENT);
    if (!GetDiskFreeSpaceExW(AK_BACKUP_PARENT, &available, &total, NULL)) {
        sc_logw(L"backup: could not check free space in %s (%lu)", AK_BACKUP_PARENT, GetLastError());
        return FALSE;
    }
    if (available.QuadPart < needed) {
        sc_logw(L"backup: not enough free space in %s", AK_BACKUP_PARENT);
        return FALSE;
    }
    if (incomplete && !keep_incomplete_backup())
        return FALSE;
    if (!CreateDirectoryW(AK_BACKUP_STAGE, NULL)) {
        sc_logw(L"backup: could not create %s (%lu)", AK_BACKUP_STAGE, GetLastError());
        return FALSE;
    }
    for (i = 0; i < AK_BACKUP_COUNT; i++) {
        if (!present[i])
            continue;
        _snwprintf(src, MAX_PATH, AKDIR L"\\%s", k_backup_files[i]);
        _snwprintf(dst, MAX_PATH, AK_BACKUP_STAGE L"\\%s", k_backup_files[i]);
        if (!copy_backup_file(src, dst)) {
            sc_logw(L"backup: could not save %s", src);
            goto failed;
        }
    }
    if (!flush_and_close(CreateFileW(AK_BACKUP_STAGE AK_BACKUP_READY, GENERIC_WRITE, 0, NULL,
                                     CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL))) {
        sc_logw(L"backup: could not mark %s complete", AK_BACKUP_STAGE);
        goto failed;
    }
    /* Publish the complete set at once; MoveFileW won't replace an existing backup. */
    if (!MoveFileW(AK_BACKUP_STAGE, AK_BACKUP)) {
        sc_logw(L"backup: could not finish %s (%lu)", AK_BACKUP, GetLastError());
        goto failed;
    }
    sc_logw(L"backup: saved %d AutoKit file(s) in %s", saved, AK_BACKUP);
    return TRUE;

failed:
    clear_backup_stage();
    return FALSE;
}

BOOL backup_autokit(void)
{
    HANDLE mutex = CreateMutexW(NULL, FALSE, L"Sync2Hacks/AutoKitBackup");
    DWORD wait;
    BOOL ok = FALSE;
    if (!mutex)
        return FALSE;
    wait = WaitForSingleObject(mutex, 0);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) {
        ok = backup_autokit_files();
        ReleaseMutex(mutex);
    }
    CloseHandle(mutex);
    return ok;
}

static BOOL any_akdir(void)
{
    int i;
    for (i = 0; k_akdirs[i]; i++)
        if (GetFileAttributesW(k_akdirs[i]) != INVALID_FILE_ATTRIBUTES)
            return TRUE;
    return FALSE;
}

/* While stopped, AutoKit\installing keeps akpre from launching AutoKit */
void ak_hold_prelaunch(void)
{
    HANDLE h;
    if (!g_ak_stopped || GetFileAttributesW(AKDIR) == INVALID_FILE_ATTRIBUTES)
        return;
    h = CreateFileW(AKDIR L"\\installing", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
}

void ak_release_prelaunch(void)
{
    if (g_ak_stopped)
        DeleteFileW(AKDIR L"\\installing");
}

void stop_autokit(void)
{
    static const WCHAR *const pre[] = { L"akpre.exe", NULL };
    static const WCHAR *const ak[] = { L"akstart.exe", L"easyconnected.exe", L"AutoKit.exe",
                                       L"AutoKit_real.exe", NULL };
    HANDLE ev;
    if (g_ak_stopped || !any_akdir())
        return;
    g_ak_stopped = TRUE;
    ak_hold_prelaunch();
    kill_by_name(pre);
    if ((ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/AkstartQuit")) != NULL) {
        SetEvent(ev);
        CloseHandle(ev);
    }
    ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/VideoPause");
    if (ev && FindWindowW(L"AutoPlay", NULL)) {
        SetEvent(ev);
        Sleep(1500);
    }
    sc_logw(L"stop_autokit: %d AutoKit processes ended", kill_by_name(ak));
    if (ev) {
        ResetEvent(ev);
        CloseHandle(ev);
    }
    Sleep(500); /* let the loader drop the modules */
}
