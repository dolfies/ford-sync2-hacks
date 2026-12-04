/*
 * akturbo in-process diagnostics.
 *
 * Loaded into AutoKit by pixel.dll while debug logging is on. It
 *   - hooks the coredll imports of AutoKit.exe and the vendor DLLs in its
 *     folder (GDI blits, invalidation, message dispatch, timers, threads,
 *     module loads, GetProcAddress) and DirectDraw surfaces (through a
 *     per-object vtable copy, never by patching the shared ddraw.dll),
 *   - collects decode stats from our avcodec and dongle traffic from the
 *     libBoxUSB proxy (see akdiag.h),
 * and every two seconds writes a summary as "AKD ..." debug strings, which
 * the akdebug wrapper records.
 */
#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "akdiag.h"
#include "akt_toolhelp.h"
#include "akt_files.h"

#define REPORT_MS 2000
#define MAX_MODS 96
#define MAX_ROLES 32
#define MAX_TYPES 40

int WINAPI CeGetThreadPriority(HANDLE);

static CRITICAL_SECTION g_cs;
static LARGE_INTEGER g_qpf;

static DWORD now_us(void)
{
    LARGE_INTEGER t;
    if (g_qpf.QuadPart && QueryPerformanceCounter(&t))
        return (DWORD)((t.QuadPart / g_qpf.QuadPart) * 1000000 +
                       (t.QuadPart % g_qpf.QuadPart) * 1000000 / g_qpf.QuadPart);
    return GetTickCount() * 1000;
}

static void out(const char *line)
{
    WCHAR w[1024];
    int n = MultiByteToWideChar(CP_ACP, 0, line, -1, w + 4, 1017);
    if (n <= 0)
        return;
    memcpy(w, L"AKD ", 8);
    wcscpy(w + 4 + n - 1, L"\r\n");
    OutputDebugStringW(w);
}

static void logf_(const char *fmt, ...)
{
    char b[1000];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(b, sizeof(b) - 1, fmt, ap);
    va_end(ap);
    b[sizeof(b) - 1] = 0;
    out(b);
}

/* Accumulates one long line, flushed at ~900 chars so nothing is cut */
typedef struct { char b[960]; int n; const char *head; } Line;

static void line_start(Line *l, const char *head)
{
    l->head = head;
    l->n = _snprintf(l->b, sizeof(l->b), "%s", head);
}

static void line_add(Line *l, const char *fmt, ...)
{
    char t[300];
    int k;
    va_list ap;
    va_start(ap, fmt);
    k = _vsnprintf(t, sizeof(t) - 1, fmt, ap);
    va_end(ap);
    if (k < 0)
        k = sizeof(t) - 1;
    t[k] = 0;
    if (l->n + k > 900) {
        out(l->b);
        l->n = _snprintf(l->b, sizeof(l->b), "%s ...", l->head);
    }
    memcpy(l->b + l->n, t, k + 1);
    l->n += k;
}

static void line_end(Line *l)
{
    if (l->n > (int)strlen(l->head))
        out(l->b);
}

typedef struct { DWORD base, end; char name[28]; BYTE patched; WCHAR path[MAX_PATH]; } Mod;
static Mod g_mods[MAX_MODS];
static volatile int g_nmods;
static WCHAR g_appdir[MAX_PATH];
static HMODULE g_self;

static int mod_of(DWORD a)
{
    int i;
    for (i = 0; i < g_nmods; i++)
        if (a >= g_mods[i].base && a < g_mods[i].end)
            return i;
    return -1;
}

static const char *addr_str(DWORD a, char *buf)
{
    int m = mod_of(a);
    if (m < 0)
        sprintf(buf, "%08lx", a);
    else
        sprintf(buf, "%s+%lx", g_mods[m].name, a - g_mods[m].base);
    return buf;
}

static int add_module(DWORD base, DWORD size, const WCHAR *path)
{
    const WCHAR *n = wcsrchr(path, L'\\');
    int i;

    n = n ? n + 1 : path;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < g_nmods; i++)
        if (g_mods[i].base == base) {
            LeaveCriticalSection(&g_cs);
            return i;
        }
    if (g_nmods == MAX_MODS) {
        LeaveCriticalSection(&g_cs);
        return -1;
    }
    g_mods[i].base = base;
    g_mods[i].end = base + size;
    WideCharToMultiByte(CP_ACP, 0, n, -1, g_mods[i].name, sizeof(g_mods[i].name) - 1, NULL, NULL);
    wcsncpy(g_mods[i].path, path, MAX_PATH - 1);
    g_mods[i].patched = 0;
    g_nmods = i + 1;
    LeaveCriticalSection(&g_cs);
    return i;
}

/* Only AutoKit's own folder, minus our DLLs */
static BOOL hookable(const WCHAR *path)
{
    static const WCHAR *ours[] = { L"akdiag.dll", L"libBoxUSB.dll", L"libBoxUSB_real.dll",
                                   L"avcodec-56.dll", L"avutil-54.dll", L"avformat-56.dll",
                                   L"pixel.dll", L"pixel_neon.dll", L"akboost.dll" };
    size_t n = wcslen(g_appdir);
    const WCHAR *base = wcsrchr(path, L'\\');
    unsigned i;

    if (!n || _wcsnicmp(path, g_appdir, n) != 0 || path[n] != L'\\')
        return FALSE;
    base = base ? base + 1 : path;
    for (i = 0; i < sizeof(ours) / sizeof(*ours); i++)
        if (_wcsicmp(base, ours[i]) == 0)
            return FALSE;
    return TRUE;
}

typedef struct { const WCHAR *name; void *repl; void **orig; int slots; } Hook;

