/*
 * Opens AutoKit from the SYNC Apps menu and makes leaving it return to Ford's menu.
 */
#include <windows.h>

#ifndef AKDIR
#define AKDIR L"\\Sync2Hacks\\AutoKit"
#endif
#define WNDCLASS_AK L"AutoPlay"
#define POLL_MS 250
#define SHOW_WAIT_MS 30000
#define HIDDEN_POLLS 3
#define FORD_OVER_MS 1000
#define REFRONT_MS 8000
#define RETAP_DEBOUNCE_MS 1000

static BOOL run(const WCHAR *exe)
{
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi))
        return FALSE;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

static BOOL visible(HWND w)
{
    return w && IsWindowVisible(w);
}

static BOOL is_set(const WCHAR *name)
{
    HANDLE h = OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
    BOOL set = h && WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    if (h)
        CloseHandle(h);
    return set;
}

static void refront(HWND ak)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    HANDLE h = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"SYNC_DESKTOP_HIDE_UI");
    if (h) {
        SetEvent(h);
        CloseHandle(h);
    }
    if (desk)
        ShowWindow(desk, SW_HIDE);
    if (visible(ak))
        SetForegroundWindow((HWND)((DWORD)ak | 1));
}

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    HANDLE alive, quit, bg, retap, h[2];
    DWORD n = 0, t0, now, shown_at = 0, ford_at = 0, retap_at = 0;
    int hidden = 0, refronts = 0;

    (void)a; (void)b; (void)c; (void)d;
    /* akpre doesn't pre-launch while this exists */
    alive = CreateEventW(NULL, TRUE, TRUE, L"AKTurbo/AkstartAlive");
    quit = CreateEventW(NULL, FALSE, FALSE, L"AKTurbo/AkstartQuit");
    if (quit)
        ResetEvent(quit);
    bg = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/Background");
    if (bg)
        ResetEvent(bg);
    retap = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"Sync2Hacks/RunnerRetap");
    if (quit)
        h[n++] = quit;
    if (retap)
        h[n++] = retap;

    if (!(FindWindowW(WNDCLASS_AK, NULL) && run(AKDIR L"\\AutoKit_real.exe")) && !run(AKDIR L"\\AutoKit.exe"))
        return 1;

    t0 = GetTickCount();
    for (;;) {
        DWORD r = WAIT_TIMEOUT;
        HANDLE ev = NULL;
        HWND ak, desk;

        if (n)
            r = WaitForMultipleObjects(n, h, FALSE, POLL_MS);
        else
            Sleep(POLL_MS);
        if (r < WAIT_OBJECT_0 + n)
            ev = h[r - WAIT_OBJECT_0];
        now = GetTickCount();
        if (ev && ev == quit)
            break;
        if (bg && WaitForSingleObject(bg, 0) == WAIT_OBJECT_0)
            ResetEvent(bg);
        ak = FindWindowW(WNDCLASS_AK, NULL);
        if (ev && ev == retap) {
            if (now - retap_at < RETAP_DEBOUNCE_MS) {
                Sleep(50);
                continue;
            }
            retap_at = now;
            refront(ak);
            refronts = 0;
            ford_at = 0;
            if (shown_at)
                shown_at = now | 1;
            else
                t0 = now;
            continue;
        }
        if (!shown_at) {
            if (visible(ak))
                shown_at = now | 1;
            else if (now - t0 > SHOW_WAIT_MS)
                return 2;
            continue;
        }
        if (!visible(ak)) {
            ford_at = 0;
            if (++hidden >= HIDDEN_POLLS)
                break;
            continue;
        }
        hidden = 0;
        desk = FindWindowW(L"DESKTOP", NULL);
        if (!visible(desk)) {
            ford_at = 0;
            continue;
        }
        /* Ford's UI over a visible AutoKit */
        if (!ford_at)
            ford_at = now | 1;
        if (now - ford_at < FORD_OVER_MS)
            continue;
        if (!refronts && now - shown_at < REFRONT_MS && !is_set(L"AKTurbo/Reverse")) {
            refronts++;
            ford_at = 0;
            refront(ak);
            continue;
        }
        ShowWindow(ak, SW_HIDE); /* as Eject: AutoKit to the background */
        break;
    }
    (void)alive; /* closed by exit */
    return 0;
}
