/*
 * Toolhelp on WinCE 6 lives in toolhelp.dll; load it at runtime.
 * CE appends fields to the desktop structs, so the entries carry spare room at the end.
 */
#ifndef AKT_TOOLHELP_H
#define AKT_TOOLHELP_H

#include <windows.h>

#define AKT_TH32CS_SNAPPROCESS 0x2
#define AKT_TH32CS_SNAPTHREAD  0x4
#define AKT_TH32CS_SNAPMODULE  0x8

typedef struct {
    DWORD dwSize, cntUsage, th32ProcessID, th32DefaultHeapID, th32ModuleID, cntThreads,
        th32ParentProcessID;
    LONG pcPriClassBase;
    DWORD dwFlags;
    WCHAR szExeFile[MAX_PATH];
    DWORD th32MemoryBase, th32AccessKey;
    DWORD spare[4];
} AKT_PROCESSENTRY;

typedef struct {
    DWORD dwSize, cntUsage, th32ThreadID, th32OwnerProcessID;
    LONG tpBasePri, tpDeltaPri;
    DWORD dwFlags, th32AccessKey, th32CurrentProcessID;
    DWORD spare[4];
} AKT_THREADENTRY;

typedef struct {
    DWORD dwSize, th32ModuleID, th32ProcessID, GlblcntUsage, ProccntUsage;
    BYTE *modBaseAddr;
    DWORD modBaseSize;
    HMODULE hModule;
    WCHAR szModule[256];
    WCHAR szExePath[MAX_PATH];
    DWORD dwFlags;
    DWORD spare[4];
} AKT_MODULEENTRY;

typedef struct {
    HANDLE (*snapshot)(DWORD, DWORD);
    BOOL (*close)(HANDLE);
    BOOL (*proc_first)(HANDLE, AKT_PROCESSENTRY *), (*proc_next)(HANDLE, AKT_PROCESSENTRY *);
    BOOL (*thread_first)(HANDLE, AKT_THREADENTRY *), (*thread_next)(HANDLE, AKT_THREADENTRY *);
    BOOL (*mod_first)(HANDLE, AKT_MODULEENTRY *), (*mod_next)(HANDLE, AKT_MODULEENTRY *);
} AKT_TOOLHELP;

static __inline BOOL akt_toolhelp(AKT_TOOLHELP *th)
{
    HMODULE m = LoadLibraryW(L"toolhelp.dll");

    if (!m)
        m = GetModuleHandleW(L"coredll.dll");
#define AKT_TH_GET(f, n) th->f = (void *)GetProcAddressW(m, n)
    AKT_TH_GET(snapshot, L"CreateToolhelp32Snapshot");
    AKT_TH_GET(close, L"CloseToolhelp32Snapshot");
    AKT_TH_GET(proc_first, L"Process32FirstW");
    AKT_TH_GET(proc_next, L"Process32NextW");
    AKT_TH_GET(thread_first, L"Thread32First");
    AKT_TH_GET(thread_next, L"Thread32Next");
    AKT_TH_GET(mod_first, L"Module32FirstW");
    AKT_TH_GET(mod_next, L"Module32NextW");
#undef AKT_TH_GET
    if (!th->proc_first)
        th->proc_first = (void *)GetProcAddressW(m, L"Process32First");
    if (!th->proc_next)
        th->proc_next = (void *)GetProcAddressW(m, L"Process32Next");
    if (!th->mod_first)
        th->mod_first = (void *)GetProcAddressW(m, L"Module32First");
    if (!th->mod_next)
        th->mod_next = (void *)GetProcAddressW(m, L"Module32Next");
    return th->snapshot != NULL;
}

static __inline void akt_th_close(AKT_TOOLHELP *th, HANDLE s)
{
    if (th->close)
        th->close(s);
    else
        CloseHandle(s);
}

#endif
