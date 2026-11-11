/*
 * On-screen install chooser.
 *
 * Reads /USB Disk/SyncExtPack/manifest.txt, writes /USB Disk/SyncExtPack/choices.txt,
 * and exits with 0 (apply) or 1 (cancel). The parent (boot_shim.dll) does
 * the actual install.
 */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>

#define STICK           L"\\USB Disk\\sync2hacks"
#define MANIFEST_TXT    STICK L"\\manifest.txt"
#define CHOICES_TXT     STICK L"\\choices.txt"
#define LOG_TXT         STICK L"\\chooser.log"

#define SCREEN_W 800
#define SCREEN_H 480
#define MAX_UNITS 32

#define tout(dc, x, y, s, n) ExtTextOutW((dc), (x), (y), 0, NULL, (s), (n), NULL)

typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL  bReadAccess;
} MSGQUEUEOPTIONS;
#define MSGQUEUE_NOPRECOMMIT 1
HANDLE WINAPI CreateMsgQueue(LPCWSTR, MSGQUEUEOPTIONS *);
BOOL   WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);

typedef BOOL (*t_EVMSubscribe)(HANDLE, DWORD);

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void logw(const WCHAR *fmt, ...)
{
    WCHAR w[512];
    char a[1024];
    va_list ap;
    DWORD n, got;
    va_start(ap, fmt);
    _vsnwprintf(w, 511, fmt, ap);
    va_end(ap);
    w[511] = 0;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, a, sizeof(a) - 2, NULL, NULL);
    if (!n) return;
    a[n - 1] = '\r';
    a[n] = '\n';
    if (g_log != INVALID_HANDLE_VALUE)
        WriteFile(g_log, a, n + 1, &got, NULL);
    OutputDebugStringW(w);
}

typedef struct {
    char name[32];
    char title[80];
    char deps[128];      /* comma-separated */
    char desc[160];
    BOOL default_on;
    BOOL hidden;
    /* runtime */
    BOOL enabled;
    BOOL by_dep;         /* enabled only because something else depends on us */
} Unit;

static Unit g_units[MAX_UNITS];
static int g_nunits;
static int g_sel;

static void trim(char *s)
{
    char *end = s + strlen(s);
    while (end > s && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' '))
        *--end = 0;
    while (*s == ' ') memmove(s, s + 1, strlen(s));
}

static void copy_bounded(char *dst, const char *src, int cap)
{
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}

