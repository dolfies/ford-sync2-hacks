#include "shim_int.h"

static const WCHAR *const k_akdirs[] = { AKDIR, SEP_AKDIR, NULL };
static BOOL g_ak_stopped;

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