#define DECL(ret, name, args) typedef ret (*t_##name) args; static t_##name o_##name; static ret h_##name args
DECL(BOOL, BitBlt, (HDC, int, int, int, int, HDC, int, int, DWORD));
DECL(BOOL, StretchBlt, (HDC, int, int, int, int, HDC, int, int, int, int, DWORD));
DECL(int, SetDIBitsToDevice, (HDC, int, int, DWORD, DWORD, int, int, UINT, UINT, const void *, const BITMAPINFO *, UINT));
DECL(int, StretchDIBits, (HDC, int, int, int, int, int, int, int, int, const void *, const BITMAPINFO *, UINT, DWORD));
DECL(BOOL, TransparentImage, (HDC, int, int, int, int, HANDLE, int, int, int, int, COLORREF));
DECL(BOOL, AlphaBlend, (HDC, int, int, int, int, HDC, int, int, int, int, DWORD));
DECL(BOOL, PatBlt, (HDC, int, int, int, int, DWORD));
DECL(int, DrawTextW, (HDC, LPCWSTR, int, RECT *, UINT));
DECL(BOOL, ExtTextOutW, (HDC, int, int, UINT, const RECT *, LPCWSTR, UINT, const int *));
DECL(BOOL, InvalidateRect, (HWND, const RECT *, BOOL));
DECL(BOOL, UpdateWindow, (HWND));
DECL(LRESULT, DispatchMessageW, (const MSG *));
DECL(BOOL, GetMessageW, (MSG *, HWND, UINT, UINT));
DECL(BOOL, PeekMessageW, (MSG *, HWND, UINT, UINT, UINT));
DECL(UINT, SetTimer, (HWND, UINT, UINT, TIMERPROC));
DECL(BOOL, SetThreadPriority, (HANDLE, int));
DECL(BOOL, CeSetThreadPriority, (HANDLE, int));
DECL(HANDLE, CreateThread, (LPSECURITY_ATTRIBUTES, DWORD, LPTHREAD_START_ROUTINE, LPVOID, DWORD, LPDWORD));
DECL(HMODULE, LoadLibraryW, (LPCWSTR));
DECL(HMODULE, LoadLibraryExW, (LPCWSTR, HANDLE, DWORD));
DECL(FARPROC, GetProcAddressW, (HMODULE, LPCWSTR));
DECL(FARPROC, GetProcAddressA, (HMODULE, LPCSTR));
DECL(BOOL, ShowWindow, (HWND, int));

#define H(n) { L## #n, (void *)h_##n, (void **)&o_##n, 0 }
static Hook g_hooks[] = {
    H(BitBlt), H(StretchBlt), H(SetDIBitsToDevice), H(StretchDIBits), H(TransparentImage),
    H(AlphaBlend), H(PatBlt), H(DrawTextW), H(ExtTextOutW), H(InvalidateRect), H(UpdateWindow),
    H(DispatchMessageW), H(GetMessageW), H(PeekMessageW), H(SetTimer), H(SetThreadPriority), H(CeSetThreadPriority),
    H(CreateThread), H(LoadLibraryW), H(LoadLibraryExW), H(GetProcAddressW), H(GetProcAddressA),
    H(ShowWindow),
};
#define NHOOKS (sizeof(g_hooks) / sizeof(*g_hooks))

static void write_slot(DWORD *slot, DWORD val)
{
    DWORD old;
    if (VirtualProtect(slot, 4, PAGE_READWRITE, &old)) {
        *slot = val;
        VirtualProtect(slot, 4, old, &old);
    } else {
        *slot = val;
    }
}

static BYTE *read_file(const WCHAR *path, DWORD max, DWORD *size)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    BYTE *buf = NULL;
    DWORD n, got = 0;

    if (h == INVALID_HANDLE_VALUE)
        return NULL;
    n = GetFileSize(h, NULL);
    if (n > max)
        n = max;
    if (n >= 1024 && (buf = malloc(n)) != NULL && (!ReadFile(h, buf, n, &got, NULL) || got != n)) {
        free(buf);
        buf = NULL;
    }
    CloseHandle(h);
    *size = n;
    return buf;
}

static IMAGE_NT_HEADERS *file_nt(BYTE *f, DWORD size)
{
    IMAGE_DOS_HEADER *d = (IMAGE_DOS_HEADER *)f;
    IMAGE_NT_HEADERS *nt;
    if (d->e_magic != IMAGE_DOS_SIGNATURE || d->e_lfanew < 0 || (DWORD)d->e_lfanew + sizeof(*nt) > size)
        return NULL;
    nt = (IMAGE_NT_HEADERS *)(f + d->e_lfanew);
    return nt->Signature == IMAGE_NT_SIGNATURE ? nt : NULL;
}

static DWORD rva_off(IMAGE_NT_HEADERS *nt, DWORD rva, DWORD size)
{
    IMAGE_SECTION_HEADER *s = IMAGE_FIRST_SECTION(nt);
    int i;
    for (i = 0; i < nt->FileHeader.NumberOfSections; i++, s++) {
        DWORD len = s->Misc.VirtualSize > s->SizeOfRawData ? s->Misc.VirtualSize : s->SizeOfRawData;
        if (rva >= s->VirtualAddress && rva < s->VirtualAddress + len) {
            DWORD off = rva - s->VirtualAddress + s->PointerToRawData;
            return off < size ? off : 0;
        }
    }
    return 0;
}

static DWORD file_image_base(const WCHAR *path)
{
    DWORD size, base = 0;
    BYTE *f = read_file(path, 4096, &size);
    IMAGE_NT_HEADERS *nt = f ? file_nt(f, size) : NULL;
    if (nt)
        base = nt->OptionalHeader.ImageBase;
    free(f);
    return base;
}


/* Point a module's coredll import slots at our wrappers */
static int patch_module(int m)
{
    Mod *md = &g_mods[m];
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *imp;
    DWORD size, off;
    BYTE *f;
    int n = 0, slots = 0;

    if (md->patched)
        return 0;
    md->patched = 1;
    if (!(f = read_file(md->path, 0x2000000, &size)) || !(nt = file_nt(f, size))) {
        logf_("%s: can't read PE file %ls", md->name, md->path);
        free(f);
        return 0;
    }
    if (md->end == md->base)
        md->end = md->base + nt->OptionalHeader.SizeOfImage;
    off = rva_off(nt, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress, size);
    for (imp = (IMAGE_IMPORT_DESCRIPTOR *)(f + off); off && (BYTE *)(imp + 1) <= f + size && imp->Name; imp++) {
        DWORD noff = rva_off(nt, imp->Name, size), *slot;
        int before = n;
        if (!noff || (_stricmp((char *)f + noff, "coredll.dll") != 0 && _stricmp((char *)f + noff, "coredll") != 0))
            continue;
        slot = (DWORD *)(md->base + imp->FirstThunk);
        if (IsBadReadPtr(slot, 4)) {
            logf_("%s: import slots at %08lx not readable", md->name, (DWORD)slot);
            continue;
        }
        for (; *slot; slot++, slots++) {
            unsigned h;
            for (h = 0; h < NHOOKS; h++)
                if (*g_hooks[h].orig && *slot == (DWORD)*g_hooks[h].orig) {
                    write_slot(slot, (DWORD)g_hooks[h].repl);
                    g_hooks[h].slots++;
                    n++;
                }
        }
        if (n == before) {
            slot = (DWORD *)(md->base + imp->FirstThunk);
            logf_("%s: no coredll slot matched; first %08lx %08lx %08lx %08lx", md->name, slot[0],
                  slot[0] ? slot[1] : 0, slot[0] && slot[1] ? slot[2] : 0, slot[0] && slot[1] && slot[2] ? slot[3] : 0);
        }
    }
    free(f);
    logf_("module %08lx-%08lx %s: hooked %d of %d coredll imports", md->base, md->end, md->name, n, slots);
    return n;
}

