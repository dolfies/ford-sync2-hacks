/*
 * Devices screen: the dongle's paired phones, with Forget functionality.
 */
#include <windows.h>
#include <string.h>
#include "akt_devices.h"

void akb_say(const char *fmt, ...);
BOOL akb_reverse(void);
HWND akb_clock_wnd(void);

#define W 800
#define H 480
#define HDR_H 64
#define LIST_Y 67               /* under the header's green accent */
#define FTR_Y 416
#define ROW_H 64
#define ROWS 5                  /* (FTR_Y - LIST_Y) / ROW_H */
#define BTN_W 200
#define BTN_H 48
#define BTN_Y (FTR_Y + (H - FTR_Y - BTN_H) / 2)
#define OPEN_X ((W - BTN_W) / 2) /* footer gap between Settings and Auto */
#define DONE_X 16
#define DONE_W 140
#define DONE_H 40
#define FORGET_W 140
#define FORGET_H 40
#define FORGET_X (W - 30 - FORGET_W)
#define DLG_X 120
#define DLG_Y 120
#define DLG_W 560
#define DLG_H 230
#define PARK (-4000)            /* off screen instead of hidden: see clock.c */
#define POLL_MS 100
#define RAISE_MS 500

#define C_WHITE RGB(0xFF, 0xFF, 0xFF)
#define C_HINT RGB(0xB4, 0xB4, 0xB4)
#define C_DIM RGB(0x8C, 0x8C, 0x8C)
#define C_GREEN RGB(0x45, 0xA1, 0x80)
#define C_RED RGB(0xE0, 0x40, 0x40)
#define C_PANEL RGB(0x1A, 0x1B, 0x1D)
#define C_LINE RGB(0x3A, 0x3D, 0x40)

enum { T_NONE = -1, T_DONE = 1000, T_UP, T_DOWN, T_CANCEL, T_CONFIRM, T_OPEN };

typedef struct {
    COLORREF top, bottom, border;
} Style;
static const Style S_GREY = { RGB(0x55, 0x58, 0x5C), RGB(0x2C, 0x2E, 0x31), RGB(0x6E, 0x72, 0x76) };
static const Style S_GREEN = { RGB(0x5C, 0xB8, 0x95), RGB(0x2E, 0x72, 0x5A), RGB(0x6F, 0xC9, 0xA6) };
static const Style S_RED = { RGB(0xC8, 0x52, 0x52), RGB(0x7A, 0x24, 0x24), RGB(0xE0, 0x74, 0x74) };
static const Style S_OFF = { RGB(0x3A, 0x3C, 0x3F), RGB(0x26, 0x27, 0x29), RGB(0x4A, 0x4D, 0x50) };

static HWND g_btn, g_list;
static HDC g_mem;
static HBITMAP g_bmp;
static HFONT g_f28, g_f22, g_f16;
static t_akb_dev_list g_get;
static t_akb_dev_forget g_forget;
static AkDev g_dev[AKD_MAX_DEV];
static int g_n, g_top, g_confirm = -1, g_press = T_NONE;
static DWORD g_seq;
static BOOL g_link, g_open, g_btn_shown;
static UINT g_ms;
/* Set while the list is open: akvideo keeps a phone session that comes up
   meanwhile off the screen (its overlay is keyed on black, so it would show
   through the list) until Done */
static HANDLE g_cover;
static WCHAR g_status[128];

static BOOL background_mode(void)
{
    static HANDLE ev;
    if (!ev)
        ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, L"AKTurbo/Background");
    return ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0;
}

