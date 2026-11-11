/*
 * Dirty nasty hack that stubs out AutoKit's built-in audio handling
 * so we can do it ourselves but better.
 */
#include <windows.h>
#include <stdio.h>
#include "akt_files.h"

typedef void (CALLBACK *t_wavecb)(HWAVEOUT, UINT, DWORD, DWORD, DWORD);
typedef MMRESULT (*t_wo_hdr)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (*t_wo_h)(HWAVEOUT);

#define NULL_DEVS 4

void akb_say(const char *fmt, ...);
void akb_audio_init(void);
void akb_audio_report(void);

static FARPROC o_open, o_prepare, o_unprepare, o_write, o_close;
static UINT g_wavedev = 7;

/* The routed wave device phone audio plays on */
UINT akb_wavedev(void)
{
    return g_wavedev;
}

typedef struct {
    BOOL used;
    DWORD type;     /* CALLBACK_* */
    DWORD cb, inst;
} NullDev;
static NullDev g_null[NULL_DEVS];
static LONG g_writes;

#define NQ 64
static struct {
    NullDev *d;
    UINT msg;
    DWORD p1;
} g_q[NQ];
static int g_qr, g_qw;
static CRITICAL_SECTION g_qcs;
static HANDLE g_qev;

static void notify(NullDev *d, UINT msg, DWORD p1)
{
    if (d->type != CALLBACK_FUNCTION && d->type != CALLBACK_EVENT)
        return;
    EnterCriticalSection(&g_qcs);
    if ((g_qw + 1) % NQ != g_qr) {
        g_q[g_qw].d = d;
        g_q[g_qw].msg = msg;
        g_q[g_qw].p1 = p1;
        g_qw = (g_qw + 1) % NQ;
    }
    LeaveCriticalSection(&g_qcs);
    SetEvent(g_qev);
}

static DWORD WINAPI notifier(LPVOID arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_qev, INFINITE);
        for (;;) {
            NullDev *d;
            UINT msg;
            DWORD p1;
            EnterCriticalSection(&g_qcs);
            if (g_qr == g_qw) {
                LeaveCriticalSection(&g_qcs);
                break;
            }
            d = g_q[g_qr].d;
            msg = g_q[g_qr].msg;
            p1 = g_q[g_qr].p1;
            g_qr = (g_qr + 1) % NQ;
            LeaveCriticalSection(&g_qcs);
            if (d->type == CALLBACK_EVENT)
                SetEvent((HANDLE)d->cb);
            else if (d->cb)
                ((t_wavecb)d->cb)((HWAVEOUT)d, msg, d->inst, p1, 0);
        }
    }
    return 0;
}

static NullDev *null_of(HWAVEOUT h)
{
    NullDev *d = (NullDev *)h;
    return d >= g_null && d < g_null + NULL_DEVS && d->used ? d : NULL;
}

static MMRESULT h_open(HWAVEOUT *h, UINT dev, const WAVEFORMATEX *f, DWORD cb, DWORD inst, DWORD flags)
{
    int i;
    (void)dev; (void)f;
    if (flags & WAVE_FORMAT_QUERY)
        return MMSYSERR_NOERROR;
    for (i = 0; i < NULL_DEVS && g_null[i].used; i++)
        ;
    if (i == NULL_DEVS || !h)
        return MMSYSERR_ALLOCATED;
    g_null[i].used = TRUE;
    g_null[i].type = flags & CALLBACK_TYPEMASK;
    g_null[i].cb = cb;
    g_null[i].inst = inst;
    *h = (HWAVEOUT)&g_null[i];
    notify(&g_null[i], WOM_OPEN, 0);
    akb_say("audio: AutoKit opened a fake waveOut device");
    return MMSYSERR_NOERROR;
}

