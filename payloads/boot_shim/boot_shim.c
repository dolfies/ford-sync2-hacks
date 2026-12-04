#include <windows.h>
#include "../shim_core/shim_core.h"

static HMODULE g_self;

static DWORD WINAPI bs_worker(LPVOID arg)
{
    (void)arg;
    if (shim_find_stick(g_self))
        shim_run_once();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    HANDLE t;
    (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    g_self = (HMODULE)hinst;
    DisableThreadLibraryCalls(hinst);
    t = CreateThread(NULL, 0, bs_worker, NULL, 0, NULL);
    if (t) CloseHandle(t);
    return TRUE;
}