static BOOL autokit_front(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD pid = 0;
    if (!w || !IsWindowVisible(w) || akb_reverse() || background_mode())
        return FALSE;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static BOOL phone_session(void)
{
    typedef BOOL (*t_fn)(void);
    t_fn fn = (t_fn)(void *)GetProcAddressW(GetModuleHandleW(L"libBoxUSB.dll"), L"akb_phone_session");
    return fn ? fn() : FALSE;
}

static BOOL proxy(void)
{
    HMODULE m;
    if (g_get && g_forget)
        return TRUE;
    if (!(m = GetModuleHandleW(L"libBoxUSB.dll")))
        return FALSE;
    g_get = (t_akb_dev_list)(void *)GetProcAddressW(m, L"akb_dev_list");
    g_forget = (t_akb_dev_forget)(void *)GetProcAddressW(m, L"akb_dev_forget");
    return g_get && g_forget;
}

/* TRUE if the list changed */
static BOOL refresh(void)
{
    DWORD seq = 0;
    BOOL link = FALSE;
    int n = 0;
    if (proxy())
        n = g_get(g_dev, AKD_MAX_DEV, &seq, &link);
    if (seq == g_seq && n == g_n && link == g_link)
        return FALSE;
    g_seq = seq;
    g_n = n;
    g_link = link;
    if (g_top > g_n - ROWS)
        g_top = g_n > ROWS ? g_n - ROWS : 0;
    if (g_confirm >= g_n)
        g_confirm = -1;
    return TRUE;
}

static void utf8w(const char *s, WCHAR *w, int cap)
{
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, cap))
        MultiByteToWideChar(CP_ACP, 0, s, -1, w, cap);
    w[cap - 1] = 0;
}

/* Appends ASCII `s` to `w` */
static void cat(WCHAR *w, int cap, const char *s)
{
    int n = lstrlenW(w);
    while (*s && n < cap - 1)
        w[n++] = (WCHAR)(BYTE)*s++;
    w[n] = 0;
}

/* "Connected now · CarPlay" / "CarPlay · last used 2026-12-02 14:03" / the MAC */
static void detail(const AkDev *d, WCHAR *w, int cap)
{
    w[0] = 0;
    if (d->connected) {
        lstrcpyW(w, L"Connected now");
        if (d->type[0]) {
            lstrcatW(w, L" \x00B7 ");
            cat(w, cap, d->type);
        }
        return;
    }
    cat(w, cap, d->type);
    if (d->last[0]) {
        if (d->type[0])
            lstrcatW(w, L" \x00B7 ");
        cat(w, cap, "last used ");
        cat(w, cap, d->last);
    }
    if (!w[0])
        cat(w, cap, d->mac);
}

/* ---- drawing ---------------------------------------------------------- */

static COLORREF mix(COLORREF a, COLORREF b, int num, int den)
{
    return RGB(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * num / den,
               GetGValue(a) + (GetGValue(b) - GetGValue(a)) * num / den,
               GetBValue(a) + (GetBValue(b) - GetBValue(a)) * num / den);
}

