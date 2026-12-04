/*
 * On SYNC 2, Desktop.exe (Ford's UI) runs a thread at priority 250, one step
 * above AutoKit's normal-priority video decode thread, and it uses 30-60% of
 * the CPU even while AutoKit is full screen. This is used to deprioritize it
 * so AutoKit runs at a reasonable speed.
 *
 * Loaded into AutoKit by pixel.dll. Twice a second, while an AutoKit window is
 * in the foreground, threads of the listed processes that run in the above-normal
 * application range (248-250) and used at least 3% CPU are moved to 252 (below normal)
 * Their original priorities come back as soon as AutoKit leaves the foreground or exits.
 *
 * Files in the app folder: "noboost" disables it; "boostlist" replaces the
 * process list (one exe name per line).
 */
#include <windows.h>
#include <stdio.h>
#include "akt_files.h"
#include "akt_toolhelp.h"

#define INTERVAL_MS 500
#define MAX_TRACK 128
#define MAX_NAMES 8
#define DEMOTED_PRIO 252
#define MIN_CPU_PCT 3

void akb_say(const char *fmt, ...);
void akb_keys_start(HMODULE self);
void akb_clock_start(HMODULE self);
void akb_clock_hide(void);
void akb_devices_start(HMODULE self);
void akb_devices_hide(void);
void akb_wavehook_start(HMODULE self);
void akb_keys_stop(void);
void akb_keyblock_start(HMODULE self);
void akb_keyblock_stop(void);
void akb_rvc_start(HMODULE self);
void akb_prelaunch_start(void);
BOOL akb_reverse(void);
void akb_keyblock_release(const char *why);

int WINAPI CeGetThreadPriority(HANDLE);
BOOL WINAPI CeSetThreadPriority(HANDLE, int);

typedef HANDLE (*t_OpenThread)(DWORD, BOOL, DWORD);

typedef struct {
    DWORD tid;
    HANDLE h;
    unsigned __int64 cpu;
    int orig;       /* priority to restore; 0 = not demoted */
    DWORD redemoted; /* times the owner raised it again */
    BOOL seen;
    DWORD starved;  /* demoted and got no CPU since this tick (0 = it runs) */
} Track;

static Track g_track[MAX_TRACK];
static int g_ntrack;
static WCHAR g_names[MAX_NAMES][64];
static int g_nnames;
static t_OpenThread g_open_thread;
static volatile BOOL g_stop;
static HANDLE g_thread;

void akb_say(const char *fmt, ...)
{
    char a[400];
    WCHAR w[420];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(a, sizeof(a) - 1, fmt, ap);
    va_end(ap);
    a[sizeof(a) - 1] = 0;
    /* "AKD " lines are picked up by the akdebug logger when it runs */
    _snwprintf(w, 419, L"AKD boost: %hs\r\n", a);
    w[419] = 0;
    OutputDebugStringW(w);
}

static unsigned __int64 cpu_of(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u))
        return 0;
    return ((unsigned __int64)k.dwHighDateTime << 32 | k.dwLowDateTime) +
           ((unsigned __int64)u.dwHighDateTime << 32 | u.dwLowDateTime);
}

static BOOL listed(const WCHAR *exe)
{
    int i;
    for (i = 0; i < g_nnames; i++)
        if (_wcsicmp(exe, g_names[i]) == 0)
            return TRUE;
    return FALSE;
}

