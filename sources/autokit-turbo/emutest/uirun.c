/*
 * Device Emulator UI test: (re)starts AutoKit from <card>\ak on request so
 * its pages can be screenshotted. Started once as <card>\2577\autorun.exe
 * from Explorer, then stays running:
 *   host creates <card>\kill -> AutoKit (owner of the "AutoPlay" window) is
 *                                killed, "killed <n>" logged; the host can
 *                                now replace AutoKit's files
 *   host creates <card>\go   -> AutoKit is started, "started <n>" logged
 * Log: <card>\uirun.log. Also hides the CE taskbar (the car has none).
 */
#include <windows.h>
#include <stdio.h>

#define CARD L"\\Storage Card\\"

static int take(const wchar_t *name)
{
    return DeleteFileW(name) != 0;
}

static void say(const char *what, int n)
{
    FILE *f = _wfopen(CARD L"uirun.log", L"a");
    if (f) {
        fprintf(f, "%s %d\n", what, n);
        fclose(f);
    }
}

static void kill_autokit(void)
{
    HWND w;
    int i;
    for (i = 0; i < 3 && (w = FindWindowW(L"AutoPlay", NULL)) != NULL; i++) {
        DWORD pid = 0;
        HANDLE p;
        GetWindowThreadProcessId(w, &pid);
        p = OpenProcess(0, FALSE, pid);
        if (p) {
            TerminateProcess(p, 0);
            WaitForSingleObject(p, 5000);
            CloseHandle(p);
        }
        Sleep(500);
    }
}

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR c, int d)
{
    PROCESS_INFORMATION pi;
    HWND w;
    int n = 0;
    (void)a; (void)b; (void)c; (void)d;
    if ((w = FindWindowW(L"HHTaskBar", NULL)) != NULL)
        ShowWindow(w, SW_HIDE);
    take(CARD L"kill");
    take(CARD L"go");
    say("ready", 0);
    for (;;) {
        Sleep(300);
        if (take(CARD L"kill")) {
            kill_autokit();
            say("killed", ++n);
        }
        if (take(CARD L"go")) {
            BOOL ok = CreateProcessW(CARD L"ak\\AutoKit.exe", NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi);
            say(ok ? "started" : "start failed", n);
            if (ok) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
        }
    }
}
