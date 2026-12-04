/*
 * AppRunner.exe: runs one tile's app with Ford's UI hidden.
 */
#include <windows.h>
#include "../../../payloads/common/ford_ui.h"

#define MUTEX_NAME L"Sync2Hacks/RunnerMutex"
#define EVENT_NAME L"Sync2Hacks/RunnerRetap"
#define TAKEOVER_MS 1500
#define RETAP_HOLD_MS 300 /* akstart polls EVENT_NAME every 250 ms */
#define CLOSE_WAIT_MS 1000
#define EVM_SOUND_KEY 11036
#define EVM_SCREEN 27002
#define EVM_POWER_MODE 31000

typedef struct {
    DWORD dwSize, dwFlags, dwMaxMessages, cbMaxMessage;
    BOOL bReadAccess;
} MSGQUEUEOPTIONS;
#define MSGQUEUE_NOPRECOMMIT 1
HANDLE WINAPI CreateMsgQueue(LPCWSTR, MSGQUEUEOPTIONS *);
BOOL WINAPI ReadMsgQueue(HANDLE, LPVOID, DWORD, LPDWORD, DWORD, DWORD *);
typedef BOOL (*t_evm)(HANDLE, DWORD);

static PROCESS_INFORMATION g_pi;
static BOOL g_app_shown;

static void ford_ui(BOOL show)
{
    if (show)
        ford_ui_show();
    else
        ford_ui_hide();
}

typedef struct {
    DWORD pid;
    HWND w;
} FindApp;

static BOOL CALLBACK find_cb(HWND w, LPARAM p)
{
    FindApp *f = (FindApp *)p;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != f->pid)
        return TRUE;
    f->w = w;
    return FALSE;
}

static HWND app_window(void)
{
    FindApp f = { g_pi.dwProcessId, NULL };
    EnumWindows(find_cb, (LPARAM)&f);
    return f.w;
}

static void show_app(BOOL show)
{
    HWND w = app_window();
    ford_ui(!show);
    if (show)
        s2h_front(w);
    g_app_shown = show;
}

static void close_app(void)
{
    HWND w = app_window();
    if (w)
        PostMessageW(w, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(g_pi.hProcess, CLOSE_WAIT_MS) == WAIT_TIMEOUT)
        TerminateProcess(g_pi.hProcess, 0);
}

static DWORD rd32(const BYTE *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (DWORD)p[3] << 24;
}

/* Payload: 12 bytes, then the screen's name. The app steps aside for the
   reverse camera / park aid screen and comes back after it. */
static void on_screen(const BYTE *d, DWORD cb)
{
    static BOOL was_da;
    WCHAR name[32];
    DWORD n = cb > 12 ? (cb - 12) / 2 : 0;
    BOOL da;

    if (n > 31)
        n = 31;
    memcpy(name, d + 12, n * 2);
    name[n] = 0;
    da = !wcscmp(name, L"DriverAssist");
    if (app_window()) {
        if (da && g_app_shown)
            show_app(FALSE);
        else if (!da && was_da && !g_app_shown)
            show_app(TRUE);
    }
    was_da = da;
}

static void on_evm(const BYTE *m, DWORD got)
{
    DWORD id, cb, mode;
    if (got < 12)
        return;
    id = rd32(m);
    cb = rd32(m + 8);
    if (cb > got - 12)
        return;
    m += 12;
    if (id == EVM_SOUND_KEY) {
        if (cb >= 1 && m[0] == 1 && app_window())
            show_app(!g_app_shown);
    } else if (id == EVM_POWER_MODE) {
        mode = cb >= 8 ? rd32(m + 4) : 0;
        if (mode == 4 || mode == 6 || mode == 9)
            close_app();
    } else if (id == EVM_SCREEN) {
        on_screen(m, cb);
    }
}

