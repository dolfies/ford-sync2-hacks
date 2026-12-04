/*
 * AutoKit debug logger for SYNC 2.
 *
 * Installed as AutoKit.exe, so starting AutoKit from the SYNC menu runs it under the Win32 debug API.
 
 * Everything goes to one file, akdebug.log, in the folder named by
 * akdebug.cfg; "auto" = the root of the stick in any port (moved there when
 * one is plugged in later), else the AutoKit folder:
 *   - a system report: OS, CPU, memory, storage, display, registry, running
 *     processes/threads, AutoKit folder listing and config files
 *   - every 2 s: CPU use and priority of each AutoKit thread, system idle,
 *     memory
 *   - AutoKit's own debug output, and akdiag.dll's "AKD" stats lines
 *   - module loads, thread starts, exceptions with registers/code/stack
 *
 * Run directly it launches the installed AutoKit, or the path given on its command line.
 */
#include <windows.h>
#include <stdio.h>
#include "akt_toolhelp.h"
#include "akt_stick.h"

#define MAX_THREADS 96
#define MAX_MODS 128
#define MAX_DEBUG_LINES 20000
#define MAX_LOG_BYTES (40u << 20)
#define REPORT_MS 2000
#define DEFAULT_EXE L"\\Sync2Hacks\\AutoKit\\AutoKit.exe"

int WINAPI CeGetThreadPriority(HANDLE);
DWORD WINAPI GetIdleTime(void);
BOOL KernelIoControl(DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD);

static FILE *g_log;
static WCHAR g_dir[MAX_PATH], g_logdir[MAX_PATH];
static DWORD g_pid, g_bytes;
static BOOL g_full, g_auto, g_local;

typedef struct {
    DWORD id;
    HANDLE h;
    DWORD start;
    unsigned __int64 cpu;
    char role[40];
} Thread;
static Thread g_threads[MAX_THREADS];

typedef struct { DWORD base, end; char name[32]; } Mod;
static Mod g_mods[MAX_MODS];
static int g_nmods, g_unnamed;

/* Lines go to a memory buffer */
#define LOG_BUF (256u << 10)
static CRITICAL_SECTION g_log_cs;  /* g_buf, g_buf_n, g_bytes, g_full */
static CRITICAL_SECTION g_file_cs; /* g_log */
static char g_buf_a[LOG_BUF], g_buf_b[LOG_BUF], *g_buf = g_buf_a;
static DWORD g_buf_n;
static HANDLE g_write_ev;

/* Pending lines to the file, now (any thread but the debug loop, or a crash) */
static void flush_log(void)
{
    char *out;
    DWORD n;
    EnterCriticalSection(&g_file_cs);
    EnterCriticalSection(&g_log_cs);
    out = g_buf;
    n = g_buf_n;
    g_buf = g_buf == g_buf_a ? g_buf_b : g_buf_a;
    g_buf_n = 0;
    LeaveCriticalSection(&g_log_cs);
    if (n && g_log) {
        fwrite(out, 1, n, g_log);
        fflush(g_log);
    }
    LeaveCriticalSection(&g_file_cs);
}

/* Debug loop: hand the write to log_writer */
static void kick_log(void)
{
    if (g_write_ev)
        SetEvent(g_write_ev);
    else
        flush_log();
}

static DWORD WINAPI log_writer(LPVOID arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_write_ev, REPORT_MS);
        flush_log();
    }
    return 0;
}

static DWORD g_dropped;
static void log_append(const char *s, DWORD n)
{
    char note[64];
    if (g_dropped && g_buf_n + 64 + n <= LOG_BUF) {
        _snprintf(note, sizeof(note) - 1, "*** %lu log lines dropped (writer behind) ***\n", g_dropped);
        note[sizeof(note) - 1] = 0;
        memcpy(g_buf + g_buf_n, note, strlen(note));
        g_buf_n += (DWORD)strlen(note);
        g_dropped = 0;
    }
    if (g_buf_n + n > LOG_BUF) {
        g_dropped++;
        if (g_write_ev)
            SetEvent(g_write_ev);
        return;
    }
    memcpy(g_buf + g_buf_n, s, n);
    g_buf_n += n;
}

static void logf_(const char *fmt, ...)
{
    static const char full[] = "\n*** log size limit reached, logging stopped ***\n";
    char line[1200];
    va_list ap;
    DWORD n;
    va_start(ap, fmt);
    _vsnprintf(line, sizeof(line) - 1, fmt, ap);
    va_end(ap);
    line[sizeof(line) - 1] = 0;
    n = (DWORD)strlen(line);
    EnterCriticalSection(&g_log_cs);
    if (!g_full) {
        log_append(line, n);
        g_bytes += n;
        if (g_bytes > MAX_LOG_BYTES) {
            log_append(full, sizeof(full) - 1);
            g_full = TRUE;
        }
    }
    LeaveCriticalSection(&g_log_cs);
}

static void close_log(void)
{
    flush_log();
    EnterCriticalSection(&g_file_cs);
    EnterCriticalSection(&g_log_cs);
    g_full = TRUE;
    LeaveCriticalSection(&g_log_cs);
    if (g_log)
        fclose(g_log);
    g_log = NULL;
    LeaveCriticalSection(&g_file_cs);
}

