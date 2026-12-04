#include <windows.h>

BOOL KernelIoControl(DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD);

#define IOCTL_DEBUG_SERIAL_OFF 0x01011074
#define FLAG_KEY L"SOFTWARE\\Ford\\DataManager\\gns\\Sync2Hacks"

void uart_boot(void)
{
    HKEY k;
    DWORD v = 0, n = sizeof(v), t, off = 1;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, FLAG_KEY, 0, 0, &k) != ERROR_SUCCESS)
        return;
    if (RegQueryValueExW(k, L"NoDebugUart", NULL, &t, (BYTE *)&v, &n) != ERROR_SUCCESS || t != REG_DWORD)
        v = 0;
    RegCloseKey(k);
    if (v)
        KernelIoControl(IOCTL_DEBUG_SERIAL_OFF, &off, sizeof(off), NULL, 0, NULL);
}
