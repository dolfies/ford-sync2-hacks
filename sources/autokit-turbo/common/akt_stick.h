/*
 * The USB stick (or card), whichever port it is in.
 */
#ifndef AKT_STICK_H
#define AKT_STICK_H

#include <windows.h>

static __inline int akt_removable(const WCHAR *name)
{
    static const WCHAR *const pfx[] = { L"USB Disk", L"Hard Disk", L"SDMemory", L"MMCMemory", NULL };
    int i;
    for (i = 0; pfx[i]; i++)
        if (!_wcsnicmp(name, pfx[i], wcslen(pfx[i])))
            return 1;
    return 0;
}

/* out = "\<volume>" of the mounted removable volume (CE marks mount points
   FILE_ATTRIBUTE_TEMPORARY) holding sync2hacks\, else of the first one; 0 if none */
static __inline int akt_find_stick(WCHAR *out)
{
    WIN32_FIND_DATAW fd;
    WCHAR p[MAX_PATH];
    HANDLE h = FindFirstFileW(L"\\*", &fd);
    const DWORD mount = FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_TEMPORARY;
    out[0] = 0;
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    do {
        if ((fd.dwFileAttributes & mount) != mount || !akt_removable(fd.cFileName))
            continue;
        _snwprintf(p, MAX_PATH, L"\\%s\\sync2hacks", fd.cFileName);
        if (GetFileAttributesW(p) != 0xFFFFFFFF) {
            _snwprintf(out, MAX_PATH, L"\\%s", fd.cFileName);
            break;
        }
        if (!out[0])
            _snwprintf(out, MAX_PATH, L"\\%s", fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out[0] != 0;
}

#endif
