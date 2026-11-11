/*
 * pixel.dll: akturbo's way into AutoKit.
 *
 * Uigeardll2 (patched) always loads pixel.dll for its four blend routines.
 * This one first loads akboost.dll and, with debug logging on,
 * akdiag.dll; then it forwards the blend routines to the vendor's NEON
 * pixel.dll, shipped as pixel_neon.dll. If that can't be loaded it refuses to load.
 */
#include "akt_files.h"

/* Read by the export thunks in thunks.S; order matters */
void *akt_pixel_fn[4];

static const WCHAR *const names[4] = { L"MixPixel", L"MixPixel_Font", L"CopyPixel", L"MixColor" };
static HMODULE g_neon;

static BOOL attach(HMODULE self)
{
    WCHAR path[MAX_PATH];
    int i;

    if (akt_has(self, L"akdebug.cfg") && akt_path(self, path, L"akdiag.dll"))
        LoadLibraryW(path);
    if (akt_path(self, path, L"akboost.dll"))
        LoadLibraryW(path);
    if (!akt_path(self, path, L"pixel_neon.dll") || !(g_neon = LoadLibraryW(path)))
        return FALSE;
    for (i = 0; i < 4; i++) {
        if (!(akt_pixel_fn[i] = (void *)GetProcAddressW(g_neon, names[i]))) {
            FreeLibrary(g_neon);
            g_neon = NULL;
            return FALSE;
        }
    }
    return TRUE;
}

BOOL WINAPI DllMain(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        return attach((HMODULE)inst);
    if (reason == DLL_PROCESS_DETACH && g_neon)
        FreeLibrary(g_neon);
    return TRUE;
}