static BOOL autokit_in_front(void)
{
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    if (!w || akb_reverse())
        return FALSE;
    GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

static CRITICAL_SECTION g_track_cs;
static BOOL g_track_cs_ok;

static void restore_all(const char *why)
{
    int i;
    for (i = 0; i < g_ntrack; i++)
        if (g_track[i].orig) {
            /* Leave it alone if the owner changed the priority itself */
            if (CeGetThreadPriority(g_track[i].h) == DEMOTED_PRIO)
                CeSetThreadPriority(g_track[i].h, g_track[i].orig);
            akb_say("thread %08lx back to %d (%s)", g_track[i].tid, g_track[i].orig, why);
            g_track[i].orig = 0;
        }
}

static void forget(int i)
{
    if (g_track[i].h)
        CloseHandle(g_track[i].h);
    g_track[i] = g_track[--g_ntrack];
}

static void scan(BOOL front, DWORD span_ms)
{
    static AKT_TOOLHELP th;
    static BOOL th_ok;
    AKT_PROCESSENTRY pe;
    AKT_THREADENTRY te;
    DWORD pids[16];
    int npids = 0, i;
    HANDLE s;
    BOOL more;

    if (!th_ok)
        th_ok = akt_toolhelp(&th) && th.proc_first && th.thread_first;
    if (!th_ok)
        return;
    s = th.snapshot(AKT_TH32CS_SNAPPROCESS | AKT_TH32CS_SNAPTHREAD, 0);
    if (s == INVALID_HANDLE_VALUE)
        return;
    pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    for (more = th.proc_first(s, &pe); more && npids < 16; more = th.proc_next(s, &pe)) {
        if (listed(pe.szExeFile))
            pids[npids++] = pe.th32ProcessID;
        pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    }
    for (i = 0; i < g_ntrack; i++)
        g_track[i].seen = FALSE;
    te.dwSize = sizeof(te) - sizeof(te.spare);
    for (more = th.thread_first(s, &te); more; more = th.thread_next(s, &te)) {
        Track *t = NULL;
        int j, prio;
        unsigned __int64 c;

        for (j = 0; j < npids && pids[j] != te.th32OwnerProcessID; j++)
            ;
        te.dwSize = sizeof(te) - sizeof(te.spare);
        if (j == npids)
            continue;
        for (j = 0; j < g_ntrack; j++)
            if (g_track[j].tid == te.th32ThreadID) {
                t = &g_track[j];
                break;
            }
        if (!t) {
            HANDLE h = g_open_thread ? g_open_thread(THREAD_ALL_ACCESS, FALSE, te.th32ThreadID) : NULL;
            if (!h || g_ntrack == MAX_TRACK) {
                if (h)
                    CloseHandle(h);
                continue;
            }
            t = &g_track[g_ntrack++];
            memset(t, 0, sizeof(*t));
            t->tid = te.th32ThreadID;
            t->h = h;
            t->cpu = cpu_of(h);
            t->seen = TRUE;
            continue;
        }
        t->seen = TRUE;
        c = cpu_of(t->h);
        if (!t->orig || c != t->cpu)
            t->starved = 0;
        else if (!t->starved)
            t->starved = GetTickCount() | 1;
        prio = CeGetThreadPriority(t->h);
        if (front && t->orig && prio != DEMOTED_PRIO && prio >= 248) {
            /* Desktop.exe puts its render thread's priority back by itself;
               keep pushing it down, and restore its latest choice later */
            t->orig = prio;
            if (CeSetThreadPriority(t->h, DEMOTED_PRIO) && (++t->redemoted <= 3 || t->redemoted % 100 == 0))
                akb_say("thread %08lx raised itself to %d again, back to %d (%lu times)", t->tid, prio, DEMOTED_PRIO,
                    t->redemoted);
        } else if (front && !t->orig && prio >= 248 && prio < DEMOTED_PRIO && span_ms &&
            (c - t->cpu) / 100 / span_ms >= MIN_CPU_PCT) {
            if (CeSetThreadPriority(t->h, DEMOTED_PRIO)) {
                t->orig = prio;
                akb_say("thread %08lx (pid %08lx) %d -> %d, was using %lu%% CPU", t->tid, te.th32OwnerProcessID, prio,
                    DEMOTED_PRIO, (DWORD)((c - t->cpu) / 100 / span_ms));
            }
        }
        t->cpu = c;
    }
    akt_th_close(&th, s);
    /* Threads that exited. */
    for (i = 0; i < g_ntrack;)
        if (!g_track[i].seen)
            forget(i);
        else
            i++;
}

/* AutoKit's UI thread reads touches and sends them to the dongle itself,
   but runs at the same priority as video decoding, so a touch could wait a whole 100 ms.
   It is idle almost all the time; put it above decoding */
#define UI_PRIO 249
static void boost_ui_thread(void)
{
    static DWORD done_tid;
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD tid = w ? GetWindowThreadProcessId(w, NULL) : 0;
    HANDLE h;
    int prio;

    if (!tid || tid == done_tid || !g_open_thread || !(h = g_open_thread(THREAD_ALL_ACCESS, FALSE, tid)))
        return;
    prio = CeGetThreadPriority(h);
    if (prio > UI_PRIO && CeSetThreadPriority(h, UI_PRIO))
        akb_say("AutoKit UI thread %08lx %d -> %d (touch latency)", tid, prio, UI_PRIO);
    CloseHandle(h);
    done_tid = tid;
}

/* Desktop.exe reboots SYNC if its HMI thread isn't scheduled for X minutes
   (InternalWDInterval, default 180 s). A demoted thread normally still runs
   whenever AutoKit waits (with the VPU decoding, Desktop's got
   ~12% of the CPU), but if one hasn't run at all for a while it gets its
   own priority back for a moment */
#define STARVED_MS 120000
#define BREATHER_MS 300
static void breather(void)
{
    int i, n = 0;
    for (i = 0; i < g_ntrack; i++)
        if (g_track[i].orig && g_track[i].starved && GetTickCount() - g_track[i].starved >= STARVED_MS &&
            CeSetThreadPriority(g_track[i].h, g_track[i].orig)) {
            akb_say("thread %08lx got no CPU for %lu s: own priority back for a moment", g_track[i].tid,
                    (GetTickCount() - g_track[i].starved) / 1000);
            g_track[i].starved = 0;
            n++;
        }
    if (!n)
        return;
    Sleep(BREATHER_MS);
    for (i = 0; i < g_ntrack; i++)
        if (g_track[i].orig)
            CeSetThreadPriority(g_track[i].h, DEMOTED_PRIO);
}

/* Tell Ford's HMI not to run Flash animations while AutoKit is in front.
   Desktop.exe re-allows them on some power mode changes, so this is
   repeated while AutoKit stays in front */
static void block_animations(BOOL block)
{
    typedef BOOL (*t_sed)(HANDLE, DWORD);
    static t_sed sed;
    HANDLE h;
    if (!sed)
        sed = (t_sed)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"SetEventData");
    if (!sed || !(h = CreateEventW(NULL, FALSE, FALSE, L"Sync2DTM/BlockAnimations")))
        return;
    if (sed(h, block ? 0x80000000u : 0x80000001u))
        SetEvent(h);
    CloseHandle(h);
}

