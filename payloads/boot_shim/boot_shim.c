#include <windows.h>
#include "../shim_core/shim_core.h"

static DWORD WINAPI bs_worker(LPVOID arg)
{
    (void)arg;
    shim_run_once();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    DisableThreadLibraryCalls(hinst);
    HANDLE t = CreateThread(NULL, 0, bs_worker, NULL, 0, NULL);
    if (t) CloseHandle(t);
    return TRUE;
}
