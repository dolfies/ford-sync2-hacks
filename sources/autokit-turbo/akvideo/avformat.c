/*
 * Stub. See avcodec.c
 */
#include <windows.h>

__declspec(dllexport) void av_register_all(void)
{
}

BOOL WINAPI DllMain(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}