/* Sampler thread only. The snapshot is taken without holding g_log_cs; the results are applied under it */
static void refresh_modules(void)
{
    static struct { DWORD base, size; char name[32]; } found[MAX_MODS];
    AKT_TOOLHELP th;
    AKT_MODULEENTRY me;
    HANDLE s;
    BOOL more;
    int i, j, n = 0;

    if (!g_unnamed || !akt_toolhelp(&th) || !th.mod_first)
        return;
    s = th.snapshot(AKT_TH32CS_SNAPMODULE, g_pid);
    if (s == INVALID_HANDLE_VALUE)
        return;
    me.dwSize = sizeof(me) - sizeof(me.spare);
    for (more = th.mod_first(s, &me); more && n < MAX_MODS; more = th.mod_next(s, &me)) {
        found[n].base = (DWORD)me.modBaseAddr;
        found[n].size = me.modBaseSize;
        WideCharToMultiByte(CP_ACP, 0, me.szModule, -1, found[n].name, sizeof(found[n].name) - 1, NULL, NULL);
        found[n].name[sizeof(found[n].name) - 1] = 0;
        n++;
        me.dwSize = sizeof(me) - sizeof(me.spare);
    }
    akt_th_close(&th, s);

    EnterCriticalSection(&g_log_cs);
    for (j = 0; j < n; j++)
        for (i = 0; i < g_nmods; i++)
            if (g_mods[i].base == found[j].base) {
                if (!g_mods[i].name[0]) {
                    memcpy(g_mods[i].name, found[j].name, sizeof(g_mods[i].name));
                    logf_("module %08lx-%08lx %s\n", g_mods[i].base, g_mods[i].base + found[j].size, g_mods[i].name);
                }
                g_mods[i].end = g_mods[i].base + found[j].size;
            }
    g_unnamed = 0;
    for (i = 0; i < g_nmods; i++)
        if (!g_mods[i].name[0])
            g_unnamed++;
    LeaveCriticalSection(&g_log_cs);
}

static const char *sym(DWORD a, char *buf)
{
    int i, best = -1;
    for (i = 0; i < g_nmods; i++)
        if (a >= g_mods[i].base && (g_mods[i].end ? a < g_mods[i].end : 1) &&
            (best < 0 || g_mods[i].base > g_mods[best].base))
            best = i;
    if (best < 0 || (!g_mods[best].end && a - g_mods[best].base > 0x01000000))
        sprintf(buf, "%08lx", a);
    else
        sprintf(buf, "%08lx (%s+%lx)", a, g_mods[best].name[0] ? g_mods[best].name : "?",
                a - g_mods[best].base);
    return buf;
}

static void add_module(DWORD base, const char *name)
{
    EnterCriticalSection(&g_log_cs);
    if (g_nmods < MAX_MODS) {
        g_mods[g_nmods].base = base;
        g_mods[g_nmods].end = 0;
        strncpy(g_mods[g_nmods].name, name, sizeof(g_mods[0].name) - 1);
        if (!name[0])
            g_unnamed++;
        g_nmods++;
    }
    LeaveCriticalSection(&g_log_cs);
}

static Thread *thread_by_id(DWORD id)
{
    int i;
    for (i = 0; i < MAX_THREADS; i++)
        if (g_threads[i].id == id)
            return &g_threads[i];
    return NULL;
}

static unsigned __int64 thread_cpu(HANDLE h)
{
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u))
        return 0;
    return ((unsigned __int64)k.dwHighDateTime << 32 | k.dwLowDateTime) +
           ((unsigned __int64)u.dwHighDateTime << 32 | u.dwLowDateTime);
}

static void add_thread(DWORD id, HANDLE h, DWORD start)
{
    char a[80];
    int i;
    for (i = 0; i < MAX_THREADS; i++)
        if (!g_threads[i].id) {
            g_threads[i].id = id;
            g_threads[i].h = h;
            g_threads[i].start = start;
            g_threads[i].cpu = thread_cpu(h);
            g_threads[i].role[0] = 0;
            logf_("thread %08lx start %s prio %d\n", id, sym(start, a), CeGetThreadPriority(h));
            return;
        }
}

static DWORD g_last_tick, g_last_idle, g_reports;

/* CE has no per-process CPU counter, so sum GetThreadTimes over every thread
   in the system. OpenThread is looked up at run time; older kernels use the
   thread ID itself as the handle.*/

#define MAX_SYS_THREADS 600
#define MAX_PROCS 96
#define SYS_EVERY 5   /* reports (10 s) */
#define SYS_FULL 6    /* every 6th sample (60 s): list every process, not just busy ones */

typedef struct { DWORD tid, pid; HANDLE h; BOOL opened, seen; LONG prio; unsigned __int64 cpu, delta; } SysThread;
typedef struct { DWORD pid, threads; LONG best_prio; unsigned __int64 delta; WCHAR name[32]; } Proc;
static SysThread g_sys[MAX_SYS_THREADS];
static int g_nsys;
static DWORD g_sys_tick, g_sys_runs;
typedef HANDLE (*t_OpenThread)(DWORD, BOOL, DWORD);
static t_OpenThread g_open_thread;