/* Base address of a loaded module, by file name, from toolhelp */
static DWORD find_base(const WCHAR *path, DWORD *size)
{
    AKT_TOOLHELP th;
    AKT_MODULEENTRY me;
    const WCHAR *name = wcsrchr(path, L'\\');
    DWORD base = 0;
    HANDLE s;
    BOOL more;

    name = name ? name + 1 : path;
    if (!akt_toolhelp(&th) || !th.mod_first)
        return 0;
    s = th.snapshot(AKT_TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (s == INVALID_HANDLE_VALUE)
        return 0;
    me.dwSize = sizeof(me) - sizeof(me.spare);
    for (more = th.mod_first(s, &me); more && !base; more = th.mod_next(s, &me)) {
        if (_wcsicmp(me.szModule, name) == 0) {
            base = (DWORD)me.modBaseAddr;
            *size = me.modBaseSize;
        }
        me.dwSize = sizeof(me) - sizeof(me.spare);
    }
    akt_th_close(&th, s);
    return base;
}

/* Base address of a loaded DLL from its exports: address of the first named
   export minus that export's RVA in the file. Works without toolhelp */
static DWORD base_from_exports(HMODULE h, const WCHAR *path)
{
    IMAGE_NT_HEADERS *nt;
    IMAGE_EXPORT_DIRECTORY *ed;
    DWORD size, off, base = 0, *names, *funcs, noff;
    WORD *ords;
    BYTE *f = read_file(path, 0x2000000, &size);
    WCHAR wname[128];
    FARPROC p;

    if (!f || !(nt = file_nt(f, size)))
        goto out;
    off = rva_off(nt, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress, size);
    if (!off)
        goto out;
    ed = (IMAGE_EXPORT_DIRECTORY *)(f + off);
    if (!ed->NumberOfNames || !rva_off(nt, ed->AddressOfNames, size) || !rva_off(nt, ed->AddressOfFunctions, size) ||
        !rva_off(nt, ed->AddressOfNameOrdinals, size))
        goto out;
    names = (DWORD *)(f + rva_off(nt, ed->AddressOfNames, size));
    funcs = (DWORD *)(f + rva_off(nt, ed->AddressOfFunctions, size));
    ords = (WORD *)(f + rva_off(nt, ed->AddressOfNameOrdinals, size));
    if (!(noff = rva_off(nt, names[0], size)))
        goto out;
    MultiByteToWideChar(CP_ACP, 0, (char *)f + noff, -1, wname, 127);
    wname[127] = 0;
    p = o_GetProcAddressW ? o_GetProcAddressW(h, wname) : NULL;
    if (p)
        base = (DWORD)p - funcs[ords[0]];
out:
    free(f);
    return base;
}

/* Register a module by handle (from LoadLibrary) and hook it if it lives in
   the AutoKit folder */
static void take_module(HMODULE h)
{
    WCHAR path[MAX_PATH];
    DWORD base, size = 0;
    int m;

    if (!h || !GetModuleFileNameW(h, path, MAX_PATH))
        return;
    if (!(base = find_base(path, &size)) && !(base = base_from_exports(h, path))) {
        if (hookable(path))
            logf_("no base address for %ls", path);
        return;
    }
    m = add_module(base, size, path);
    if (m >= 0 && hookable(path))
        patch_module(m);
}

/* Every module in the process, through toolhelp */
static void sweep_modules(BOOL verbose)
{
    AKT_TOOLHELP th;
    AKT_MODULEENTRY me;
    HANDLE s;
    BOOL more;

    if (!akt_toolhelp(&th) || !th.mod_first) {
        logf_("toolhelp unavailable");
        return;
    }
    s = th.snapshot(AKT_TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (s == INVALID_HANDLE_VALUE) {
        logf_("module snapshot failed (%lu)", GetLastError());
        return;
    }
    me.dwSize = sizeof(me) - sizeof(me.spare);
    if (!th.mod_first(s, &me))
        logf_("module snapshot empty (error %lu)", GetLastError());
    me.dwSize = sizeof(me) - sizeof(me.spare);
    for (more = th.mod_first(s, &me); more; more = th.mod_next(s, &me)) {
        const WCHAR *path = me.szExePath[0] ? me.szExePath : me.szModule;
        int m = add_module((DWORD)me.modBaseAddr, me.modBaseSize, path);
        if (m >= 0 && hookable(path))
            patch_module(m);
        else if (verbose)
            logf_("module %08lx-%08lx %ls", (DWORD)me.modBaseAddr, (DWORD)me.modBaseAddr + me.modBaseSize, path);
        me.dwSize = sizeof(me) - sizeof(me.spare);
    }
    akt_th_close(&th, s);
}

/* Every DLL from the AutoKit folder that is loaded (no toolhelp needed) */
static void sweep_folder(void)
{
    WCHAR pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE f;

    _snwprintf(pat, MAX_PATH, L"%s\\*.dll", g_appdir);
    if ((f = FindFirstFileW(pat, &fd)) == INVALID_HANDLE_VALUE)
        return;
    do {
        HMODULE h = GetModuleHandleW(fd.cFileName);
        if (h)
            take_module(h);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

static struct { DWORD tid; const char *name; } g_roles[MAX_ROLES];

static void role(const char *name)
{
    DWORD tid = GetCurrentThreadId();
    int i;
    for (i = 0; i < MAX_ROLES && g_roles[i].tid; i++)
        if (g_roles[i].tid == tid && g_roles[i].name == name)
            return;
    if (i == MAX_ROLES)
        return;
    g_roles[i].tid = tid;
    g_roles[i].name = name;
    logf_("role tid=%08lx %s prio=%d", tid, name, CeGetThreadPriority(GetCurrentThread()));
}

enum { K_BITBLT, K_STRETCHBLT, K_SETDIB, K_STRETCHDIB, K_TRANSIMG, K_ALPHA, K_PATBLT, K_DRAWTEXT,
       K_EXTTEXT, NKIND };
static const char *const kind_name[NKIND] = { "BitBlt", "StretchBlt", "SetDIBitsToDevice",
    "StretchDIBits", "TransparentImage", "AlphaBlend", "PatBlt", "DrawText", "ExtTextOut" };

typedef struct { DWORD n, us, max_us, kpix, w, h; } Acc;
typedef struct { DWORD type, n, bytes, max; } TypeAcc;

enum { M_PAINT, M_TIMER, M_MOUSE, M_KEY, M_USER, M_OTHER, NMSG };
static const char *const msg_name[NMSG] = { "paint", "timer", "mouse", "key", "user", "other" };

enum { D_BLT, D_FLIP, D_GETDC, D_LOCK, D_RELDC, D_UNLOCK, D_OVERLAY, ND };
static const char *const dd_name[ND] = { "Blt", "Flip", "GetDC", "Lock", "ReleaseDC", "Unlock", "UpdateOverlay" };
static const int dd_slot[ND] = { 4, 7, 12, 19, 20, 26, 27 };

/* Everything reset each report interval; snapshotted under g_cs */
typedef struct {
    Acc draw[NKIND][MAX_MODS + 1];
    struct { DWORD n, full; } inval[MAX_MODS + 1];
    DWORD updatewindow;
    Acc msg[NMSG];
    DWORD input_n, input_delay_sum, input_delay_max, peeks, peeks_empty, dispatches;
    Acc dd[ND], dd_lockspan, dd_dcspan;
    struct { DWORD pkts, frames, bytes, key, err, us, max_us, gap_sum, gap_max, gaps, tid; } dec;
    TypeAcc usb[2][MAX_TYPES];
    DWORD usb_idr, usb_sps, usb_kfreq;
} Stats;
static Stats g_st, g_snap;
static DWORD g_dec_last;
static DWORD g_usb_w, g_usb_h, g_usb_ctrl_logged, g_usb_err;

static void acc(Acc *a, DWORD us, DWORD pix, DWORD w, DWORD h)
{
    a->n++;
    a->us += us;
    if (us > a->max_us)
        a->max_us = us;
    a->kpix += pix / 1000;
    if (w * h >= a->w * a->h) {
        a->w = w;
        a->h = h;
    }
}

static void draw_stat(int kind, DWORD ra, DWORD us, int w, int h)
{
    int m = mod_of(ra);
    if (w < 0) w = -w;
    if (h < 0) h = -h;
    EnterCriticalSection(&g_cs);
    acc(&g_st.draw[kind][m < 0 ? MAX_MODS : m], us, (DWORD)w * (DWORD)h, w, h);
    LeaveCriticalSection(&g_cs);
}

#define RA() ((DWORD)__builtin_return_address(0))
#define TIMED(kind, call, w, h) \
    DWORD ra = RA(), t0 = now_us(), err; \
    call; \
    err = GetLastError(); \
    draw_stat(kind, ra, now_us() - t0, w, h); \
    SetLastError(err)

static BOOL h_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop)
{
    BOOL r;
    TIMED(K_BITBLT, r = o_BitBlt(d, x, y, w, h, s, sx, sy, rop), w, h);
    return r;
}

static BOOL h_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop)
{
    BOOL r;
    TIMED(K_STRETCHBLT, r = o_StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop), w, h);
    return r;
}

static int h_SetDIBitsToDevice(HDC d, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT a, UINT n,
                               const void *bits, const BITMAPINFO *bi, UINT u)
{
    int r;
    TIMED(K_SETDIB, r = o_SetDIBitsToDevice(d, x, y, w, h, sx, sy, a, n, bits, bi, u), (int)w, (int)h);
    return r;
}

static int h_StretchDIBits(HDC d, int x, int y, int w, int h, int sx, int sy, int sw, int sh,
                           const void *bits, const BITMAPINFO *bi, UINT u, DWORD rop)
{
    int r;
    TIMED(K_STRETCHDIB, r = o_StretchDIBits(d, x, y, w, h, sx, sy, sw, sh, bits, bi, u, rop), w, h);
    return r;
}

static BOOL h_TransparentImage(HDC d, int x, int y, int w, int h, HANDLE s, int sx, int sy, int sw, int sh,
                               COLORREF c)
{
    BOOL r;
    TIMED(K_TRANSIMG, r = o_TransparentImage(d, x, y, w, h, s, sx, sy, sw, sh, c), w, h);
    return r;
}

static BOOL h_AlphaBlend(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD bf)
{
    BOOL r;
    TIMED(K_ALPHA, r = o_AlphaBlend(d, x, y, w, h, s, sx, sy, sw, sh, bf), w, h);
    return r;
}

static BOOL h_PatBlt(HDC d, int x, int y, int w, int h, DWORD rop)
{
    BOOL r;
    TIMED(K_PATBLT, r = o_PatBlt(d, x, y, w, h, rop), w, h);
    return r;
}

static int h_DrawTextW(HDC d, LPCWSTR s, int n, RECT *rc, UINT f)
{
    int r;
    TIMED(K_DRAWTEXT, r = o_DrawTextW(d, s, n, rc, f), 0, 0);
    return r;
}

static BOOL h_ExtTextOutW(HDC d, int x, int y, UINT o, const RECT *rc, LPCWSTR s, UINT n, const int *dx)
{
    BOOL r;
    TIMED(K_EXTTEXT, r = o_ExtTextOutW(d, x, y, o, rc, s, n, dx), 0, 0);
    return r;
}

static int g_scr_w, g_scr_h;
static BOOL g_ddhook; /* "ddhook" file: also wrap DirectDraw surface methods */

static BOOL h_InvalidateRect(HWND w, const RECT *rc, BOOL erase)
{
    int m = mod_of(RA());
    BOOL full = !rc || (rc->right - rc->left >= g_scr_w && rc->bottom - rc->top >= g_scr_h);
    EnterCriticalSection(&g_cs);
    g_st.inval[m < 0 ? MAX_MODS : m].n++;
    if (full)
        g_st.inval[m < 0 ? MAX_MODS : m].full++;
    LeaveCriticalSection(&g_cs);
    return o_InvalidateRect(w, rc, erase);
}

static BOOL h_UpdateWindow(HWND w)
{
    InterlockedIncrement((LONG *)&g_st.updatewindow);
    return o_UpdateWindow(w);
}

static struct { DWORD tid, ret_us; int cat; } g_loops[4];

static int msg_cat(UINT id)
{
    return id == WM_PAINT ? M_PAINT : id == WM_TIMER ? M_TIMER
         : (id >= WM_MOUSEFIRST && id <= WM_MOUSELAST) ? M_MOUSE
         : (id >= WM_KEYFIRST && id <= WM_KEYLAST) ? M_KEY : id >= WM_USER ? M_USER : M_OTHER;
}

static int loop_slot(DWORD tid)
{
    int i;
    for (i = 0; i < 4; i++)
        if (g_loops[i].tid == tid)
            return i;
    for (i = 0; i < 4; i++)
        if (!g_loops[i].tid) {
            g_loops[i].tid = tid;
            g_loops[i].cat = -1;
            return i;
        }
    return -1;
}

static void msg_wait_begin(void)
{
    int i = loop_slot(GetCurrentThreadId());
    if (i >= 0 && g_loops[i].cat >= 0) {
        DWORD us = now_us() - g_loops[i].ret_us;
        EnterCriticalSection(&g_cs);
        acc(&g_st.msg[g_loops[i].cat], us, 0, 0, 0);
        LeaveCriticalSection(&g_cs);
        g_loops[i].cat = -1;
    }
}

static void msg_got(const MSG *msg)
{
    int i = loop_slot(GetCurrentThreadId()), cat = msg_cat(msg->message);
    DWORD tick = GetTickCount();

    role("ui (message loop)");
    if (i >= 0) {
        g_loops[i].cat = cat;
        g_loops[i].ret_us = now_us();
    }
    /* MSG.time is stamped when input is posted, so this is queue delay. */
    if ((cat == M_MOUSE || cat == M_KEY) && msg->time && tick - msg->time < 60000) {
        DWORD d = tick - msg->time;
        EnterCriticalSection(&g_cs);
        g_st.input_n++;
        g_st.input_delay_sum += d;
        if (d > g_st.input_delay_max)
            g_st.input_delay_max = d;
        LeaveCriticalSection(&g_cs);
    }
}

static BOOL h_GetMessageW(MSG *msg, HWND w, UINT a, UINT b)
{
    BOOL r;
    msg_wait_begin();
    r = o_GetMessageW(msg, w, a, b);
    if (r > 0)
        msg_got(msg);
    return r;
}

static BOOL h_PeekMessageW(MSG *msg, HWND w, UINT a, UINT b, UINT flags)
{
    BOOL r;
    msg_wait_begin();
    r = o_PeekMessageW(msg, w, a, b, flags);
    InterlockedIncrement((LONG *)&g_st.peeks);
    if (!r)
        InterlockedIncrement((LONG *)&g_st.peeks_empty);
    else if (flags & PM_REMOVE)
        msg_got(msg);
    return r;
}

static LRESULT h_DispatchMessageW(const MSG *msg)
{
    InterlockedIncrement((LONG *)&g_st.dispatches);
    return o_DispatchMessageW(msg);
}

static UINT h_SetTimer(HWND w, UINT id, UINT ms, TIMERPROC fn)
{
    char a[64], b[64];
    UINT r = o_SetTimer(w, id, ms, fn);
    static int logged;
    if (logged++ < 200)
        logf_("SetTimer id=%u every %u ms proc=%s from %s", id, ms, fn ? addr_str((DWORD)fn, a) : "-",
              addr_str(RA(), b));
    return r;
}

static void log_prio(const char *fn, HANDLE h, int p, DWORD ra)
{
    char a[64];
    static int logged;
    if (logged++ < 200)
        logf_("%s(%s, %d) from %s by tid=%08lx", fn,
              h == GetCurrentThread() ? "self" : "other", p, addr_str(ra, a), GetCurrentThreadId());
}

static BOOL h_SetThreadPriority(HANDLE h, int p)
{
    log_prio("SetThreadPriority", h, p, RA());
    return o_SetThreadPriority(h, p);
}

static BOOL h_CeSetThreadPriority(HANDLE h, int p)
{
    log_prio("CeSetThreadPriority", h, p, RA());
    return o_CeSetThreadPriority(h, p);
}

static HANDLE h_CreateThread(LPSECURITY_ATTRIBUTES sa, DWORD stack, LPTHREAD_START_ROUTINE fn, LPVOID arg,
                             DWORD flags, LPDWORD tid)
{
    char a[64], b[64];
    DWORD id = 0;
    DWORD ra = RA();
    HANDLE h = o_CreateThread(sa, stack, fn, arg, flags, tid ? tid : &id);
    logf_("thread created tid=%08lx start=%s arg=%08lx from %s", tid ? *tid : id, addr_str((DWORD)fn, a),
          (DWORD)arg, addr_str(ra, b));
    return h;
}

static void loaded(const WCHAR *name, HMODULE h, DWORD ra)
{
    char a[64];
    logf_("LoadLibrary %ls -> %08lx (from %s)%s", name ? name : L"(null)", (DWORD)h, addr_str(ra, a),
          h ? "" : " FAILED");
    if (h)
        take_module(h);
}

static HMODULE h_LoadLibraryW(LPCWSTR n)
{
    DWORD ra = RA();
    HMODULE h = o_LoadLibraryW(n);
    DWORD err = GetLastError();
    loaded(n, h, ra);
    SetLastError(err);
    return h;
}

static HMODULE h_LoadLibraryExW(LPCWSTR n, HANDLE f, DWORD fl)
{
    DWORD ra = RA();
    HMODULE h = o_LoadLibraryExW(n, f, fl);
    DWORD err = GetLastError();
    loaded(n, h, ra);
    SetLastError(err);
    return h;
}

static BOOL h_ShowWindow(HWND w, int cmd)
{
    char a[64];
    static int logged;
    if (logged++ < 100)
        logf_("ShowWindow(%08lx, %d) from %s", (DWORD)w, cmd, addr_str(RA(), a));
    return o_ShowWindow(w, cmd);
}

#define VT_COPY 96
typedef HRESULT (*t_dd6)(void *, void *, void *, void *, void *, void *);
typedef HRESULT (*t_DirectDrawCreate)(void *, void **, void *);
static t_DirectDrawCreate o_DirectDrawCreate;
static void **g_dd_vt_orig, *g_dd_vt[VT_COPY];
static t_dd6 o_CreateSurface;
static void **g_sv_orig[4], *g_sv_copy[4][VT_COPY];
static int g_nsv;
static struct { void *surf; DWORD t; int kind; } g_spans[16];
static int g_surf_logged;

static void span_begin(void *s, int kind)
{
    int i, free_i = -1;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < 16; i++) {
        if (g_spans[i].surf == s && g_spans[i].kind == kind)
            break;
        if (!g_spans[i].surf && free_i < 0)
            free_i = i;
    }
    if (i == 16)
        i = free_i;
    if (i >= 0) {
        g_spans[i].surf = s;
        g_spans[i].kind = kind;
        g_spans[i].t = now_us();
    }
    LeaveCriticalSection(&g_cs);
}

