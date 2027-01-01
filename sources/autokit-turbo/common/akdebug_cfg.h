#ifndef AKDEBUG_CFG_H
#define AKDEBUG_CFG_H

#include <string.h>
#include "akt_stick.h"

/* The installer writes UTF-16LE without a BOM; also accept narrow text. */
static __inline BOOL akdebug_read_cfg(const WCHAR *appdir, WCHAR *cfg)
{
    WCHAR path[MAX_PATH];
    BYTE raw[2 * MAX_PATH];
    DWORD got = 0;
    size_t n;
    HANDLE h;
    BOOL ok;

    n = wcslen(appdir);
    if (n + sizeof(L"\\akdebug.cfg") / sizeof(WCHAR) > MAX_PATH)
        return FALSE;
    _snwprintf(path, MAX_PATH, L"%s\\akdebug.cfg", appdir);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    ok = ReadFile(h, raw, sizeof(raw) - 2, &got, NULL);
    CloseHandle(h);
    if (!ok || !got || got == sizeof(raw) - 2)
        return FALSE;
    if (got >= 2 && raw[1] == 0) {
        memcpy(cfg, raw, got & ~1u);
        cfg[got / 2] = 0;
    } else {
        raw[got] = 0;
        if (!MultiByteToWideChar(CP_ACP, 0, (char *)raw, -1, cfg, MAX_PATH))
            return FALSE;
    }
    n = wcslen(cfg);
    while (n && (cfg[n - 1] == L'\n' || cfg[n - 1] == L'\r' || cfg[n - 1] == L'\\'))
        cfg[--n] = 0;
    return n != 0;
}

/* Only accept absolute folders under USB mounts. Reject components that CE
   could reinterpret, especially "..", before checking the volume. */
static __inline BOOL akdebug_usb_dir(const WCHAR *cfg, WCHAR *dir)
{
    WCHAR volume[MAX_PATH];
    const WCHAR *part, *sep, *root_end;
    size_t n;
    DWORD attrs;

    if (!_wcsicmp(cfg, L"auto"))
        return akt_find_volume(dir, TRUE);
    if (cfg[0] != L'\\' || !cfg[1] || wcspbrk(cfg, L"/:\r\n\t"))
        return FALSE;
    root_end = wcschr(cfg + 1, L'\\');
    n = root_end ? (size_t)(root_end - cfg) : wcslen(cfg);
    memcpy(volume, cfg, n * sizeof(WCHAR));
    volume[n] = 0;
    if (!akt_usb_name(volume + 1))
        return FALSE;
    for (sep = root_end; sep; ) {
        part = sep + 1;
        sep = wcschr(part, L'\\');
        n = sep ? (size_t)(sep - part) : wcslen(part);
        if (!n || part[n - 1] == L'.' || part[n - 1] == L' ')
            return FALSE;
    }
    attrs = GetFileAttributesW(volume);
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & AKT_MOUNT_ATTRS) != AKT_MOUNT_ATTRS)
        return FALSE;
    attrs = GetFileAttributesW(cfg);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY))
        return FALSE;
    wcscpy(dir, cfg);
    return TRUE;
}

#endif