static void sys_report(void)
{
    static Proc procs[MAX_PROCS];
    AKT_TOOLHELP th;
    AKT_PROCESSENTRY pe;
    AKT_THREADENTRY te;
    HANDLE s;
    BOOL more, first = !g_sys_tick;
    DWORD now = GetTickCount(), span = now - g_sys_tick, unreadable = 0;
    int np = 0, i, j;
    unsigned __int64 total = 0;

    if (!akt_toolhelp(&th) || !th.proc_first || !th.thread_first)
        return;
    if (!g_open_thread)
        g_open_thread = (t_OpenThread)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"OpenThread");
    s = th.snapshot(AKT_TH32CS_SNAPPROCESS | AKT_TH32CS_SNAPTHREAD, 0);
    if (s == INVALID_HANDLE_VALUE)
        return;
    pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    for (more = th.proc_first(s, &pe); more && np < MAX_PROCS; more = th.proc_next(s, &pe)) {
        memset(&procs[np], 0, sizeof(procs[np]));
        procs[np].pid = pe.th32ProcessID;
        procs[np].best_prio = 999;
        wcsncpy(procs[np].name, pe.th32ProcessID == GetCurrentProcessId() ? L"akdebug (logger)" : pe.szExeFile, 31);
        np++;
        pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    }
    for (i = 0; i < g_nsys; i++)
        g_sys[i].seen = FALSE;
    te.dwSize = sizeof(te) - sizeof(te.spare);
    for (more = th.thread_first(s, &te); more; more = th.thread_next(s, &te)) {
        SysThread *t = NULL;
        unsigned __int64 c;
        FILETIME a, b, k, u;

        for (i = 0; i < g_nsys; i++)
            if (g_sys[i].tid == te.th32ThreadID) {
                t = &g_sys[i];
                break;
            }
        if (!t && g_nsys < MAX_SYS_THREADS) {
            t = &g_sys[g_nsys++];
            memset(t, 0, sizeof(*t));
            t->tid = te.th32ThreadID;
            t->h = g_open_thread ? g_open_thread(0x0040 /* THREAD_QUERY_INFORMATION */, FALSE, t->tid) : NULL;
            t->opened = t->h != NULL;
            if (!t->h)
                t->h = (HANDLE)t->tid;
            t->cpu = (unsigned __int64)-1;
        }
        te.dwSize = sizeof(te) - sizeof(te.spare);
        if (!t)
            continue;
        t->seen = TRUE;
        t->pid = te.th32OwnerProcessID;
        t->prio = te.tpBasePri + te.tpDeltaPri;
        if (!GetThreadTimes(t->h, &a, &b, &k, &u)) {
            unreadable++;
            continue;
        }
        c = ((unsigned __int64)k.dwHighDateTime << 32 | k.dwLowDateTime) +
            ((unsigned __int64)u.dwHighDateTime << 32 | u.dwLowDateTime);
        t->delta = t->cpu != (unsigned __int64)-1 && c >= t->cpu ? c - t->cpu : 0;
        for (j = 0; j < np; j++)
            if (procs[j].pid == t->pid) {
                procs[j].threads++;
                if (t->prio < procs[j].best_prio)
                    procs[j].best_prio = t->prio;
                if (t->cpu != (unsigned __int64)-1 && c >= t->cpu) {
                    procs[j].delta += c - t->cpu;
                    total += c - t->cpu;
                }
                break;
            }
        t->cpu = c;
    }
    akt_th_close(&th, s);
    /* Forget threads that exited */
    for (i = 0; i < g_nsys;) {
        if (!g_sys[i].seen) {
            if (g_sys[i].opened)
                CloseHandle(g_sys[i].h);
            g_sys[i] = g_sys[--g_nsys];
        } else {
            i++;
        }
    }
    g_sys_tick = now;
    EnterCriticalSection(&g_log_cs); /* keep the block together in the log */
    if (first) {
        logf_("--- system CPU sampling: %d threads, OpenThread %s, %lu unreadable\n", g_nsys,
              g_open_thread ? "available" : "missing (using thread ids)", unreadable);
        LeaveCriticalSection(&g_log_cs);
        return;
    }
    /* Busiest first. */
    for (i = 0; i < np; i++)
        for (j = i + 1; j < np; j++)
            if (procs[j].delta > procs[i].delta) {
                Proc tmp = procs[i];
                procs[i] = procs[j];
                procs[j] = tmp;
            }
    logf_("--- all processes, last %lu s: total %lu%% of CPU accounted%s\n", span / 1000,
          (DWORD)(total / 100 / span), unreadable ? " (some threads unreadable)" : "");
    for (i = 0; i < np; i++) {
        DWORD pct10 = (DWORD)(procs[i].delta / 10 / span);
        if (pct10 < 5 && g_sys_runs % SYS_FULL)
            continue;
        logf_("   %3lu.%lu%% %-24ls pid %08lx threads %3lu best prio %ld\n", pct10 / 10, pct10 % 10, procs[i].name,
              procs[i].pid, procs[i].threads, procs[i].best_prio);
    }
    /* The hottest threads outside AutoKit (drivers run as threads in NK.EXE/udevice.exe) */
    for (i = 0; i < 8; i++) {
        SysThread *best = NULL;
        for (j = 0; j < g_nsys; j++)
            if (g_sys[j].pid != g_pid && g_sys[j].seen == TRUE && (!best || g_sys[j].delta > best->delta))
                best = &g_sys[j];
        if (!best || best->delta / 10 / span < 10)
            break;
        for (j = 0; j < np && procs[j].pid != best->pid; j++)
            ;
        logf_("      hot thread %08lx %3lu.%lu%% prio %3ld in %ls\n", best->tid, (DWORD)(best->delta / 100 / span),
              (DWORD)(best->delta / 10 / span % 10), best->prio, j < np ? procs[j].name : L"?");
        best->seen = 2; /* listed */
    }
    for (j = 0; j < g_nsys; j++)
        g_sys[j].seen = TRUE;
    g_sys_runs++;
    LeaveCriticalSection(&g_log_cs);
}