static void span_end(void *s, int kind, Acc *a)
{
    int i;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < 16; i++)
        if (g_spans[i].surf == s && g_spans[i].kind == kind) {
            acc(a, now_us() - g_spans[i].t, 0, 0, 0);
            g_spans[i].surf = NULL;
            break;
        }
    LeaveCriticalSection(&g_cs);
}

static void log_desc(const char *what, const DWORD *d)
{
    if (!d || IsBadReadPtr(d, 108) || d[0] != 108)
        return;
    logf_("%s: flags %08lx %lux%lu pitch %ld caps %08lx pf flags %08lx fourcc %08lx bpp %lu masks %08lx/%08lx/%08lx",
          what, d[1], d[3], d[2], (long)d[4], d[25], d[18], d[19], d[20], d[21], d[22], d[23]);
}

#define DDW(i, body) \
    static HRESULT dd_##i(void *s, void *a, void *b, void *c, void *d, void *e) \
    { \
        int k = 0; \
        DWORD t0 = now_us(); \
        HRESULT r; \
        while (k < g_nsv && *(void ***)s != g_sv_copy[k]) k++; \
        if (k == g_nsv) k = 0; \
        r = ((t_dd6)g_sv_orig[k][dd_slot[i]])(s, a, b, c, d, e); \
        { DWORD us = now_us() - t0; EnterCriticalSection(&g_cs); acc(&g_st.dd[i], us, 0, 0, 0); LeaveCriticalSection(&g_cs); } \
        body; \
        return r; \
    }