/* A thread snapshot */
static void scan_cost(DWORD ms)
{
    static DWORD n, sum, max, t0;
    DWORD now = GetTickCount();
    if (!t0)
        t0 = now;
    n++;
    sum += ms;
    if (ms > max)
        max = ms;
    if (now - t0 >= 300000) {
        akb_say("perf: thread scan %lu x, avg %lu.%lu ms, max %lu ms", n, sum / n, sum * 10 / n % 10, max);
        n = sum = max = 0;
        t0 = now;
    }
}

static DWORD WINAPI booster(LPVOID arg)
{
    DWORD last = GetTickCount(), last_anim = 0;
    BOOL was_front = FALSE;
    (void)arg;

    while (!g_stop) {
        DWORD now;
        BOOL front;
        Sleep(INTERVAL_MS);
        if (g_stop)
            break;
        now = GetTickCount();
        front = autokit_in_front();
        if (!front && was_front) {
            EnterCriticalSection(&g_track_cs);
            restore_all("AutoKit in background");
            LeaveCriticalSection(&g_track_cs);
            block_animations(FALSE);
        }
        if (front != was_front)
            akb_say("AutoKit %s", front ? "in front" : "in background");
        if (front) {
            boost_ui_thread();
            if (!was_front || now - last_anim >= 10000) {
                if (!was_front)
                    akb_say("Ford HMI animations off while AutoKit is in front");
                block_animations(TRUE);
                last_anim = now;
            }
            EnterCriticalSection(&g_track_cs);
            breather();
            LeaveCriticalSection(&g_track_cs);
        }

        if (front) {
            DWORD t0 = GetTickCount();
            EnterCriticalSection(&g_track_cs);
            if (!g_stop)
                scan(front, was_front ? now - last : 0);
            LeaveCriticalSection(&g_track_cs);
            scan_cost(GetTickCount() - t0);
        }
        was_front = front;
        last = now;
    }
    restore_all("AutoKit exiting");
    block_animations(FALSE);
    return 0;
}

