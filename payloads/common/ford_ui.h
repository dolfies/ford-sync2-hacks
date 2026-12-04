/*
 * Hiding and showing Ford's UI around our own full-screen windows.
 */
#ifndef FORD_UI_H
#define FORD_UI_H

#include <windows.h>

static __inline void s2h_signal(const WCHAR *name)
{
    HANDLE h = OpenEventW(EVENT_ALL_ACCESS, FALSE, name);
    if (h) {
        SetEvent(h);
        CloseHandle(h);
    }
}

/* Bit 0 lets a background process take the foreground (CE) */
static __inline void s2h_front(HWND w)
{
    if (w)
        SetForegroundWindow((HWND)((ULONG_PTR)w | 1));
}

static __inline void ford_ui_hide(void)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    s2h_signal(L"SYNC_DESKTOP_HIDE_UI");
    if (desk)
        ShowWindow(desk, SW_HIDE);
}

static __inline void ford_ui_show(void)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    s2h_signal(L"SYNC_DESKTOP_SHOW_UI");
    if (desk) {
        ShowWindow(desk, SW_SHOW);
        s2h_front(desk);
    }
    s2h_signal(L"show");
    s2h_signal(L"HandleShow");
}

/* Display.RVCActive: the reverse camera */
static __inline BOOL s2h_rvc_active(void)
{
#ifdef UNDER_CE
    typedef BOOL (*t_get)(LPCWSTR, BYTE *);
    static t_get get;
    static BOOL tried;
    DWORD v = 0;
    if (!tried) {
        HMODULE dm = LoadLibraryW(L"DataManager.dll");
        tried = TRUE;
        get = dm ? (t_get)(void *)GetProcAddressW(dm, L"DPGetValueBool") : NULL;
    }
    return get && get(L"Display.RVCActive", (BYTE *)&v) && (v & 0xFF);
#else
    return FALSE;
#endif
}

#endif