DDW(D_BLT, (void)0)
DDW(D_FLIP, (void)0)
DDW(D_GETDC, if (!r) span_begin(s, 0))
DDW(D_LOCK, if (!r) { span_begin(s, 1); if (g_surf_logged < 8) { g_surf_logged++; log_desc("surface Lock", (DWORD *)b); } })
DDW(D_RELDC, span_end(s, 0, &g_st.dd_dcspan))
DDW(D_UNLOCK, span_end(s, 1, &g_st.dd_lockspan))
DDW(D_OVERLAY, (void)0)
static void *const dd_wrap[ND] = { dd_D_BLT, dd_D_FLIP, dd_D_GETDC, dd_D_LOCK, dd_D_RELDC, dd_D_UNLOCK, dd_D_OVERLAY };

static void wrap_surface(void *surf)
{
    void **vt = *(void ***)surf;
    int k, i;

    EnterCriticalSection(&g_cs);
    for (k = 0; k < g_nsv; k++)
        if (g_sv_orig[k] == vt || g_sv_copy[k] == vt)
            break;
    if (k == g_nsv) {
        if (g_nsv == 4 || IsBadReadPtr(vt, VT_COPY * 4)) {
            LeaveCriticalSection(&g_cs);
            return;
        }
        g_sv_orig[k] = vt;
        memcpy(g_sv_copy[k], vt, sizeof(g_sv_copy[k]));
        for (i = 0; i < ND; i++)
            g_sv_copy[k][dd_slot[i]] = dd_wrap[i];
        g_nsv++;
    }
    if (*(void ***)surf == g_sv_orig[k])
        *(void ***)surf = g_sv_copy[k];
    LeaveCriticalSection(&g_cs);
}

