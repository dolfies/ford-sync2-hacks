#include "shim_int.h"

static const WCHAR *const k_akdirs[] = { AKDIR, SEP_AKDIR, NULL };
static BOOL g_ak_stopped;

#define AK_BACKUP BACKUP_ROOT AKDIR
#define AK_BACKUP_STAGE AK_BACKUP L".new"
#define AK_BACKUP_READY L"\\.complete"

static BOOL copy_backup_file(const WCHAR *src, const WCHAR *dst)
{
    HANDLE f;
    BOOL flushed;

    SetFileAttributesW(dst, FILE_ATTRIBUTE_NORMAL); /* an earlier incomplete copy */
    if (!copy_file(src, dst) || !SetFileAttributesW(dst, FILE_ATTRIBUTE_NORMAL))
        return FALSE;
    f = CreateFileW(dst, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    flushed = FlushFileBuffers(f);
    if (!CloseHandle(f) || !flushed)
        return FALSE;
    return file_crc32(src) == file_crc32(dst);
}

static BOOL backup_autokit_files(void)
{
    static const WCHAR *const files[] = {
        L"AutoKit.exe", L"AutoKit_real.exe", L"akpre.exe",
        L"Uigeardll2.dll", L"PAL2.dll", L"PALinterface2.dll", L"Thread2.dll", L"libFreetypeFont2.dll",
        L"akdiag.dll", L"akdebug.cfg", NULL,
    };
    WCHAR src[MAX_PATH], dst[MAX_PATH];
    HANDLE ready;
    DWORD attrs;
    int i, saved = 0;

    attrs = GetFileAttributesW(AKDIR);
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return gone();
    if (!(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return FALSE;

    attrs = GetFileAttributesW(AK_BACKUP);
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        DWORD ready_attrs = GetFileAttributesW(AK_BACKUP AK_BACKUP_READY);
        if (!(attrs & FILE_ATTRIBUTE_DIRECTORY) || ready_attrs == INVALID_FILE_ATTRIBUTES ||
            (ready_attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            sc_logw(L"backup: %s exists without a completion marker; kept", AK_BACKUP);
            return FALSE;
        }
        sc_logw(L"backup: keeping %s", AK_BACKUP);
        return TRUE;
    }
    if (!gone())
        return FALSE;

    for (i = 0; files[i]; i++) {
        _snwprintf(src, MAX_PATH, AKDIR L"\\%s", files[i]);
        _snwprintf(dst, MAX_PATH, AK_BACKUP_STAGE L"\\%s", files[i]);
        attrs = GetFileAttributesW(src);
        if (attrs == INVALID_FILE_ATTRIBUTES && gone()) {
            /* A retry must not publish files left from an earlier attempt. */
            if (DeleteFileW(dst) || gone())
                continue;
        } else if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY) &&
                   copy_backup_file(src, dst)) {
            saved++;
            continue;
        }
        sc_logw(L"backup: could not save %s", src);
        return FALSE;
    }
    if (!saved)
        return TRUE;
    ready = CreateFileW(AK_BACKUP_STAGE AK_BACKUP_READY, GENERIC_WRITE, 0, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (ready == INVALID_HANDLE_VALUE || !CloseHandle(ready)) {
        sc_logw(L"backup: could not mark %s complete (%lu)", AK_BACKUP_STAGE, GetLastError());
        return FALSE;
    }
    /* Publish the complete set at once; MoveFileW won't replace an existing backup. */
    if (!MoveFileW(AK_BACKUP_STAGE, AK_BACKUP)) {
        sc_logw(L"backup: could not finish %s (%lu)", AK_BACKUP, GetLastError());
        return FALSE;
    }
    sc_logw(L"backup: saved %d AutoKit file(s) in %s", saved, AK_BACKUP);
    return TRUE;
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
