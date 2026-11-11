/*
 * Opens AutoKit from the SYNC Apps menu and makes leaving it return to Ford's menu.
 */
#include <windows.h>

#ifndef AKDIR
#define AKDIR L"\\SyncExtendedPack\\Apps\\Media\\AutoKit"
#endif
#define WNDCLASS_AK L"AutoPlay"

static BOOL run(const WCHAR *exe)
{
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi))
        return FALSE;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

static BOOL shown(void)
{
    HWND w = FindWindowW(WNDCLASS_AK, NULL);
    return w && IsWindowVisible(w);
}

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    int t, hidden = 0;
    HANDLE alive, quit;

    (void)a; (void)b; (void)c; (void)d;
    /* akboost's reverse camera handling */
    alive = CreateEventW(NULL, TRUE, TRUE, L"AKTurbo/AkstartAlive");
    quit = CreateEventW(NULL, FALSE, FALSE, L"AKTurbo/AkstartQuit");
    if (quit)
        ResetEvent(quit);
    {
        HANDLE ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/Background");
        if (ev) {
            ResetEvent(ev);
            CloseHandle(ev);
        }
    }
    /* Already running: start the real exe directly so the debug logger doesn't open a second session */
    if (!(FindWindowW(WNDCLASS_AK, NULL) && run(AKDIR L"\\AutoKit_real.exe")) && !run(AKDIR L"\\AutoKit.exe"))
        return 1;

    for (t = 0; t < 300 && !shown(); t++)
        Sleep(100);
    if (!shown())
        return 2;

    while (hidden < 3) {
        if (quit && WaitForSingleObject(quit, 250) == WAIT_OBJECT_0)
            break;
        if (!quit)
            Sleep(250);
        hidden = shown() ? 0 : hidden + 1;
    }
    (void)alive; /* closed by exit */
    return 0;
}
