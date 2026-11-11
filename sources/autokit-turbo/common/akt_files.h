/*
 * Files next to a module.
 */
#ifndef AKT_FILES_H
#define AKT_FILES_H

#include <windows.h>

/* path = folder of mod + name; 0 if it doesn't fit */
static __inline int akt_path(HMODULE mod, WCHAR *path, const WCHAR *name)
{
    DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);

    while (n > 0 && path[n - 1] != L'\\')
        n--;
    if (!n || n + wcslen(name) + 1 > MAX_PATH)
        return 0;
    wcscpy(path + n, name);
    return 1;
}

/* TRUE if the file name exists next to mod */
static __inline int akt_has(HMODULE mod, const WCHAR *name)
{
    WCHAR path[MAX_PATH];
    return akt_path(mod, path, name) && GetFileAttributesW(path) != 0xFFFFFFFF;
}

#endif