static void hline(HDC dc, int x0, int x1, int y, COLORREF c)
{
    RECT r;
    HBRUSH b = CreateSolidBrush(c);
    SetRect(&r, x0, y, x1, y + 1);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void box(HDC dc, int x, int y, int w, int h, COLORREF c)
{
    RECT r;
    HBRUSH b = CreateSolidBrush(c);
    SetRect(&r, x, y, x + w, y + h);
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void vgrad(HDC dc, int x, int y, int w, int h, COLORREF top, COLORREF bottom)
{
    int i;
    for (i = 0; i < h; i++)
        hline(dc, x, x + w, y + i, mix(top, bottom, i, h > 1 ? h - 1 : 1));
}

static void text(HDC dc, HFONT f, COLORREF c, int x, int y, int w, int h, const WCHAR *s, UINT fmt)
{
    RECT r;
    HGDIOBJ old = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetRect(&r, x, y, x + w, y + h);
    DrawTextW(dc, s, -1, &r, fmt | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, old);
}

/* ui_design.button(): vertical gradient, rounded 8 px corners, 1 px border,
   faint top highlight */
static void button(HDC dc, int x, int y, int w, int h, const Style *s, const WCHAR *label)
{
    static const int inset[8] = { 5, 3, 2, 1, 1, 0, 0, 0 };
    HPEN pen = CreatePen(PS_SOLID, 1, s->border);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    int i;
    for (i = 0; i < h; i++) {
        int k = i < 8 ? inset[i] : h - 1 - i < 8 ? inset[h - 1 - i] : 0;
        hline(dc, x + k, x + w - k, y + i, mix(s->top, s->bottom, i, h - 1));
    }
    RoundRect(dc, x, y, x + w, y + h, 16, 16);
    hline(dc, x + 8, x + w - 8, y + 1, mix(s->top, C_WHITE, 60, 255));
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(pen);
    if (label)
        text(dc, g_f22, s == &S_OFF ? C_DIM : C_WHITE, x, y - 1, w, h, label, DT_CENTER);
}

static void paint_button(HDC dc)
{
    button(dc, 0, 0, BTN_W, BTN_H, &S_GREY, L"Devices");
}

static BOOL scrollable(void)
{
    return g_n > ROWS;
}

static void paint_list(HDC dc)
{
    WCHAR w[160], name[100];
    int i;

    box(dc, 0, 0, W, H, RGB(0, 0, 0));
    vgrad(dc, 0, 0, W, HDR_H, RGB(0x3E, 0x41, 0x45), RGB(0x17, 0x18, 0x1A));
    box(dc, 0, HDR_H, W, LIST_Y - HDR_H, C_GREEN);
    text(dc, g_f28, C_WHITE, 120, 0, W - 240, HDR_H, L"Devices", DT_CENTER);
    button(dc, DONE_X, (HDR_H - DONE_H) / 2, DONE_W, DONE_H, &S_GREEN, L"Done");

    if (!g_n) {
        text(dc, g_f22, C_WHITE, 0, 200, W, 40,
             g_link ? L"No phones paired with the adapter" : L"Adapter not connected", DT_CENTER);
        text(dc, g_f16, C_HINT, 0, 240, W, 30,
             g_link ? L"Phones show up here once they've connected to Car Auto"
                    : L"Plug in the CarlinKit adapter to see its phones", DT_CENTER);
    }
    for (i = 0; i < ROWS && g_top + i < g_n; i++) {
        const AkDev *d = &g_dev[g_top + i];
        int y = LIST_Y + i * ROW_H;
        box(dc, 0, y, W, ROW_H, C_PANEL);
        hline(dc, 0, W, y + ROW_H - 1, C_LINE);
        utf8w(d->name[0] ? d->name : d->mac, name, 100);
        text(dc, g_f22, C_WHITE, 30, y + 6, FORGET_X - 50, 30, name, DT_LEFT);
        detail(d, w, 160);
        text(dc, g_f16, d->connected ? C_GREEN : C_DIM, 30, y + 36, FORGET_X - 50, 22, w, DT_LEFT);
        button(dc, FORGET_X, y + (ROW_H - FORGET_H) / 2, FORGET_W, FORGET_H, g_link ? &S_RED : &S_OFF, L"Forget");
    }

    vgrad(dc, 0, FTR_Y, W, H - FTR_Y, RGB(0x2C, 0x2E, 0x31), RGB(0x14, 0x15, 0x16));
    hline(dc, 0, W, FTR_Y, C_LINE);
    if (scrollable()) {
        button(dc, 24, BTN_Y, BTN_W, BTN_H, g_top > 0 ? &S_GREY : &S_OFF, L"Scroll up");
        button(dc, W - 24 - BTN_W, BTN_Y, BTN_W, BTN_H, g_top + ROWS < g_n ? &S_GREY : &S_OFF, L"Scroll down");
    }
    if (g_status[0])
        lstrcpynW(w, g_status, 160);
    else if (g_n && !g_link)
        lstrcpyW(w, L"Adapter not connected: can't forget now");
    else if (scrollable())
        wsprintfW(w, L"%d-%d of %d", g_top + 1, g_top + ROWS < g_n ? g_top + ROWS : g_n, g_n);
    else
        w[0] = 0;
    text(dc, g_f16, C_HINT, 24 + BTN_W, FTR_Y, W - 2 * (24 + BTN_W), H - FTR_Y, w, DT_CENTER);

    if (g_confirm >= 0) {
        const AkDev *d = &g_dev[g_confirm];
        HPEN pen = CreatePen(PS_SOLID, 1, C_LINE);
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        box(dc, DLG_X, DLG_Y, DLG_W, DLG_H, C_PANEL);
        Rectangle(dc, DLG_X, DLG_Y, DLG_X + DLG_W, DLG_Y + DLG_H);
        SelectObject(dc, op);
        SelectObject(dc, ob);
        DeleteObject(pen);
        text(dc, g_f22, C_WHITE, DLG_X, DLG_Y + 16, DLG_W, 34, L"Forget this phone?", DT_CENTER);
        utf8w(d->name[0] ? d->name : d->mac, name, 100);
        text(dc, g_f22, C_GREEN, DLG_X + 20, DLG_Y + 56, DLG_W - 40, 34, name, DT_CENTER);
        text(dc, g_f16, C_HINT, DLG_X, DLG_Y + 96, DLG_W, 26,
             L"It will have to pair with the adapter again.", DT_CENTER);
        button(dc, DLG_X + 40, DLG_Y + DLG_H - BTN_H - 24, BTN_W, BTN_H, &S_GREY, L"Cancel");
        button(dc, DLG_X + DLG_W - 40 - BTN_W, DLG_Y + DLG_H - BTN_H - 24, BTN_W, BTN_H, &S_RED, L"Forget");
    }
}

static void blit(HWND w, void (*fn)(HDC), int cx, int cy)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(w, &ps);
    HGDIOBJ old;
    SetBkMode(g_mem, TRANSPARENT);
    old = SelectObject(g_mem, g_bmp);
    fn(g_mem);
    BitBlt(dc, 0, 0, cx, cy, g_mem, 0, 0, SRCCOPY);
    SelectObject(g_mem, old);
    EndPaint(w, &ps);
}

/* ---- touch ------------------------------------------------------------- */

static BOOL in(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static int hit(int x, int y)
{
    int i;
    if (g_confirm >= 0) {
        if (in(x, y, DLG_X + 40, DLG_Y + DLG_H - BTN_H - 24, BTN_W, BTN_H))
            return T_CANCEL;
        if (in(x, y, DLG_X + DLG_W - 40 - BTN_W, DLG_Y + DLG_H - BTN_H - 24, BTN_W, BTN_H))
            return T_CONFIRM;
        return T_NONE;
    }
    if (in(x, y, DONE_X, 0, DONE_W + 20, HDR_H))
        return T_DONE;
    if (scrollable() && in(x, y, 24, BTN_Y, BTN_W, BTN_H))
        return T_UP;
    if (scrollable() && in(x, y, W - 24 - BTN_W, BTN_Y, BTN_W, BTN_H))
        return T_DOWN;
    for (i = 0; i < ROWS && g_top + i < g_n; i++)
        if (in(x, y, FORGET_X - 10, LIST_Y + i * ROW_H, FORGET_W + 20, ROW_H))
            return g_top + i;
    return T_NONE;
}

static void park(HWND w)
{
    if (w)
        SetWindowPos(w, NULL, PARK, PARK, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

/* Directly under the clock */
static void raise_list(int x, int y, UINT flags)
{
    HWND clk = akb_clock_wnd();
    SetWindowPos(g_list, clk ? clk : HWND_TOPMOST, x, y, W, H, flags | SWP_NOACTIVATE);
}

static void list_close(void)
{
    if (g_open)
        akb_say("devices: screen closed");
    g_open = FALSE;
    g_confirm = -1;
    g_press = T_NONE;
    park(g_list);
    if (g_cover)
        ResetEvent(g_cover);
}

static void list_open(void)
{
    g_open = TRUE;
    if (g_cover)
        SetEvent(g_cover);
    g_top = 0;
    g_confirm = -1;
    g_status[0] = 0;
    g_seq = 0;
    refresh();
    park(g_btn);
    g_btn_shown = FALSE;
    raise_list(0, 0, 0);
    InvalidateRect(g_list, NULL, FALSE);
    akb_say("devices: screen opened (%d phone(s), dongle %s)", g_n, g_link ? "connected" : "not connected");
}

static void act(int t)
{
    WCHAR name[100];
    switch (t) {
    case T_DONE:
        list_close();
        return;
    case T_UP:
        g_top = g_top > ROWS ? g_top - ROWS : 0;
        break;
    case T_DOWN:
        if (g_top + ROWS < g_n)
            g_top = g_top + 2 * ROWS <= g_n ? g_top + ROWS : g_n - ROWS;
        break;
    case T_CANCEL:
        g_confirm = -1;
        break;
    case T_CONFIRM: {
        AkDev d = g_dev[g_confirm];
        g_confirm = -1;
        utf8w(d.name[0] ? d.name : d.mac, name, 100);
        if (proxy() && g_forget(d.mac))
            wsprintfW(g_status, L"Forgot %s", name);
        else
            lstrcpyW(g_status, L"Couldn't forget: adapter not connected");
        refresh();
        break;
    }
    default:
        if (t >= 0 && t < g_n && g_link) {
            g_confirm = t;
            g_status[0] = 0;
        }
        break;
    }
    InvalidateRect(g_list, NULL, FALSE);
}

static void check(void)
{
    BOOL front = autokit_front(), want;
    UINT ms;
    if (!front) {
        if (g_open)
            list_close();
        if (g_btn_shown) {
            park(g_btn);
            g_btn_shown = FALSE;
        }
    } else if (g_open) {
        if (refresh())
            InvalidateRect(g_list, NULL, FALSE);
        /* AutoKit's window may have been raised over us */
        raise_list(0, 0, SWP_NOMOVE | SWP_NOSIZE);
    } else {
        /* AutoKit's own pages only: the phone's screen has no footer */
        want = !phone_session();
        if (want != g_btn_shown) {
            g_btn_shown = want;
            if (want)
                SetWindowPos(g_btn, HWND_TOPMOST, OPEN_X, BTN_Y, BTN_W, BTN_H, SWP_NOACTIVATE);
            else
                park(g_btn);
        }
        if (g_btn_shown)
            SetWindowPos(g_btn, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    ms = g_open || g_btn_shown ? RAISE_MS : POLL_MS;
    if (ms != g_ms) {
        g_ms = ms;
        SetTimer(g_btn, 1, ms, NULL);
    }
}

static void paint_btn_wnd(HWND w)
{
    blit(w, paint_button, BTN_W, BTN_H);
}

static void paint_list_wnd(HWND w)
{
    blit(w, paint_list, W, H);
}

static LRESULT CALLBACK btn_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_TIMER:
        check();
        return 0;
    case WM_LBUTTONDOWN:
        g_press = T_OPEN;
        return 0;
    case WM_LBUTTONUP:
        if (g_press == T_OPEN && in((short)LOWORD(lp), (short)HIWORD(lp), 0, 0, BTN_W, BTN_H))
            list_open();
        g_press = T_NONE;
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint_btn_wnd(w);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static LRESULT CALLBACK list_proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_LBUTTONDOWN:
        g_press = hit((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP: {
        int t = hit((short)LOWORD(lp), (short)HIWORD(lp));
        if (t != T_NONE && t == g_press)
            act(t);
        g_press = T_NONE;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint_list_wnd(w);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static HFONT mkfont(int px)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    lf.lfHeight = -px;
    lf.lfWeight = FW_NORMAL;
    wcscpy(lf.lfFaceName, L"Helvetica Neue LT Std");
    return CreateFontIndirectW(&lf);
}

static DWORD WINAPI dev_thread(LPVOID arg)
{
    WNDCLASSW wc;
    HDC scr;
    MSG msg;
    (void)arg;

    Sleep(3000);
    g_f28 = mkfont(28);
    g_f22 = mkfont(22);
    g_f16 = mkfont(16);
    scr = GetDC(NULL);
    g_mem = CreateCompatibleDC(scr);
    g_bmp = CreateCompatibleBitmap(scr, W, H);
    ReleaseDC(NULL, scr);
    memset(&wc, 0, sizeof(wc));
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpfnWndProc = btn_proc;
    wc.lpszClassName = L"AKDevicesBtn";
    RegisterClassW(&wc);
    wc.lpfnWndProc = list_proc;
    wc.lpszClassName = L"AKDevices";
    RegisterClassW(&wc);
    g_btn = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"AKDevicesBtn", L"", WS_POPUP, PARK, PARK, BTN_W, BTN_H,
                            NULL, NULL, wc.hInstance, NULL);
    g_list = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"AKDevices", L"", WS_POPUP, PARK, PARK, W, H, NULL,
                             NULL, wc.hInstance, NULL);
    g_cover = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/DevicesOpen");
    if (!g_btn || !g_list || !g_mem || !g_bmp) {
        akb_say("devices: window failed (%lu)", GetLastError());
        return 0;
    }
    ShowWindow(g_btn, SW_SHOWNOACTIVATE);
    ShowWindow(g_list, SW_SHOWNOACTIVATE);
    SetTimer(g_btn, 1, g_ms = POLL_MS, NULL);
    akb_say("devices: Devices button ready");
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

/* For power-down/exit */
void akb_devices_hide(void)
{
    park(g_list);
    park(g_btn);
    g_open = g_btn_shown = FALSE;
    if (g_cover)
        ResetEvent(g_cover);
}

void akb_devices_start(HMODULE self)
{
    HANDLE h;
    (void)self;
    if ((h = CreateThread(NULL, 0, dev_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
}
