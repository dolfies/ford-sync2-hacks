/*
 * Runs the chooser + apply flow from the stick, so nothing it replaces or
 * removes on the car is in use by it. sync2hacks_svc hands a new stick over to
 * this; "/finish" completes an uninstall the svc was left behind for. Its own
 * folder is the stick's sync2hacks\, whichever port it is in (also runnable
 * from Total Commander).
 */
#include <windows.h>
#include "../shim_core/shim_core.h"

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR cmd, int d)
{
    WCHAR dir[MAX_PATH];
    DWORD n;
    (void)a; (void)b; (void)d;
    n = GetModuleFileNameW(NULL, dir, MAX_PATH);
    while (n && dir[n - 1] != L'\\')
        n--;
    dir[n] = 0;
    shim_set_stick(dir);
    if (cmd && wcsstr(cmd, L"/finish"))
        shim_finish();
    else
        shim_run_once();
    return 0;
}
