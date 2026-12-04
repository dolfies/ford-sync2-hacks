/*
 * AutoKit pre-launched at SYNC start-up by akpre.exe must
 * connect to the dongle and phone without ever appearing on screen.
 */
#include <windows.h>
#include <stdio.h>

#define BG_EVENT L"AKTurbo/Background"
#define ORD_SHOWWINDOW 266
#define SHOW_GRACE_MS 400

typedef BOOL (*t_show)(HWND, int);

void akb_say(const char *fmt, ...);
DWORD WINAPI GetEventData(HANDLE);

static HANDLE g_bg_ev;
static DWORD g_bg_info; /* akpre's launch() event data */
static t_show g_real_show, g_next_show;
static volatile BOOL g_busy, g_dances_logged;
static volatile LONG g_dances;

BOOL akb_prelaunch_busy(void)
{
    return g_busy;
}

static BOOL background(void)
{
    return g_bg_ev && WaitForSingleObject(g_bg_ev, 0) == WAIT_OBJECT_0;
}

static BOOL ours_toplevel(HWND h)
{
    DWORD pid = 0;
    if (!h || GetParent(h))
        return FALSE;
    GetWindowThreadProcessId(h, &pid);
    return pid == GetCurrentProcessId();
}

static BOOL h_ShowWindow(HWND h, int cmd)
{
    RECT r;
    HWND fg;
    BOOL ret;

    if (cmd == SW_HIDE || !background() || !ours_toplevel(h))
        return g_next_show(h, cmd);
    g_busy = TRUE;
    fg = GetForegroundWindow();
    GetWindowRect(h, &r);
    SetWindowPos(h, NULL, -4000, -4000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ret = g_next_show(h, cmd);
    g_next_show(h, SW_HIDE);
    SetWindowPos(h, NULL, r.left, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (fg && fg != h && IsWindow(fg))
        SetForegroundWindow(fg);
    g_busy = FALSE;
    InterlockedIncrement(&g_dances);
    return ret;
}

static BYTE *read_file(const WCHAR *path, DWORD *size)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    BYTE *buf = NULL;
    DWORD got = 0;
    if (f == INVALID_HANDLE_VALUE)
        return NULL;
    *size = GetFileSize(f, NULL);
    if (*size >= 1024 && *size < 0x2000000 && (buf = malloc(*size)) != NULL &&
        (!ReadFile(f, buf, *size, &got, NULL) || got != *size)) {
        free(buf);
        buf = NULL;
    }
    CloseHandle(f);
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

/* Base of a loaded DLL: address of its first export minus that export's RVA */
static DWORD dll_base(BYTE *f, IMAGE_NT_HEADERS *nt, DWORD size, HMODULE h)
{
    IMAGE_EXPORT_DIRECTORY *ed;
    DWORD eo = rva_off(nt, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress, size);
    DWORD no, fo, oo, nm;
    WCHAR wname[128];
    FARPROC p;
    if (!eo)
        return 0;
    ed = (IMAGE_EXPORT_DIRECTORY *)(f + eo);
    no = rva_off(nt, ed->AddressOfNames, size);
    fo = rva_off(nt, ed->AddressOfFunctions, size);
    oo = rva_off(nt, ed->AddressOfNameOrdinals, size);
    if (!ed->NumberOfNames || !no || !fo || !oo || !(nm = rva_off(nt, *(DWORD *)(f + no), size)))
        return 0;
    MultiByteToWideChar(CP_ACP, 0, (char *)f + nm, -1, wname, 127);
    wname[127] = 0;
    if (!(p = GetProcAddressW(h, wname)))
        return 0;
    return (DWORD)p - ((DWORD *)(f + fo))[((WORD *)(f + oo))[0]];
}

/* Chains the module's ShowWindow import(s) to h_ShowWindow. base 0 = derive
   from h (DLL). Returns slots patched */
static int patch_module(const WCHAR *path, HMODULE h, DWORD base)
{
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *imp;
    DWORD size = 0, off;
    BYTE *f = read_file(path, &size);
    int n = 0;

    if (!f || !(nt = file_nt(f, size)))
        goto out;
    if (!base && !(base = dll_base(f, nt, size, h)))
        goto out;
    off = rva_off(nt, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress, size);
    for (imp = (IMAGE_IMPORT_DESCRIPTOR *)(f + off); off && (BYTE *)(imp + 1) <= f + size && imp->Name; imp++) {
        DWORD noff = rva_off(nt, imp->Name, size), ioff, k;
        if (!noff || _strnicmp((char *)f + noff, "coredll", 7) != 0)
            continue;
        ioff = imp->OriginalFirstThunk ? rva_off(nt, imp->OriginalFirstThunk, size) : 0;
        for (k = 0;; k++) {
            volatile DWORD *slot = (volatile DWORD *)(base + imp->FirstThunk + 4 * k);
            DWORD v, cur, old;
            BOOL match;
            if (IsBadReadPtr((void *)slot, 4) || !(cur = *slot))
                break;
            if (ioff) {
                if (ioff + 4 * k + 4 > size)
                    break;
                v = *(DWORD *)(f + ioff + 4 * k);
                if (!v)
                    break;
                if (v & 0x80000000u) {
                    match = (v & 0xFFFF) == ORD_SHOWWINDOW;
                } else {
                    DWORD po = rva_off(nt, v, size);
                    match = po && !strcmp((char *)f + po + 2, "ShowWindow");
                }
            } else {
                match = cur == (DWORD)g_real_show; /* no name table: by value */
            }
            if (!match || cur == (DWORD)h_ShowWindow)
                continue;
            if (!g_next_show || cur != (DWORD)g_real_show)
                g_next_show = (t_show)cur; /* prefer an existing hook (akdiag) to chain through */
            VirtualProtect((void *)slot, 4, PAGE_READWRITE, &old);
            *slot = (DWORD)h_ShowWindow;
            VirtualProtect((void *)slot, 4, old, &old);
            n++;
        }
    }
out:
    free(f);
    return n;
}

static DWORD WINAPI prelaunch_thread(LPVOID arg)
{
    WCHAR path[MAX_PATH];
    HMODULE ui = NULL;
    DWORD t0 = GetTickCount(), cleared_at = 0;
    int n_exe = 0, n_ui = 0, i;
    BYTE *f;
    DWORD size;
    IMAGE_NT_HEADERS *nt;
    BOOL logged = FALSE;
    (void)arg;

    /* The exe: its ImageBase from the file. */
    GetModuleFileNameW(NULL, path, MAX_PATH);
    if ((f = read_file(path, &size)) != NULL) {
        if ((nt = file_nt(f, size)) != NULL)
            n_exe = patch_module(path, NULL, nt->OptionalHeader.ImageBase);
        free(f);
    }
    /* Uigeardll2 shows the window ~1-2 s in; patch it the moment it's loaded. */
    for (i = 0; i < 10000 && !(ui = GetModuleHandleW(L"Uigeardll2.dll")); i++)
        Sleep(2);
    if (ui && GetModuleFileNameW(ui, path, MAX_PATH))
        n_ui = patch_module(path, ui, 0);

    for (;;) {
        HWND w = FindWindowW(L"AutoPlay", NULL);
        if (!logged && GetTickCount() - t0 > 3500) { /* debug output is lost before ~3 s */
            akb_say("prelaunch: started in the background (ShowWindow chained: exe %d, Uigeardll2 %d slots)", n_exe,
                    n_ui);
            if (g_bg_info & 0x80000000u) {
                static const char *const src[] = {"?", "EVM 31000", "DataManager", "none, assumed"};
                akb_say("prelaunch: akpre launch %lu, %lu ms after SYNC entered Infotainment (mode from %s)",
                        (g_bg_info >> 20) & 15, g_bg_info & 0xFFFFF, src[(g_bg_info >> 24) & 3]);
            }
            logged = TRUE;
        }
        if (background()) {
            RECT r;
            if (w && IsWindowVisible(w) && GetWindowRect(w, &r) && r.left > -1000) {
                /* shown some other way: hide it (raw hide = AutoKit's background state) */
                g_busy = TRUE;
                ShowWindow(w, SW_HIDE);
                g_busy = FALSE;
                akb_say("prelaunch: AutoKit window appeared while in the background; hidden");
            }
            if (!g_dances_logged && g_dances) {
                g_dances_logged = TRUE;
                akb_say("prelaunch: AutoKit's window kept off screen (%ld shows absorbed)", g_dances);
            }
            Sleep(20);
            continue;
        }
        if (!cleared_at) {
            cleared_at = GetTickCount() | 1;
            akb_say("prelaunch: opened; leaving background mode");
        }
        if (w && IsWindowVisible(w))
            break;

        if (GetTickCount() - cleared_at > SHOW_GRACE_MS) {
            if (w) {
                ShowWindow(w, SW_SHOW);
                SetForegroundWindow((HWND)((DWORD)w | 1));
                akb_say("prelaunch: AutoKit didn't show itself within %d ms; shown explicitly", SHOW_GRACE_MS);
            }
            break;
        }
        Sleep(50);
    }
    return 0;
}

void akb_prelaunch_start(void)
{
    HANDLE h;
    g_bg_ev = CreateEventW(NULL, TRUE, FALSE, BG_EVENT);
    if (!g_bg_ev)
        return;
    if (GetLastError() != ERROR_ALREADY_EXISTS || WaitForSingleObject(g_bg_ev, 0) != WAIT_OBJECT_0) {
        /* normal start: nothing to do; the handle stays open so a later akstart/akpre see the same event */
        return;
    }
    g_bg_info = GetEventData(g_bg_ev);
    g_real_show = (t_show)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"ShowWindow");
    g_next_show = g_real_show;
    if (!g_real_show)
        return;
    if ((h = CreateThread(NULL, 0, prelaunch_thread, NULL, 0, NULL)) != NULL) {
        SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
        CloseHandle(h);
    }
}
