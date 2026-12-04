/*
 * S2HInstall: Hijacks the "Install Applications/Updates" tile.
 */
#include <windows.h>

typedef BOOL (*t_set_dword)(LPCWSTR, DWORD);

#define MOUNT (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_TEMPORARY)

static BOOL launch(void)
{
    WIN32_FIND_DATAW fd;
    PROCESS_INFORMATION pi;
    WCHAR exe[MAX_PATH];
    HANDLE h;
    BOOL ok = FALSE;
    if (FindWindowW(L"Sync2HacksChooser", NULL))
        return TRUE;
    if ((h = FindFirstFileW(L"\\*", &fd)) == INVALID_HANDLE_VALUE)
        return FALSE;
    do {
        if ((fd.dwFileAttributes & MOUNT) != MOUNT)
            continue;
        wcscpy(exe, L"\\");
        wcscat(exe, fd.cFileName);
        wcscat(exe, L"\\sync2hacks\\apply.exe");
        if (GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES &&
            CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            ok = TRUE;
        }
    } while (!ok && FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

BOOL WINAPI DllEntry(HANDLE dll, DWORD reason, LPVOID reserved)
{
    HMODULE dm;
    t_set_dword set;
    BOOL ok;
    (void)dll; (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return TRUE;
    ok = launch();
    if ((dm = GetModuleHandleW(L"DataManager.dll")) != NULL &&
        (set = (t_set_dword)(void *)GetProcAddressW(dm, L"DPSetValueDWORD")) != NULL)
        set(L"Sync2Hacks.InstallerStick", ok);
    return FALSE;
}