/* Toolhelp snapshots can wait on a lock held by an AutoKit thread that is
   stopped in a debug event, so they never run on the thread that services
   debug events: module names and system CPU are sampled here */
static void system_report(void);
static void follow_stick(void);

static DWORD WINAPI sampler(LPVOID arg)
{
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    system_report();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    for (;;) {
        Sleep(REPORT_MS * SYS_EVERY);
        follow_stick();
        refresh_modules();
        sys_report();
    }
    return 0;
}

static void report(void)
{
    DWORD now = GetTickCount(), idle = GetIdleTime(), span = now - g_last_tick;
    MEMORYSTATUS ms;
    unsigned __int64 total = 0;
    SYSTEMTIME st;
    char a[80];
    int i;

    if (!span)
        return;
    GetLocalTime(&st);
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    for (i = 0; i < MAX_THREADS; i++)
        if (g_threads[i].id) {
            unsigned __int64 c = thread_cpu(g_threads[i].h);
            total += c - g_threads[i].cpu;
        }
    logf_("=== %02u:%02u:%02u cpu: system idle %s%lu%%, AutoKit %lu%% | memory load %lu%%, free %lu KB\n",
          st.wHour, st.wMinute, st.wSecond, idle == 0xFFFFFFFF ? "n/a " : "",
          idle == 0xFFFFFFFF ? 0 : (idle - g_last_idle) * 100 / span, (DWORD)(total / 100 / span),
          ms.dwMemoryLoad, ms.dwAvailPhys / 1024);
    /* Busy threads every time; all threads every 15th report */
    for (i = 0; i < MAX_THREADS; i++)
        if (g_threads[i].id) {
            Thread *t = &g_threads[i];
            unsigned __int64 c = thread_cpu(t->h);
            DWORD pct10 = (DWORD)((c - t->cpu) / 10 / span);
            if (pct10 >= 5 || g_reports % 15 == 0)
                logf_("   thread %08lx %3lu.%lu%% prio %3d %-24s start %s\n", t->id, pct10 / 10, pct10 % 10,
                      CeGetThreadPriority(t->h), t->role, sym(t->start, a));
            t->cpu = c;
        }
    g_last_tick = now;
    g_last_idle = idle;
    g_reports++;
    kick_log();
}

typedef struct {
    WORD wVersion;
    WCHAR szProcessorCore[40];
    WORD wCoreRevision;
    WCHAR szProcessorName[40];
    WORD wProcessorRevision;
    WCHAR szCatalogNumber[100];
    WCHAR szVendor[100];
    DWORD dwInstructionSet;
    DWORD dwClockSpeed;
} AKT_PROCESSOR_INFO;

static void dump_file(const WCHAR *dir, const WCHAR *name, DWORD max)
{
    WCHAR p[MAX_PATH];
    FILE *f;
    char line[512];
    DWORD n = 0;

    _snwprintf(p, MAX_PATH, L"%s\\%s", dir, name);
    if (!(f = _wfopen(p, L"rb")))
        return;
    logf_("--- %ls:\n", name);
    while (n < max && fgets(line, sizeof(line), f)) {
        size_t k = strlen(line), j;
        n += k;
        while (k && (line[k - 1] == '\n' || line[k - 1] == '\r'))
            line[--k] = 0;
        for (j = 0; j < k; j++)
            if ((unsigned char)line[j] < 32 || (unsigned char)line[j] > 126)
                line[j] = line[j] == '\t' ? ' ' : '.';
        logf_("    %s\n", line);
    }
    fclose(f);
}