static HRESULT h_CreateSurface(void *dd, void *desc, void *out_surf, void *outer, void *x, void *y)
{
    char a[64];
    HRESULT r = o_CreateSurface(dd, desc, out_surf, outer, x, y);
    logf_("DirectDraw CreateSurface -> %08lx from %s", (DWORD)r, addr_str(RA(), a));
    log_desc("  requested", (DWORD *)desc);
    if (!r && out_surf && *(void **)out_surf)
        if (g_ddhook)
            wrap_surface(*(void **)out_surf);
    return r;
}

static HRESULT h_DirectDrawCreate(void *guid, void **out, void *outer)
{
    HRESULT r = o_DirectDrawCreate(guid, out, outer);
    logf_("DirectDrawCreate -> %08lx", (DWORD)r);
    if (!r && out && *out) {
        void **vt = *(void ***)*out;
        if (!g_dd_vt_orig && !IsBadReadPtr(vt, VT_COPY * 4)) {
            g_dd_vt_orig = vt;
            memcpy(g_dd_vt, vt, sizeof(g_dd_vt));
            o_CreateSurface = (t_dd6)vt[5];
            g_dd_vt[5] = (void *)h_CreateSurface;
        }
        if (g_dd_vt_orig == vt)
            *(void ***)*out = g_dd_vt;
    }
    return r;
}

static FARPROC proc_result(HMODULE m, const char *name, FARPROC p, DWORD ra)
{
    WCHAR path[MAX_PATH];
    char a[64];
    static int logged;
    const WCHAR *base = L"?";

    if (GetModuleFileNameW(m, path, MAX_PATH)) {
        base = wcsrchr(path, L'\\');
        base = base ? base + 1 : path;
    }
    if (logged++ < 300)
        logf_("GetProcAddress %ls!%s -> %s (from %s)", base, name, p ? "ok" : "NULL", addr_str(ra, a));
    if (p && strcmp(name, "DirectDrawCreate") == 0) {
        o_DirectDrawCreate = (t_DirectDrawCreate)p;
        return (FARPROC)h_DirectDrawCreate;
    }
    return p;
}

static FARPROC h_GetProcAddressW(HMODULE m, LPCWSTR name)
{
    char n[80];
    DWORD ra = RA();
    FARPROC p = o_GetProcAddressW(m, name);
    if ((DWORD)name < 0x10000)
        sprintf(n, "#%lu", (DWORD)name);
    else
        WideCharToMultiByte(CP_ACP, 0, name, -1, n, sizeof(n) - 1, NULL, NULL), n[sizeof(n) - 1] = 0;
    return proc_result(m, n, p, ra);
}

static FARPROC h_GetProcAddressA(HMODULE m, LPCSTR name)
{
    char n[80];
    DWORD ra = RA();
    FARPROC p = o_GetProcAddressA(m, name);
    if ((DWORD)name < 0x10000)
        sprintf(n, "#%lu", (DWORD)name);
    else
        _snprintf(n, sizeof(n) - 1, "%s", name), n[sizeof(n) - 1] = 0;
    return proc_result(m, n, p, ra);
}

__declspec(dllexport) void akd_decode(DWORD us, DWORD bytes, int got, int key, int ret, const char *stream)
{
    DWORD t = now_us();
    role("video decode");
    if (stream)
        logf_("stream: %s", stream);
    EnterCriticalSection(&g_cs);
    if (g_dec_last) {
        DWORD gap = t - us - g_dec_last;
        g_st.dec.gap_sum += gap;
        g_st.dec.gaps++;
        if (gap > g_st.dec.gap_max)
            g_st.dec.gap_max = gap;
    }
    g_dec_last = t;
    g_st.dec.pkts++;
    g_st.dec.bytes += bytes;
    if (got)
        g_st.dec.frames++;
    if (key)
        g_st.dec.key++;
    if (ret < 0)
        g_st.dec.err++;
    g_st.dec.us += us;
    if (us > g_st.dec.max_us)
        g_st.dec.max_us = us;
    g_st.dec.tid = GetCurrentThreadId();
    LeaveCriticalSection(&g_cs);
}