/* Everything we change in Ford's processes back to stock. Used when the reverse
   camera comes up and before SYNC powers down */
void akb_ford_restore(const char *why)
{
    if (g_track_cs_ok) {
        EnterCriticalSection(&g_track_cs);
        restore_all(why);
        LeaveCriticalSection(&g_track_cs);
    }
    block_animations(FALSE);
    akb_keyblock_release(why);
    akb_keys_stop(); /* push-to-talk back to Ford voice */
    akb_say("Ford settings restored (%s)", why);
}

/* libBoxUSB's power handling calls this before AutoKit exits for the power-down */
__declspec(dllexport) void akb_power_exit(void)
{
    g_stop = TRUE;
    akb_ford_restore("SYNC powering down");
    akb_clock_hide();
    akb_devices_hide();
}

static void load_names(HMODULE self)
{
    WCHAR path[MAX_PATH];
    FILE *f;
    char line[80];

    g_nnames = 0;
    if (akt_path(self, path, L"boostlist") && (f = _wfopen(path, L"r")) != NULL) {
        while (g_nnames < MAX_NAMES && fgets(line, sizeof(line), f)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == ' '))
                line[--n] = 0;
            if (n)
                MultiByteToWideChar(CP_ACP, 0, line, -1, g_names[g_nnames++], 64);
        }
        fclose(f);
    }
    if (!g_nnames) {
        wcscpy(g_names[g_nnames++], L"Desktop.exe");
        /* Ford voice recognition */
        wcscpy(g_names[g_nnames++], L"vca_app.exe");
    }
}

/* libBoxUSB's audio focus from AutoKit's start */
static DWORD WINAPI focus_thread(LPVOID self)
{
    typedef void (*t_fn)(void);
    WCHAR path[MAX_PATH];
    HMODULE box;
    t_fn start;
    Sleep(3000); /* debug strings at process start are lost */
    if (akt_path((HMODULE)self, path, L"libBoxUSB.dll") && (box = LoadLibraryW(path)) != NULL &&
        (start = (t_fn)(void *)GetProcAddressW(box, L"akb_focus_start")) != NULL)
        start();
    return 0;
}

BOOL WINAPI DllMain(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        HANDLE h;
        InitializeCriticalSection(&g_track_cs);
        g_track_cs_ok = TRUE;
        akb_prelaunch_start(); /* first: must hook ShowWindow before Uigear shows the window */
        if ((h = CreateThread(NULL, 0, focus_thread, inst, 0, NULL)) != NULL)
            CloseHandle(h);
        akb_clock_start((HMODULE)inst);
        akb_devices_start((HMODULE)inst);
        akb_keys_start((HMODULE)inst);
        akb_wavehook_start((HMODULE)inst);
        akb_keyblock_start((HMODULE)inst);
        akb_rvc_start((HMODULE)inst);
        if (akt_has((HMODULE)inst, L"noboost"))
            return TRUE;
        load_names((HMODULE)inst);
        g_open_thread = (t_OpenThread)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"OpenThread");
        if (!g_open_thread)
            return TRUE;
        g_thread = CreateThread(NULL, 0, booster, NULL, 0, NULL);
        if (g_thread)
            SetThreadPriority(g_thread, THREAD_PRIORITY_HIGHEST);
    } else if (reason == DLL_PROCESS_DETACH) {
        akb_keys_stop();
        akb_keyblock_stop();
    }
    if (reason == DLL_PROCESS_DETACH && g_thread) {
        /* The thread may already be gone at process exit */
        g_stop = TRUE;
        restore_all("AutoKit exiting");
        block_animations(FALSE);
    }
    return TRUE;
}