static void list_dir(const WCHAR *dir)
{
    WCHAR pat[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    SYSTEMTIME st;

    _snwprintf(pat, MAX_PATH, L"%s\\*", dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE)
        return;
    logf_("--- folder %ls:\n", dir);
    do {
        FileTimeToSystemTime(&fd.ftLastWriteTime, &st);
        logf_("    %10lu %04u-%02u-%02u %02u:%02u %ls%s\n", fd.nFileSizeLow, st.wYear, st.wMonth, st.wDay,
              st.wHour, st.wMinute, fd.cFileName, fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY ? "\\" : "");
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static int g_reg_budget;

static void dump_reg(HKEY root, const WCHAR *path, int depth)
{
    HKEY k;
    WCHAR name[128], sub[MAX_PATH];
    BYTE data[256];
    DWORD i, nl, dl, type;

    if (g_reg_budget <= 0 || RegOpenKeyExW(root, path, 0, 0, &k) != ERROR_SUCCESS)
        return;
    logf_("    [%ls]\n", path);
    for (i = 0; g_reg_budget > 0; i++) {
        nl = 128;
        dl = sizeof(data) - 2;
        if (RegEnumValueW(k, i, name, &nl, NULL, &type, data, &dl) != ERROR_SUCCESS)
            break;
        g_reg_budget--;
        data[dl] = data[dl + 1] = 0;
        if (type == REG_DWORD)
            logf_("      %ls = dword:%08lx\n", name, *(DWORD *)data);
        else if (type == REG_SZ || type == REG_EXPAND_SZ)
            logf_("      %ls = \"%ls\"\n", name, (WCHAR *)data);
        else if (type == REG_MULTI_SZ)
            logf_("      %ls = multi \"%ls\"...\n", name, (WCHAR *)data);
        else
            logf_("      %ls = type %lu, %lu bytes\n", name, type, dl);
    }
    for (i = 0; depth > 0 && g_reg_budget > 0; i++) {
        nl = 128;
        if (RegEnumKeyExW(k, i, name, &nl, NULL, NULL, NULL, NULL) != ERROR_SUCCESS)
            break;
        _snwprintf(sub, MAX_PATH, L"%s\\%s", path, name);
        dump_reg(root, sub, depth - 1);
    }
    RegCloseKey(k);
}

static void disk(const WCHAR *path)
{
    ULARGE_INTEGER avail, total, freeb;
    if (GetDiskFreeSpaceExW(path, &avail, &total, &freeb))
        logf_("storage %ls: %lu MB free of %lu MB\n", path, (DWORD)(freeb.QuadPart >> 20),
              (DWORD)(total.QuadPart >> 20));
}

static void processes(void)
{
    AKT_TOOLHELP th;
    AKT_PROCESSENTRY pe;
    AKT_THREADENTRY te;
    HANDLE s;
    BOOL more;

    if (!akt_toolhelp(&th) || !th.proc_first)
        return;
    s = th.snapshot(AKT_TH32CS_SNAPPROCESS | AKT_TH32CS_SNAPTHREAD, 0);
    if (s == INVALID_HANDLE_VALUE)
        return;
    logf_("--- processes (pid, threads, name; then thread priorities, lower = more urgent):\n");
    pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    for (more = th.proc_first(s, &pe); more; more = th.proc_next(s, &pe)) {
        char pr[400];
        int n = 0;
        pr[0] = 0;
        if (th.thread_first) {
            BOOL tm;
            te.dwSize = sizeof(te) - sizeof(te.spare);
            for (tm = th.thread_first(s, &te); tm && n < 380; tm = th.thread_next(s, &te)) {
                if (te.th32OwnerProcessID == pe.th32ProcessID)
                    n += sprintf(pr + n, " %ld", te.tpBasePri + te.tpDeltaPri);
                te.dwSize = sizeof(te) - sizeof(te.spare);
            }
        }
        logf_("    %08lx %3lu %-24ls prio:%s\n", pe.th32ProcessID, pe.cntThreads, pe.szExeFile, pr);
        pe.dwSize = sizeof(pe) - sizeof(pe.spare);
    }
    akt_th_close(&th, s);
}

static void system_report(void)
{
    static const WCHAR *const files[] = {
        L"screenconfig", L"autoconnect", L"fullscreen", L"usehwdec", L"useboxmic", L"audio_volume",
        L"HaveBackCarBug", L"carkit.ver", L"lang", L"box.reg",
    };
    OSVERSIONINFOW ov;
    SYSTEM_INFO si;
    MEMORYSTATUS ms;
    AKT_PROCESSOR_INFO pi;
    WCHAR buf[256];
    LARGE_INTEGER f;
    DWORD got = 0, up = GetTickCount();
    HDC dc;
    unsigned i;

    logf_("--- system (collected while AutoKit starts)\n");
    ov.dwOSVersionInfoSize = sizeof(ov);
    if (GetVersionExW(&ov))
        logf_("os: Windows CE %lu.%lu build %lu platform %lu '%ls'\n", ov.dwMajorVersion, ov.dwMinorVersion,
              ov.dwBuildNumber, ov.dwPlatformId, ov.szCSDVersion);
    buf[0] = 0;
    SystemParametersInfoW(SPI_GETOEMINFO, sizeof(buf), buf, 0);
    logf_("oem: '%ls'\n", buf);
    buf[0] = 0;
    SystemParametersInfoW(SPI_GETPLATFORMTYPE, sizeof(buf), buf, 0);
    logf_("platform: '%ls'\n", buf);
    memset(&pi, 0, sizeof(pi));
    if (KernelIoControl(0x01010064, NULL, 0, &pi, sizeof(pi), &got))
        logf_("cpu: core '%ls' rev %u, name '%ls' rev %u, vendor '%ls', catalog '%ls', isa %08lx, clock %lu\n",
              pi.szProcessorCore, pi.wCoreRevision, pi.szProcessorName, pi.wProcessorRevision, pi.szVendor,
              pi.szCatalogNumber, pi.dwInstructionSet, pi.dwClockSpeed);
    GetSystemInfo(&si);
    logf_("sysinfo: arch %u type %lu level %u rev %04x, %lu cpus, page %lu\n", si.wProcessorArchitecture,
          si.dwProcessorType, si.wProcessorLevel, si.wProcessorRevision, si.dwNumberOfProcessors, si.dwPageSize);
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    logf_("memory: load %lu%%, phys %lu/%lu KB free, virtual %lu/%lu KB free\n", ms.dwMemoryLoad,
          ms.dwAvailPhys / 1024, ms.dwTotalPhys / 1024, ms.dwAvailVirtual / 1024, ms.dwTotalVirtual / 1024);
    disk(L"\\");
    disk(L"\\Sync2Hacks");
    if (g_logdir[0])
        disk(g_logdir);
    dc = GetDC(NULL);
    logf_("display: %dx%d (metrics %dx%d), %d bpp, planes %d, rastercaps %08x, dpi %d\n",
          GetDeviceCaps(dc, HORZRES), GetDeviceCaps(dc, VERTRES), GetSystemMetrics(SM_CXSCREEN),
          GetSystemMetrics(SM_CYSCREEN), GetDeviceCaps(dc, BITSPIXEL), GetDeviceCaps(dc, PLANES),
          GetDeviceCaps(dc, RASTERCAPS), GetDeviceCaps(dc, LOGPIXELSX));
    ReleaseDC(NULL, dc);
    QueryPerformanceFrequency(&f);
    logf_("timers: qpc %lu Hz, uptime %lu min, idle time %s\n", (DWORD)f.QuadPart, up / 60000,
          GetIdleTime() == 0xFFFFFFFF ? "not supported" : "supported");
    logf_("--- registry:\n");
    g_reg_budget = 400;
    dump_reg(HKEY_LOCAL_MACHINE, L"System\\GDI", 2);
    dump_reg(HKEY_LOCAL_MACHINE, L"Drivers\\Display", 2);
    dump_reg(HKEY_LOCAL_MACHINE, L"System\\GWE", 1);
    dump_reg(HKEY_LOCAL_MACHINE, L"System\\DDraw", 1);
    dump_reg(HKEY_LOCAL_MACHINE, L"Drivers\\USB\\ClientDrivers\\Usb_Box", 1);
    dump_reg(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Ford\\DataManager\\gns\\SmartCorners", 0);
    dump_reg(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Ford\\DataManager\\gns\\SmartCornersNoNav", 0);
    processes();
    /* System CPU over AutoKit's first seconds (this runs after launch) */
    sys_report();
    Sleep(3000);
    sys_report();
    list_dir(g_dir);
    for (i = 0; i < sizeof(files) / sizeof(*files); i++)
        dump_file(g_dir, files[i], 8192);
    dump_file(g_dir, L"TerminalX11.script", 16384);
    flush_log();
}

static void dll_name(HANDLE proc, LOAD_DLL_DEBUG_INFO *ld, char *out, DWORD n)
{
    WCHAR w[MAX_PATH];
    void *ptr = NULL;
    DWORD got = 0;

    out[0] = 0;
    w[0] = 0;
    if (!ld->lpImageName)
        return;
    if (!(ReadProcessMemory(proc, ld->lpImageName, &ptr, sizeof(ptr), &got) && ptr &&
          ReadProcessMemory(proc, ptr, w, sizeof(w) - 2, &got)))
        ReadProcessMemory(proc, ld->lpImageName, w, sizeof(w) - 2, &got);
    w[MAX_PATH - 1] = 0;
    {
        const WCHAR *b = wcsrchr(w, L'\\');
        WideCharToMultiByte(CP_ACP, 0, b ? b + 1 : w, -1, out, n - 1, NULL, NULL);
        out[n - 1] = 0;
    }
}

static void dump_words(HANDLE proc, const char *what, DWORD addr, int before, int after)
{
    DWORD w[32], got = 0;
    int i, n = before + after;

    addr = (addr & ~3u) - 4 * before;
    if (n > 32 || !ReadProcessMemory(proc, (void *)addr, w, 4 * n, &got) || got != 4u * n) {
        logf_("  %s @%08lx unreadable\n", what, addr);
        return;
    }
    for (i = 0; i < n; i++)
        logf_("%s%08lx", i % 8 ? " " : (i ? "\n    " : "  "), w[i]);
    logf_("   <- %s from %08lx\n", what, addr);
}

static DWORD g_dbg_lines;

static void debug_string(HANDLE proc, DWORD tid, OUTPUT_DEBUG_STRING_INFO *ds)
{
    WCHAR w[1024];
    char a[1024];
    DWORD len = ds->nDebugStringLength, got = 0;

    if (len > 1023)
        len = 1023;
    if (ds->fUnicode) {
        if (!ReadProcessMemory(proc, ds->lpDebugStringData, w, len * sizeof(WCHAR), &got))
            return;
        len = got / sizeof(WCHAR);
        w[len] = 0;
        WideCharToMultiByte(CP_ACP, 0, w, -1, a, sizeof(a) - 1, NULL, NULL);
        a[sizeof(a) - 1] = 0;
    } else {
        if (!ReadProcessMemory(proc, ds->lpDebugStringData, a, len, &got))
            return;
        a[got] = 0;
    }
    len = strlen(a);
    while (len && (a[len - 1] == '\n' || a[len - 1] == '\r'))
        a[--len] = 0;
    if (strncmp(a, "AKD ", 4) == 0) {
        DWORD id;
        char name[40];
        /* "AKD role tid=XXXXXXXX name prio=N" labels the thread table */
        if (sscanf(a, "AKD role tid=%lx %39[^\n]", &id, name) == 2) {
            Thread *t = thread_by_id(id);
            char *p = strstr(name, " prio=");
            if (p)
                *p = 0;
            if (t)
                _snprintf(t->role, sizeof(t->role) - 1, "%s", name);
        }
        logf_("%s\n", a);
    } else if (++g_dbg_lines <= MAX_DEBUG_LINES) {
        logf_("dbg[%lx]: %s\n", tid, a);
    }
}

/* akdebug.cfg: a folder path or "auto", UTF-16LE (as the installer writes it) or ASCII */
static void read_cfg(void)
{
    WCHAR path[MAX_PATH];
    BYTE raw[2 * MAX_PATH];
    DWORD got = 0;
    size_t n;
    HANDLE h;

    g_logdir[0] = 0;
    _snwprintf(path, MAX_PATH, L"%s\\akdebug.cfg", g_dir);
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return;
    ReadFile(h, raw, sizeof(raw) - 2, &got, NULL);
    CloseHandle(h);
    if (got >= 2 && raw[1] == 0) {
        memcpy(g_logdir, raw, got & ~1u);
        g_logdir[got / 2] = 0;
    } else {
        raw[got] = 0;
        MultiByteToWideChar(CP_ACP, 0, (char *)raw, -1, g_logdir, MAX_PATH);
    }
    n = wcslen(g_logdir);
    while (n && (g_logdir[n - 1] == L'\n' || g_logdir[n - 1] == L'\r' || g_logdir[n - 1] == L'\\'))
        g_logdir[--n] = 0;
    if ((g_auto = !_wcsicmp(g_logdir, L"auto")) != 0)
        akt_find_stick(g_logdir);
}

static BOOL open_log(void)
{
    WCHAR p[MAX_PATH];
    if (g_logdir[0]) {
        _snwprintf(p, MAX_PATH, L"%s\\akdebug.log", g_logdir);
        if ((g_log = _wfopen(p, L"a")) != NULL)
            return TRUE;
    }
    g_local = TRUE;
    _snwprintf(p, MAX_PATH, L"%s\\akdebug.log", g_dir);
    return (g_log = _wfopen(p, L"a")) != NULL;
}

/* Sampler thread, "auto" only: a stick plugged in after the start gets the
   log so far and the rest of it */
static void follow_stick(void)
{
    WCHAR dir[MAX_PATH], from[MAX_PATH], to[MAX_PATH];
    char buf[4096];
    FILE *src, *dst;
    size_t n;
    if (!g_auto || !g_local || !akt_find_stick(dir))
        return;
    _snwprintf(from, MAX_PATH, L"%s\\akdebug.log", g_dir);
    _snwprintf(to, MAX_PATH, L"%s\\akdebug.log", dir);
    flush_log();
    EnterCriticalSection(&g_file_cs); /* the buffer keeps filling meanwhile */
    if (g_log && (dst = _wfopen(to, L"a")) != NULL) {
        fclose(g_log);
        if ((src = _wfopen(from, L"r")) != NULL) {
            while ((n = fread(buf, 1, sizeof(buf), src)) > 0)
                fwrite(buf, 1, n, dst);
            fclose(src);
            DeleteFileW(from);
        }
        g_log = dst;
        g_local = FALSE;
        wcscpy(g_logdir, dir);
        fprintf(g_log, "--- log moved to %ls ---\n", dir);
    }
    LeaveCriticalSection(&g_file_cs);
}

int WINAPI WinMain(HINSTANCE a, HINSTANCE b, LPWSTR cmd_line, int d)
{
    WCHAR exe[MAX_PATH];
    PROCESS_INFORMATION pi;
    DEBUG_EVENT de;
    SYSTEMTIME st;
    HANDLE proc = NULL;
    DWORD n, first_chance = 0;
    LPWSTR args = NULL;
    char name[64], s1[80], s2[80];

    (void)a; (void)b; (void)d;
    InitializeCriticalSection(&g_log_cs);
    InitializeCriticalSection(&g_file_cs);
    n = GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    while (n && g_dir[n - 1] != L'\\')
        n--;
    g_dir[n ? n - 1 : 0] = 0;
    read_cfg();
    if (!open_log())
        return 1;
    if ((g_write_ev = CreateEventW(NULL, FALSE, FALSE, NULL)) != NULL) {
        HANDLE h = CreateThread(NULL, 0, log_writer, NULL, 0, NULL);
        if (h)
            CloseHandle(h); /* normal priority: below the debug loop, level with AutoKit */
        else {
            CloseHandle(g_write_ev);
            g_write_ev = NULL;
        }
    }

    _snwprintf(exe, MAX_PATH, L"%s\\AutoKit_real.exe", g_dir);
    if (GetFileAttributesW(exe) != 0xFFFFFFFF)
        args = cmd_line;
    else
        wcscpy(exe, (cmd_line && cmd_line[0]) ? cmd_line : DEFAULT_EXE);

    GetLocalTime(&st);
    logf_("\n\n==================== %04u-%02u-%02u %02u:%02u:%02u akdebug session ====================\n",
          st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    logf_("--- launching %ls %ls (system report follows)\n", exe, args ? args : L"");
    flush_log();
    if (!CreateProcessW(exe, args, NULL, NULL, FALSE, DEBUG_ONLY_THIS_PROCESS, NULL, NULL, NULL, &pi)) {
        logf_("CreateProcess failed %lu\n", GetLastError());
        close_log();
        return 1;
    }
    g_pid = pi.dwProcessId;
    /* A thread that emits a debug string waits until we handle it; stay
       above AutoKit's threads (its highest is ABOVE_NORMAL) so that is quick */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    {
        HANDLE h = CreateThread(NULL, 0, sampler, NULL, 0, NULL);
        if (h) {
            SetThreadPriority(h, THREAD_PRIORITY_HIGHEST);
            CloseHandle(h);
        }
    }
    g_last_tick = GetTickCount();
    g_last_idle = GetIdleTime();
    for (;;) {
        DWORD cont = DBG_CONTINUE;

        if (GetTickCount() - g_last_tick >= REPORT_MS)
            report();
        if (!WaitForDebugEvent(&de, 500)) {
            if (WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0)
                break;
            continue;
        }
        switch (de.dwDebugEventCode) {
        case CREATE_PROCESS_DEBUG_EVENT:
            proc = de.u.CreateProcessInfo.hProcess;
            add_module((DWORD)de.u.CreateProcessInfo.lpBaseOfImage, "AutoKit.exe");
            logf_("process %08lx base %p\n", de.dwProcessId, de.u.CreateProcessInfo.lpBaseOfImage);
            add_thread(de.dwThreadId, de.u.CreateProcessInfo.hThread,
                       (DWORD)de.u.CreateProcessInfo.lpStartAddress);
            break;
        case CREATE_THREAD_DEBUG_EVENT:
            add_thread(de.dwThreadId, de.u.CreateThread.hThread, (DWORD)de.u.CreateThread.lpStartAddress);
            break;
        case EXIT_THREAD_DEBUG_EVENT: {
            Thread *t = thread_by_id(de.dwThreadId);
            logf_("thread %08lx exit %lu\n", de.dwThreadId, de.u.ExitThread.dwExitCode);
            if (t)
                t->id = 0;
            break;
        }
        case LOAD_DLL_DEBUG_EVENT:
            dll_name(proc, &de.u.LoadDll, name, sizeof(name));
            add_module((DWORD)de.u.LoadDll.lpBaseOfDll, name);
            logf_("load %p %s\n", de.u.LoadDll.lpBaseOfDll, name);
            break;
        case UNLOAD_DLL_DEBUG_EVENT:
            logf_("unload %s\n", sym((DWORD)de.u.UnloadDll.lpBaseOfDll, s1));
            break;
        case OUTPUT_DEBUG_STRING_EVENT:
            debug_string(proc, de.dwThreadId, &de.u.DebugString);
            break;
        case EXCEPTION_DEBUG_EVENT: {
            EXCEPTION_RECORD *er = &de.u.Exception.ExceptionRecord;
            BOOL fatal = !de.u.Exception.dwFirstChance;
            CONTEXT ctx;
            Thread *t = thread_by_id(de.dwThreadId);

            if (er->ExceptionCode == EXCEPTION_BREAKPOINT)
                break;
            cont = DBG_EXCEPTION_NOT_HANDLED;
            if (!fatal && ++first_chance > 50)
                break;
            logf_("%s exception %08lx at %s thread %08lx (%s) info %08lx %08lx\n",
                  fatal ? "UNHANDLED" : "first-chance", er->ExceptionCode, sym((DWORD)er->ExceptionAddress, s1),
                  de.dwThreadId, t ? t->role : "?", er->NumberParameters > 0 ? er->ExceptionInformation[0] : 0,
                  er->NumberParameters > 1 ? er->ExceptionInformation[1] : 0);
            ctx.ContextFlags = CONTEXT_FULL;
            if (t && GetThreadContext(t->h, &ctx)) {
                logf_("  r0 %08lx r1 %08lx r2 %08lx r3 %08lx r4 %08lx r5 %08lx r6 %08lx r7 %08lx\n",
                      ctx.R0, ctx.R1, ctx.R2, ctx.R3, ctx.R4, ctx.R5, ctx.R6, ctx.R7);
                logf_("  r8 %08lx r9 %08lx r10 %08lx r11 %08lx r12 %08lx sp %08lx psr %08lx\n",
                      ctx.R8, ctx.R9, ctx.R10, ctx.R11, ctx.R12, ctx.Sp, ctx.Psr);
                logf_("  pc %s lr %s\n", sym(ctx.Pc, s1), sym(ctx.Lr, s2));
                if (fatal) {
                    dump_words(proc, "code", ctx.Pc, 8, 8);
                    dump_words(proc, "stack", ctx.Sp, 0, 32);
                }
            }
            flush_log();
            break;
        }
        case EXIT_PROCESS_DEBUG_EVENT:
            report();
            logf_("exit code %08lx\n", de.u.ExitProcess.dwExitCode);
            close_log();
            return 0;
        }
        ContinueDebugEvent(de.dwProcessId, de.dwThreadId, cont);
    }
    logf_("process ended\n");
    close_log();
    return 0;
}
