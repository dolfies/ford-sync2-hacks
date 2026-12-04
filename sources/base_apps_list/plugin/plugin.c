/*
 * Apps-list tile plugins.
 *
 * Built once per tile: -DPLUGIN_APP=L"<exe>" launches it through
 * AppRunner; without it the plugin reboots the APIM.
 */
#include <windows.h>

#define RUNNER L"/Sync2Hacks/AppRunner.exe"
#define IOCTL_HAL_REBOOT 0x0101003C

BOOL KernelIoControl(DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD);

BOOL WINAPI DllEntry(HANDLE dll, DWORD reason, LPVOID reserved)
{
    (void)dll; (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
#ifdef PLUGIN_APP
    {
        PROCESS_INFORMATION pi;
        if (CreateProcessW(RUNNER, PLUGIN_APP, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
#else
    KernelIoControl(IOCTL_HAL_REBOOT, NULL, 0, NULL, 0, NULL);
#endif
    return FALSE;
}