static const char *msg_type_name(DWORD t)
{
    switch (t) {
    case 1: return "Open";
    case 2: return "Plugged";
    case 3: return "Phase";
    case 4: return "Unplugged";
    case 5: return "Touch";
    case 6: return "Video";
    case 7: return "Audio";
    case 8: return "Command";
    case 9: return "LogoType";
    case 0x0A: return "BluetoothAddress";
    case 0x0C: return "BluetoothPIN";
    case 0x0D: return "BluetoothDeviceName";
    case 0x0E: return "WifiDeviceName";
    case 0x0F: return "DisconnectPhone";
    case 0x12: return "BluetoothPairedList";
    case 0x14: return "ManufacturerInfo";
    case 0x15: return "CloseDongle";
    case 0x17: return "MultiTouch";
    case 0x18: return "HiCarLink";
    case 0x19: return "BoxSettings";
    case 0x2A: return "MediaData";
    case 0x99: return "SendFile";
    case 0xAA: return "HeartBeat";
    case 0xCC: return "SoftwareVersion";
    default: return "?";
    }
}

static void usb_log_msg(int dir, DWORD type, DWORD len, const BYTE *p, DWORD avail)
{
    char hex[400], asc[140];
    DWORD i, n = avail < 128 ? avail : 128;
    int printable = avail > 0;

    for (i = 0; i < n; i++) {
        sprintf(hex + i * 3, "%02x ", p[i]);
        asc[i] = p[i] >= 32 && p[i] < 127 ? (char)p[i] : '.';
    }
    hex[n * 3] = 0;
    asc[n] = 0;
    for (i = 0; i < avail; i++)
        if (p[i] && (p[i] < 32 || p[i] >= 127) && p[i] != '\n' && p[i] != '\r' && p[i] != '\t')
            printable = 0;
    if (printable && avail > 16) {
        char t[700];
        n = avail < 600 ? avail : 600;
        memcpy(t, p, n);
        t[n] = 0;
        for (i = 0; i < n; i++)
            if (t[i] == '\n' || t[i] == '\r')
                t[i] = ' ';
        logf_("usb %s %s(%lu) len %lu: \"%s\"", dir ? "tx" : "rx", msg_type_name(type), type, len, t);
    } else if (type == 8 && avail >= 4) {
        DWORD v = p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
        logf_("usb %s Command %lu%s", dir ? "tx" : "rx", v, v == 12 ? " (request keyframe)" : "");
    } else {
        logf_("usb %s %s(%lu) len %lu: %s| %s", dir ? "tx" : "rx", msg_type_name(type), type, len, hex, asc);
    }
}

__declspec(dllexport) void akd_usb(int dir, DWORD type, DWORD len, const BYTE *p, DWORD avail)
{
    TypeAcc *t;
    int i;

    role(dir ? "usb tx" : "usb rx");
    EnterCriticalSection(&g_cs);
    for (i = 0; i < MAX_TYPES && g_st.usb[dir][i].n && g_st.usb[dir][i].type != type; i++)
        ;
    if (i < MAX_TYPES) {
        t = &g_st.usb[dir][i];
        t->type = type;
        t->n++;
        t->bytes += len;
        if (len > t->max)
            t->max = len;
    }
    if (!dir && type == 6 && avail >= 24) {
        /* Video payload: width, height, flags, length, unknown, then H.264 */
        DWORD w = p[0] | p[1] << 8 | p[2] << 16, h = p[4] | p[5] << 8 | p[6] << 16, k;
        if (w != g_usb_w || h != g_usb_h) {
            g_usb_w = w;
            g_usb_h = h;
            LeaveCriticalSection(&g_cs);
            logf_("usb rx video size %lux%lu flags %02x%02x%02x%02x", w, h, p[11], p[10], p[9], p[8]);
            EnterCriticalSection(&g_cs);
        }
        for (k = 20; k + 4 < avail; k++)
            if (p[k] == 0 && p[k + 1] == 0 && p[k + 2] == 1) {
                int nal = p[k + 3] & 0x1F;
                if (nal == 5)
                    g_st.usb_idr++;
                else if (nal == 7)
                    g_st.usb_sps++;
                if (nal != 7 && nal != 8 && nal != 6 && nal != 9)
                    break;
                k += 3;
            }
    }
    if (dir && type == 8 && avail >= 4 && (p[0] | p[1] << 8) == 12)
        g_st.usb_kfreq++;
    LeaveCriticalSection(&g_cs);
    /* Everything except the steady streams is logged in full. The phone's
       once-a-second play position only now and then */
    if (!dir && type == 0x2A && len < 64 && avail >= 4 && p[0] == 1 && !p[1] && !p[2] && !p[3]) {
        static DWORD pos_n;
        if (++pos_n > 5 && pos_n % 60)
            return;
    }
    if (type != 6 && !(type == 7 && len > 16) && type != 0xAA && !(dir && (type == 5 || type == 0x17)) && g_usb_ctrl_logged < 2000) {
        g_usb_ctrl_logged++;
        usb_log_msg(dir, type, len, p, avail);
    }
}

__declspec(dllexport) void akd_usb_event(const char *what, int ret, DWORD us)
{
    InterlockedIncrement((LONG *)&g_usb_err);
    if (g_usb_err < 300)
        logf_("usb %s -> %d (%lu ms)", what, ret, us / 1000);
}

static void ms3(char *b, DWORD us)
{
    sprintf(b, "%lu.%lu", us / 1000, (us % 1000) / 100);
}