static BOOL parse_manifest(void)
{
    HANDLE f = CreateFileW(MANIFEST_TXT, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    DWORD size, got;
    char *buf, *line, *next;
    Unit *u = NULL;

    if (f == INVALID_HANDLE_VALUE) {
        logw(L"parse_manifest: can't open %s (err %lu)", MANIFEST_TXT, GetLastError());
        return FALSE;
    }
    size = GetFileSize(f, NULL);
    buf = malloc(size + 1);
    if (!buf || !ReadFile(f, buf, size, &got, NULL)) {
        logw(L"parse_manifest: read failed");
        CloseHandle(f);
        free(buf);
        return FALSE;
    }
    buf[size] = 0;
    CloseHandle(f);

    line = buf;
    while (line < buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (!*line || line[0] == '#') {
            /* blank or comment */
        } else if (!strncmp(line, "unit=", 5)) {
            if (g_nunits == MAX_UNITS) break;
            u = &g_units[g_nunits++];
            memset(u, 0, sizeof(*u));
            copy_bounded(u->name, line + 5, sizeof(u->name));
        } else if (u && !strncmp(line, "title=", 6)) {
            copy_bounded(u->title, line + 6, sizeof(u->title));
        } else if (u && !strncmp(line, "default=", 8)) {
            u->default_on = !strcmp(line + 8, "yes");
        } else if (u && !strncmp(line, "hidden=", 7)) {
            u->hidden = !strcmp(line + 7, "yes");
        } else if (u && !strncmp(line, "depends=", 8)) {
            copy_bounded(u->deps, line + 8, sizeof(u->deps));
        } else if (u && !strncmp(line, "desc=", 5)) {
            /* keep only the first description line */
            if (!u->desc[0])
                copy_bounded(u->desc, line + 5, sizeof(u->desc));
        }
        line = next ? next + 1 : buf + size;
    }
    free(buf);
    logw(L"parse_manifest: %d units", g_nunits);
    return g_nunits > 0;
}

static int find_unit(const char *name)
{
    int i;
    for (i = 0; i < g_nunits; i++)
        if (!strcmp(g_units[i].name, name))
            return i;
    return -1;
}

static void expand_deps(void)
{
    int i, changed = 1;
    while (changed) {
        changed = 0;
        for (i = 0; i < g_nunits; i++) {
            if (!g_units[i].enabled || !g_units[i].deps[0]) continue;
            char tmp[128], *p;
            copy_bounded(tmp, g_units[i].deps, sizeof(tmp));
            for (p = strtok(tmp, ","); p; p = strtok(NULL, ",")) {
                int j = find_unit(p);
                if (j >= 0 && !g_units[j].enabled) {
                    g_units[j].enabled = TRUE;
                    g_units[j].by_dep = TRUE;
                    changed = 1;
                }
            }
        }
    }
}

static void init_defaults(void)
{
    int i;
    for (i = 0; i < g_nunits; i++) {
        g_units[i].enabled = g_units[i].default_on;
        g_units[i].by_dep  = FALSE;
    }
    expand_deps();
}

static HWND g_wnd;
static HFONT g_fn_title, g_fn_row, g_fn_help;

static int visible_count(void)
{
    int i, n = 0;
    for (i = 0; i < g_nunits; i++)
        if (!g_units[i].hidden) n++;
    return n;
}

static int nth_visible(int idx)
{
    int i, n = 0;
    for (i = 0; i < g_nunits; i++) {
        if (g_units[i].hidden) continue;
        if (n == idx) return i;
        n++;
    }
    return -1;
}

static void draw(HDC dc)
{
    RECT r;
    HBRUSH bg = CreateSolidBrush(RGB(0, 0, 0));
    int i, y = 70, line_h = 32, max_rows;

    r.left = 0; r.top = 0; r.right = SCREEN_W; r.bottom = SCREEN_H;
    FillRect(dc, &r, bg);
    DeleteObject(bg);

    SetBkMode(dc, TRANSPARENT);

    /* Title bar */
    SetTextColor(dc, RGB(255, 255, 255));
    SelectObject(dc, g_fn_title);
    tout(dc, 24, 18, L"ford-sync2-hacks  -  pick what to install", 43);

    /* List */
    SelectObject(dc, g_fn_row);
    max_rows = (SCREEN_H - 70 - 70) / line_h;
    int scroll = g_sel >= max_rows ? g_sel - max_rows + 1 : 0;
    for (i = 0; i < max_rows; i++) {
        int idx = scroll + i, uidx = nth_visible(idx);
        if (uidx < 0) break;
        Unit *u = &g_units[uidx];
        WCHAR line[160];
        BOOL selected = (idx == g_sel);
        const WCHAR *mark = u->enabled ? (u->by_dep ? L"[*]" : L"[x]") : L"[ ]";
        if (selected) {
            SetTextColor(dc, RGB(255, 220, 80));
            tout(dc, 20, y + i * line_h, L">", 1);
        } else {
            SetTextColor(dc, RGB(200, 200, 200));
        }
        _snwprintf(line, 159, L"  %s  %hs", mark, u->title);
        line[159] = 0;
        tout(dc, 40, y + i * line_h, line, (int)wcslen(line));
    }

    /* Hint bar */
    SelectObject(dc, g_fn_help);
    SetTextColor(dc, RGB(150, 180, 220));
    tout(dc, 24, SCREEN_H - 54,
             L"Up/Down: move    OK: toggle    Phone: install    Eject: cancel",
             64);
    tout(dc, 24, SCREEN_H - 28,
             L"[*] = picked by a dependency; untick manually first to remove",
             61);
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    PAINTSTRUCT ps;
    HDC dc;
    switch (m) {
    case WM_PAINT:
        dc = BeginPaint(w, &ps);
        draw(dc);
        EndPaint(w, &ps);
        return 0;
    case WM_SETCURSOR:
        SetCursor(NULL);
        return TRUE;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static void create_ui(HINSTANCE h)
{
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.hInstance = h;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"Sync2HacksChooser";
    RegisterClassW(&wc);

    g_wnd = CreateWindowExW(0, L"Sync2HacksChooser", L"chooser",
                            WS_POPUP, 0, 0, SCREEN_W, SCREEN_H,
                            NULL, NULL, h, NULL);

    {
        LOGFONTW lf;
        memset(&lf, 0, sizeof(lf));
        wcscpy(lf.lfFaceName, L"Arial");
        lf.lfCharSet = ANSI_CHARSET;
        lf.lfOutPrecision = OUT_DEFAULT_PRECIS;
        lf.lfClipPrecision = CLIP_DEFAULT_PRECIS;
        lf.lfQuality = DEFAULT_QUALITY;
        lf.lfHeight = 28; lf.lfWeight = FW_BOLD;
        g_fn_title = CreateFontIndirectW(&lf);
        lf.lfHeight = 22; lf.lfWeight = FW_NORMAL;
        g_fn_row = CreateFontIndirectW(&lf);
        lf.lfHeight = 18; lf.lfWeight = FW_NORMAL;
        g_fn_help = CreateFontIndirectW(&lf);
    }

    /* Push Ford HMI out of the way and claim foreground */
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    if (desk) ShowWindow(desk, SW_HIDE);

    ShowWindow(g_wnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_wnd);
    SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, SCREEN_W, SCREEN_H, SWP_SHOWWINDOW);
    InvalidateRect(g_wnd, NULL, FALSE);
}

static void restore_ui(void)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    if (desk) ShowWindow(desk, SW_SHOWNORMAL);
    if (g_wnd) DestroyWindow(g_wnd);
}

static BOOL write_choices(void)
{
    HANDLE f;
    DWORD got;
    char buf[2048];
    int i, n = 0;

    f = CreateFileW(CHOICES_TXT, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        logw(L"write_choices: can't open %s (%lu)", CHOICES_TXT, GetLastError());
        return FALSE;
    }
    n += _snprintf(buf + n, sizeof(buf) - n,
                   "# ford-sync2-hacks choices\n");
    for (i = 0; i < g_nunits && n < (int)sizeof(buf) - 64; i++) {
        if (!g_units[i].enabled) continue;
        n += _snprintf(buf + n, sizeof(buf) - n, "%s\n", g_units[i].name);
    }
    WriteFile(f, buf, n, &got, NULL);
    CloseHandle(f);
    logw(L"write_choices: %d bytes", n);
    return TRUE;
}

#define KEY_UP      1
#define KEY_DOWN    2
#define KEY_OK      3
#define KEY_APPLY   4
#define KEY_CANCEL  5

static int map_key(DWORD id)
{
    switch (id) {
    case 11001: case 11003: case 11055:
    case 11077: case 11006:
        return KEY_UP;
    case 11002: case 11004: case 11054:
    case 11078: case 11007:
        return KEY_DOWN;
    case 11005:
        return KEY_OK;
    case 11012: case 11049:
        return KEY_APPLY;
    case 11015: case 11017: case 11050:
        return KEY_CANCEL;
    }
    return 0;
}

static int ui_loop(void)
{
    HMODULE evm = LoadLibraryW(L"EVM.dll");
    t_EVMSubscribe sub = evm ? (t_EVMSubscribe)GetProcAddressW(evm, L"EVMSubscribe") : NULL;
    MSGQUEUEOPTIONS o;
    HANDLE q;
    int rc = 1;

    if (!sub) { logw(L"EVM.dll missing"); return 1; }

    memset(&o, 0, sizeof(o));
    o.dwSize = sizeof(o);
    o.dwFlags = MSGQUEUE_NOPRECOMMIT;
    o.cbMaxMessage = 0x1000;
    o.bReadAccess = TRUE;
    q = CreateMsgQueue(NULL, &o);
    if (!q || !sub(q, 11)) { logw(L"EVM subscribe failed"); return 1; }

    for (;;) {
        BYTE buf[0x1000];
        DWORD got = 0, fl = 0;
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
            if (m.message == WM_QUIT) goto done;
        }
        if (!ReadMsgQueue(q, buf, sizeof(buf), &got, 50, &fl))
            continue;
        if (got < 12) continue;
        DWORD id = buf[0] | buf[1] << 8 | buf[2] << 16 | (DWORD)buf[3] << 24;
        DWORD cb = buf[8] | buf[9] << 8;
        BOOL pressed = cb > 0 && (buf[12] & 1);
        if (!pressed) continue;
        int k = map_key(id);
        int vn = visible_count();
        switch (k) {
        case KEY_UP:
            if (g_sel > 0) g_sel--;
            InvalidateRect(g_wnd, NULL, FALSE);
            break;
        case KEY_DOWN:
            if (g_sel < vn - 1) g_sel++;
            InvalidateRect(g_wnd, NULL, FALSE);
            break;
        case KEY_OK: {
            int ui = nth_visible(g_sel);
            if (ui >= 0) {
                g_units[ui].enabled = !g_units[ui].enabled;
                g_units[ui].by_dep = FALSE;
                /* Re-expand deps for the whole set. */
                int i;
                for (i = 0; i < g_nunits; i++)
                    g_units[i].by_dep = FALSE;
                expand_deps();
            }
            InvalidateRect(g_wnd, NULL, FALSE);
            break;
        }
        case KEY_APPLY:
            write_choices();
            rc = 0;
            goto done;
        case KEY_CANCEL:
            logw(L"user cancelled");
            rc = 1;
            goto done;
        }
    }
done:
    return rc;
}

int WINAPI WinMain(HINSTANCE h, HINSTANCE prev, LPWSTR cmd, int show)
{
    (void)prev; (void)cmd; (void)show;

    g_log = CreateFileW(LOG_TXT, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    logw(L"chooser start");

    if (!parse_manifest()) {
        logw(L"no manifest; exiting");
        return 1;
    }
    init_defaults();

    create_ui(h);
    int rc = ui_loop();
    restore_ui();

    if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    return rc;
}
