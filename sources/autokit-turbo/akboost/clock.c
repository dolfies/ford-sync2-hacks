/*
 * Clock in the right end of AutoKit's "Car Auto" header.
 */
#include <windows.h>
#include "akt_files.h"

#define CLK_W 120
#define CLK_H 64
#define PARK (-4000)
#define POLL_MS 100 /* waiting for AutoKit to come to the front */
#define RAISE_MS 500

void akb_say(const char *fmt, ...);
BOOL akb_reverse(void);

static HWND g_clk;
static BOOL g_24h, g_visible;
static WORD g_shown_min = 0xFFFF;
static UINT g_ms;
static HFONT g_font;

static BOOL phone_session(void)
{
    typedef BOOL (*t_fn)(void);
    t_fn fn = (t_fn)(void *)GetProcAddressW(GetModuleHandleW(L"libBoxUSB.dll"), L"akb_phone_session");
    return fn ? fn() : FALSE;
}

static BOOL autokit_front(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD pid = 0;
    if (!w || !IsWindowVisible(w) || akb_reverse())
        return FALSE;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static void paint(HWND w)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    SYSTEMTIME st;
    WCHAR txt[16];
    RECT r;
    int y, h;
    HFONT old;

    /* header gradient, row by row (same colours as hdr.png) */
    for (y = 0; y < CLK_H; y++) {
        HBRUSH b = CreateSolidBrush(RGB(0x3E + (0x17 - 0x3E) * y / (CLK_H - 1), 0x41 + (0x18 - 0x41) * y / (CLK_H - 1),
                                        0x45 + (0x1A - 0x45) * y / (CLK_H - 1)));
        SetRect(&r, 0, y, CLK_W, y + 1);
        FillRect(dc, &r, b);
        DeleteObject(b);
    }
    GetLocalTime(&st);
    h = st.wHour;
    if (!g_24h) {
        h %= 12;
        if (!h)
            h = 12;
    }
    _snwprintf(txt, 16, g_24h ? L"%02d:%02d" : L"%d:%02d", h, st.wMinute);
    txt[15] = 0;
    old = g_font ? SelectObject(dc, g_font) : NULL;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0xC8, 0xCA, 0xCC));
    SetRect(&r, 0, 0, CLK_W - 18, CLK_H);
    DrawTextW(dc, txt, -1, &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    if (old)
        SelectObject(dc, old);
    g_shown_min = st.wMinute;
    EndPaint(w, &ps);
}

static void check(HWND w)
{
    BOOL want = autokit_front() && !phone_session();
    SYSTEMTIME st;
    if (want != g_visible) {
        g_visible = want;
        SetWindowPos(w, HWND_TOPMOST, want ? GetSystemMetrics(SM_CXSCREEN) - CLK_W : PARK, want ? 0 : PARK, CLK_W,
                     CLK_H, SWP_NOACTIVATE);
    }
    if (g_ms != (g_visible ? RAISE_MS : POLL_MS)) {
        g_ms = g_visible ? RAISE_MS : POLL_MS;
        SetTimer(w, 1, g_ms, NULL);
    }
    if (!g_visible)
        return;
    GetLocalTime(&st);
    if (st.wMinute != g_shown_min)
        InvalidateRect(w, NULL, FALSE);
    /* AutoKit's window may have been raised over us */
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static LRESULT CALLBACK clk_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_TIMER:
        check(w);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(w);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static DWORD WINAPI clk_thread(LPVOID arg)
{
    WNDCLASSW wc;
    LOGFONTW lf;
    MSG msg;
    (void)arg;

    Sleep(3000);
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -24;
    lf.lfWeight = FW_NORMAL;
    wcscpy(lf.lfFaceName, L"Helvetica Neue LT Std");
    g_font = CreateFontIndirectW(&lf);
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = clk_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"AKHeaderClock";
    RegisterClassW(&wc);
    g_clk = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"AKHeaderClock", L"", WS_POPUP, PARK, PARK, CLK_W,
                            CLK_H, NULL, NULL, wc.hInstance, NULL);
    if (!g_clk) {
        akb_say("clock: window failed (%lu)", GetLastError());
        return 0;
    }
    ShowWindow(g_clk, SW_SHOWNOACTIVATE);
    SetTimer(g_clk, 1, g_ms = POLL_MS, NULL);
    akb_say("clock: header clock ready (%s)", g_24h ? "24 h" : "12 h");
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

void akb_clock_hide(void)
{
    if (g_clk)
        SetWindowPos(g_clk, NULL, PARK, PARK, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    g_visible = FALSE;
}

HWND akb_clock_wnd(void)
{
    return g_visible ? g_clk : NULL;
}

void akb_clock_start(HMODULE self)
{
    HANDLE h;
    if (akt_has(self, L"noclock"))
        return;
    g_24h = akt_has(self, L"clock24");
    if ((h = CreateThread(NULL, 0, clk_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
}