static void report(DWORD interval_ms)
{
    char a[16], b[16], c[16], d[16];
    Line l;
    int i, k;
    SYSTEMTIME st;

    GetLocalTime(&st);
    EnterCriticalSection(&g_cs);
    g_snap = g_st;
    memset(&g_st, 0, sizeof(g_st));
    LeaveCriticalSection(&g_cs);
    logf_("--- %02u:%02u:%02u (%lu ms)", st.wHour, st.wMinute, st.wSecond, interval_ms);

    if (g_snap.dec.pkts) {
        ms3(a, g_snap.dec.us / g_snap.dec.pkts);
        ms3(b, g_snap.dec.max_us);
        ms3(c, g_snap.dec.gaps ? g_snap.dec.gap_sum / g_snap.dec.gaps : 0);
        ms3(d, g_snap.dec.gap_max);
        logf_("video decode: %lu pkts, %lu frames = %lu.%lu fps, %lu KB/s | decode avg %s ms max %s ms, busy %lu%% | "
              "time between calls avg %s ms max %s ms | key %lu err %lu | tid %08lx",
              g_snap.dec.pkts, g_snap.dec.frames, g_snap.dec.frames * 1000 / interval_ms, g_snap.dec.frames * 10000 / interval_ms % 10,
              g_snap.dec.bytes / interval_ms, a, b, g_snap.dec.us / 10 / interval_ms, c, d, g_snap.dec.key, g_snap.dec.err, g_snap.dec.tid);
    }

    for (k = 0; k < 2; k++) {
        line_start(&l, k ? "usb tx:" : "usb rx:");
        for (i = 0; i < MAX_TYPES && g_snap.usb[k][i].n; i++) {
            TypeAcc *t = &g_snap.usb[k][i];
            line_add(&l, " %s %lu (%lu.%lu/s %lu KB/s max %lu B)", msg_type_name(t->type), t->n, t->n * 1000 / interval_ms,
                     t->n * 10000 / interval_ms % 10, t->bytes / interval_ms, t->max);
        }
        if (!k && (g_snap.usb_idr || g_snap.usb_sps))
            line_add(&l, " | IDR %lu SPS %lu", g_snap.usb_idr, g_snap.usb_sps);
        if (k && g_snap.usb_kfreq)
            line_add(&l, " | keyframe requests %lu", g_snap.usb_kfreq);
        line_end(&l);
    }

    line_start(&l, "draw:");
    for (k = 0; k < NKIND; k++)
        for (i = 0; i <= MAX_MODS; i++) {
            Acc *x = &g_snap.draw[k][i];
            if (!x->n)
                continue;
            ms3(a, x->us / x->n);
            ms3(b, x->max_us);
            line_add(&l, " %s@%s %lu (avg %s max %s ms, %lu Mpix/s, largest %lux%lu, busy %lu%%)", kind_name[k],
                     i == MAX_MODS ? "?" : g_mods[i].name, x->n, a, b, x->kpix / interval_ms, x->w, x->h,
                     x->us / 10 / interval_ms);
        }
    line_end(&l);

    line_start(&l, "ddraw:");
    for (k = 0; k < ND; k++)
        if (g_snap.dd[k].n) {
            ms3(a, g_snap.dd[k].us / g_snap.dd[k].n);
            ms3(b, g_snap.dd[k].max_us);
            line_add(&l, " %s %lu (avg %s max %s ms)", dd_name[k], g_snap.dd[k].n, a, b);
        }
    if (g_snap.dd_dcspan.n) {
        ms3(a, g_snap.dd_dcspan.us / g_snap.dd_dcspan.n);
        ms3(b, g_snap.dd_dcspan.max_us);
        line_add(&l, " | GetDC..ReleaseDC held avg %s max %s ms", a, b);
    }
    if (g_snap.dd_lockspan.n) {
        ms3(a, g_snap.dd_lockspan.us / g_snap.dd_lockspan.n);
        ms3(b, g_snap.dd_lockspan.max_us);
        line_add(&l, " | Lock..Unlock held avg %s max %s ms", a, b);
    }
    line_end(&l);

    line_start(&l, "ui:");
    {
        DWORD busy = 0;
        for (k = 0; k < NMSG; k++)
            if (g_snap.msg[k].n) {
                ms3(a, g_snap.msg[k].us / g_snap.msg[k].n);
                ms3(b, g_snap.msg[k].max_us);
                line_add(&l, " %s %lu (avg %s max %s ms)", msg_name[k], g_snap.msg[k].n, a, b);
                busy += g_snap.msg[k].us;
            }
        if (busy)
            line_add(&l, " | handling busy %lu%%", busy / 10 / interval_ms);
        if (g_snap.peeks)
            line_add(&l, " | PeekMessage calls %lu (%lu empty)", g_snap.peeks, g_snap.peeks_empty);
        if (g_snap.dispatches)
            line_add(&l, " | DispatchMessage %lu", g_snap.dispatches);
        if (g_snap.input_n)
            line_add(&l, " | input queue delay avg %lu max %lu ms", g_snap.input_delay_sum / g_snap.input_n, g_snap.input_delay_max);
    }
    for (i = 0; i <= MAX_MODS; i++)
        if (g_snap.inval[i].n)
            line_add(&l, " | InvalidateRect@%s %lu (full-screen %lu)", i == MAX_MODS ? "?" : g_mods[i].name,
                     g_snap.inval[i].n, g_snap.inval[i].full);
    if (g_snap.updatewindow)
        line_add(&l, " | UpdateWindow %lu", g_snap.updatewindow);
    line_end(&l);

}

static void hook_all(void);

static DWORD WINAPI reporter(LPVOID arg)
{
    DWORD last = GetTickCount();
    unsigned h;
    (void)arg;

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    hook_all();
    for (h = 0; h < NHOOKS; h++)
        logf_("hook %ls: %s at %08lx, %d slots", g_hooks[h].name, *g_hooks[h].orig ? "resolved" : "MISSING",
              (DWORD)*g_hooks[h].orig, g_hooks[h].slots);
    for (;;) {
        DWORD now;
        Sleep(REPORT_MS);
        now = GetTickCount();
        report(now - last ? now - last : 1);
        last = now;
    }
    return 0;
}

/* Runs on the reporter thread once the loader is done */
static void hook_all(void)
{
    WCHAR exe[MAX_PATH];
    DWORD base;
    int m;

    GetModuleFileNameW(NULL, exe, MAX_PATH);
    base = file_image_base(exe);
    logf_("akdiag in %ls, qpc %lu Hz, screen %dx%d, exe image base %08lx, ddhook %d", g_appdir, (DWORD)g_qpf.QuadPart,
          g_scr_w, g_scr_h, base, g_ddhook);
    /* CE6 loads every exe at its preferred base (one process per address space) */
    if (base && (m = add_module(base, 0, exe)) >= 0)
        patch_module(m);
    sweep_modules(TRUE);
    sweep_folder();
}

static void init(HMODULE self)
{
    HMODULE core = GetModuleHandleW(L"coredll.dll");
    WCHAR *p;
    unsigned i;
    HANDLE th;

    g_self = self;
    InitializeCriticalSection(&g_cs);
    QueryPerformanceFrequency(&g_qpf);
    g_scr_w = GetSystemMetrics(SM_CXSCREEN);
    g_scr_h = GetSystemMetrics(SM_CYSCREEN);
    g_ddhook = akt_has(self, L"ddhook");
    GetModuleFileNameW(NULL, g_appdir, MAX_PATH);
    if ((p = wcsrchr(g_appdir, L'\\')) != NULL)
        *p = 0;
    for (i = 0; i < NHOOKS; i++)
        *g_hooks[i].orig = (void *)GetProcAddressW(core, g_hooks[i].name);

    th = CreateThread(NULL, 0, reporter, NULL, 0, NULL);
    if (th)
        CloseHandle(th);
}

BOOL WINAPI DllMain(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        init((HMODULE)inst);
    return TRUE;
}