static HANDLE evm_queue(void)
{
    static const DWORD ids[] = { EVM_POWER_MODE, EVM_SOUND_KEY, EVM_SCREEN };
    HMODULE evm = LoadLibraryW(L"EVM.dll");
    t_evm sub = evm ? (t_evm)(void *)GetProcAddressW(evm, L"EVMSubscribeMsg") : NULL;
    MSGQUEUEOPTIONS o;
    HANDLE q;
    unsigned i;

    if (!sub)
        return NULL;
    memset(&o, 0, sizeof(o));
    o.dwSize = sizeof(o);
    o.dwFlags = MSGQUEUE_NOPRECOMMIT;
    o.cbMaxMessage = 0x1000;
    o.bReadAccess = TRUE;
    if (!(q = CreateMsgQueue(NULL, &o)))
        return NULL;
    for (i = 0; i < sizeof(ids) / sizeof(*ids); i++)
        sub(q, ids[i]);
    return q;
}

static void evm_close(HANDLE q)
{
    HMODULE evm = GetModuleHandleW(L"EVM.dll");
    t_evm unsub = evm ? (t_evm)(void *)GetProcAddressW(evm, L"EVMUnsubscribe") : NULL;
    if (!q)
        return;
    if (unsub)
        unsub(q, 0);
    CloseHandle(q);
}

static BOOL app_path(const WCHAR *cmd, WCHAR *out)
{
    const WCHAR *end;
    size_t n;

    if (!cmd)
        return FALSE;
    while (*cmd == L' ' || *cmd == L'\t')
        cmd++;
    if (*cmd == L'"') {
        cmd++;
        end = wcschr(cmd, L'"');
        if (!end)
            end = cmd + wcslen(cmd);
    } else {
        end = cmd + wcslen(cmd);
        while (end > cmd && (end[-1] == L' ' || end[-1] == L'\t'))
            end--;
    }
    n = (size_t)(end - cmd);
    if (!n || n >= MAX_PATH)
        return FALSE;
    memcpy(out, cmd, n * sizeof(WCHAR));
    out[n] = 0;
    return TRUE;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show)
{
    static DWORD buf[0x400];
    WCHAR app[MAX_PATH];
    HANDLE mutex, ev, q, h[3];
    DWORD n = 0, got, fl, retap_until = 0;

    (void)inst; (void)prev; (void)show;
    if (!app_path(cmd, app))
        return 0;
    if (!(mutex = CreateMutexW(NULL, TRUE, MUTEX_NAME)))
        return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        DWORD r;
        s2h_signal(EVENT_NAME);
        r = WaitForSingleObject(mutex, TAKEOVER_MS);
        if (r != WAIT_OBJECT_0 && r != WAIT_ABANDONED) {
            CloseHandle(mutex);
            return 0;
        }
    }
    if ((ev = CreateEventW(NULL, TRUE, FALSE, EVENT_NAME)) != NULL)
        ResetEvent(ev);
    q = evm_queue();

    ford_ui(FALSE);
    if (CreateProcessW(app, NULL, NULL, NULL, FALSE, 0, NULL, NULL, NULL, &g_pi)) {
        CloseHandle(g_pi.hThread);
        g_app_shown = TRUE;
        h[n++] = g_pi.hProcess;
        if (q)
            h[n++] = q;
        if (ev)
            h[n++] = ev;
        for (;;) {
            DWORD now = GetTickCount(), r;
            if (retap_until && (int)(retap_until - now) <= 0) {
                ResetEvent(ev);
                retap_until = 0;
            }
            r = retap_until ? WaitForMultipleObjects(n - 1, h, FALSE, retap_until - now)
                            : WaitForMultipleObjects(n, h, FALSE, INFINITE);
            if (r == WAIT_TIMEOUT)
                continue;
            if (r >= WAIT_OBJECT_0 + n || h[r - WAIT_OBJECT_0] == g_pi.hProcess)
                break;
            if (h[r - WAIT_OBJECT_0] == q) {
                while (ReadMsgQueue(q, buf, sizeof(buf), &got, 0, &fl))
                    on_evm((const BYTE *)buf, got);
            } else {
                show_app(TRUE);
                retap_until = (GetTickCount() + RETAP_HOLD_MS) | 1;
            }
        }
        CloseHandle(g_pi.hProcess);
    }
    ford_ui(TRUE);
    evm_close(q);
    if (ev)
        CloseHandle(ev);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}