static MMRESULT h_prepare(HWAVEOUT h, LPWAVEHDR hdr, UINT n)
{
    if (!null_of(h))
        return ((t_wo_hdr)o_prepare)(h, hdr, n); /* opened before we patched */
    if (!hdr)
        return MMSYSERR_INVALPARAM;
    hdr->dwFlags |= WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

static MMRESULT h_unprepare(HWAVEOUT h, LPWAVEHDR hdr, UINT n)
{
    if (!null_of(h))
        return ((t_wo_hdr)o_unprepare)(h, hdr, n);
    if (!hdr)
        return MMSYSERR_INVALPARAM;
    if (hdr->dwFlags & WHDR_INQUEUE)
        return WAVERR_STILLPLAYING;
    hdr->dwFlags &= ~WHDR_PREPARED;
    return MMSYSERR_NOERROR;
}

static MMRESULT h_write(HWAVEOUT h, LPWAVEHDR hdr, UINT n)
{
    NullDev *d = null_of(h);
    if (!d)
        return ((t_wo_hdr)o_write)(h, hdr, n);
    if (!hdr)
        return MMSYSERR_INVALPARAM;
    if (!(hdr->dwFlags & WHDR_PREPARED))
        return WAVERR_UNPREPARED;
    InterlockedIncrement(&g_writes); /* not expected: AutoKit gets no audio */
    hdr->dwFlags = (hdr->dwFlags & ~WHDR_INQUEUE) | WHDR_DONE;
    notify(d, WOM_DONE, (DWORD)hdr);
    return MMSYSERR_NOERROR;
}

static MMRESULT h_close(HWAVEOUT h)
{
    NullDev *d = null_of(h);
    if (!d)
        return ((t_wo_h)o_close)(h);
    notify(d, WOM_CLOSE, 0);
    d->used = FALSE; /* the slot's callback data stays until it is reused */
    return MMSYSERR_NOERROR;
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

static DWORD hook_for(DWORD slot)
{
    if (slot == (DWORD)o_open)
        return (DWORD)h_open;
    if (slot == (DWORD)o_prepare)
        return (DWORD)h_prepare;
    if (slot == (DWORD)o_unprepare)
        return (DWORD)h_unprepare;
    if (slot == (DWORD)o_write)
        return (DWORD)h_write;
    if (slot == (DWORD)o_close)
        return (DWORD)h_close;
    return 0;
}

static DWORD g_patched[64];
static int g_npatched;

static void patch_file(const WCHAR *path, HMODULE h, DWORD base)
{
    IMAGE_NT_HEADERS *nt;
    IMAGE_IMPORT_DESCRIPTOR *imp;
    DWORD size = 0, off;
    BYTE *f = read_file(path, &size);
    int i, n = 0;

    if (!f || !(nt = file_nt(f, size)))
        goto out;
    if (!base) {
        IMAGE_EXPORT_DIRECTORY *ed;
        DWORD eo = rva_off(nt, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress, size);
        DWORD no, fo, oo, nm;
        WCHAR wname[128];
        FARPROC p;
        if (!eo)
            goto out;
        ed = (IMAGE_EXPORT_DIRECTORY *)(f + eo);
        no = rva_off(nt, ed->AddressOfNames, size);
        fo = rva_off(nt, ed->AddressOfFunctions, size);
        oo = rva_off(nt, ed->AddressOfNameOrdinals, size);
        if (!ed->NumberOfNames || !no || !fo || !oo || !(nm = rva_off(nt, *(DWORD *)(f + no), size)))
            goto out;
        MultiByteToWideChar(CP_ACP, 0, (char *)f + nm, -1, wname, 127);
        wname[127] = 0;
        if (!(p = GetProcAddressW(h, wname)))
            goto out;
        base = (DWORD)p - ((DWORD *)(f + fo))[((WORD *)(f + oo))[0]];
    }
    for (i = 0; i < g_npatched; i++)
        if (g_patched[i] == base)
            goto out;
    if (g_npatched < 64)
        g_patched[g_npatched++] = base;
    off = rva_off(nt, nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress, size);
    for (imp = (IMAGE_IMPORT_DESCRIPTOR *)(f + off); off && (BYTE *)(imp + 1) <= f + size && imp->Name; imp++) {
        DWORD noff = rva_off(nt, imp->Name, size), *slot;
        if (!noff || _strnicmp((char *)f + noff, "coredll", 7) != 0)
            continue;
        slot = (DWORD *)(base + imp->FirstThunk);
        if (IsBadReadPtr(slot, 4))
            continue;
        for (; *slot; slot++) {
            DWORD to = hook_for(*slot);
            if (to) {
                DWORD old;
                VirtualProtect(slot, 4, PAGE_READWRITE, &old);
                *slot = to;
                VirtualProtect(slot, 4, old, &old);
                n++;
            }
        }
    }
    if (n) {
        const WCHAR *b = wcsrchr(path, L'\\');
        akb_say("audio: AutoKit's waveOut disabled in %ls (%d imports)", b ? b + 1 : path, n);
    }
out:
    free(f);
}

/* Loaded modules already looked at */
#define MAX_SEEN 160
static HMODULE g_seen[MAX_SEEN];
static int g_nseen;

static void sweep(const WCHAR *dir)
{
    WCHAR pat[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE f;

    _snwprintf(pat, MAX_PATH, L"%s\\*.dll", dir);
    if ((f = FindFirstFileW(pat, &fd)) == INVALID_HANDLE_VALUE)
        return;
    do {
        HMODULE h = GetModuleHandleW(fd.cFileName);
        int i;
        /* Not our own DLLs (and never system DLLs, which other processes share). */
        if (!h || !_wcsicmp(fd.cFileName, L"akboost.dll") || !_wcsicmp(fd.cFileName, L"akdiag.dll"))
            continue;
        for (i = 0; i < g_nseen && g_seen[i] != h; i++)
            ;
        if (i < g_nseen)
            continue;
        if (g_nseen < MAX_SEEN)
            g_seen[g_nseen++] = h;
        _snwprintf(path, MAX_PATH, L"%s\\%s", dir, fd.cFileName);
        patch_file(path, h, 0);
    } while (FindNextFileW(f, &fd));
    FindClose(f);
}

static DWORD WINAPI wavehook_thread(LPVOID arg)
{
    WCHAR exe[MAX_PATH], dir[MAX_PATH], *p;
    DWORD size;
    BYTE *f;
    IMAGE_NT_HEADERS *nt;
    int i;

    (void)arg;
    Sleep(2000);
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    wcscpy(dir, exe);
    if ((p = wcsrchr(dir, L'\\')) != NULL)
        *p = 0;
    if ((f = read_file(exe, &size)) != NULL) {
        if ((nt = file_nt(f, size)) != NULL)
            patch_file(exe, NULL, nt->OptionalHeader.ImageBase);
        free(f);
    }
    /* DLLs AutoKit loads later */
    for (i = 0; i < 60; i++) {
        sweep(dir);
        Sleep(i < 30 ? 1000 : 10000);
    }
    return 0;
}

/* Every 30 s: our streams */
static DWORD WINAPI audio_report(LPVOID arg)
{
    (void)arg;
    for (;;) {
        LONG w;
        Sleep(30000);
        akb_audio_report();
    }
    return 0;
}

void akb_wavehook_start(HMODULE self)
{
    WCHAR path[MAX_PATH];
    HMODULE c = GetModuleHandleW(L"coredll.dll");
    FILE *f;
    HANDLE h;

    akb_audio_init();
    if (akt_path(self, path, L"wavedev") && (f = _wfopen(path, L"r")) != NULL) {
        unsigned v;
        if (fscanf(f, "%u", &v) == 1)
            g_wavedev = v;
        fclose(f);
    }
    InitializeCriticalSection(&g_qcs);
    g_qev = CreateEventW(NULL, FALSE, FALSE, NULL);
    o_open = GetProcAddressW(c, L"waveOutOpen");
    o_prepare = GetProcAddressW(c, L"waveOutPrepareHeader");
    o_unprepare = GetProcAddressW(c, L"waveOutUnprepareHeader");
    o_write = GetProcAddressW(c, L"waveOutWrite");
    o_close = GetProcAddressW(c, L"waveOutClose");
    if (g_qev && (h = CreateThread(NULL, 0, notifier, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
    if (o_open && (h = CreateThread(NULL, 0, wavehook_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
    if ((h = CreateThread(NULL, 0, audio_report, NULL, 0, NULL)) != NULL)
        CloseHandle(h);
}
