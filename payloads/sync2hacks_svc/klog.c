/*
 * SYNC's kernel debug log to the stick, with debug logging installed.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "akt_stick.h"

BOOL KernelIoControl(DWORD, LPVOID, DWORD, LPVOID, DWORD, LPDWORD);

#define IOCTL_KLOG 0x010110CC
#define KLOG_MAGIC 0x3361106A
#define DEBUG_CFG L"\\Sync2Hacks\\AutoKit\\akdebug.cfg"
#define LOG_NAME L"s2hklog.log"
#define OLD_NAME L"s2hklog.old.log"
#define POLL_MS 500
#define CHUNK 16384
#define HOLD_MAX (1024 * 1024)
#define FILE_MAX (32 * 1024 * 1024) /* then .old.log, replacing the previous one */
#define FILL '#'

typedef struct { DWORD magic, committed, size, start, reserved, mark; } KHdr;

static char *g_hold;
static DWORD g_held;

static BOOL khdr(KHdr *h)
{
    DWORD in = 1, got = 0;
    return KernelIoControl(IOCTL_KLOG, &in, sizeof(in), h, sizeof(*h), &got) && got >= sizeof(*h) &&
           h->magic == KLOG_MAGIC;
}

static DWORD kread(DWORD pos, char *buf, DWORD n)
{
    DWORD in[5] = { 2, 0, pos, 0, FILL }, got = 0;
    if (!KernelIoControl(IOCTL_KLOG, in, sizeof(in), buf, n, &got))
        return 0;
    return got < n ? got : n;
}

static void hold_text(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (g_held + 256 > HOLD_MAX)
        return;
    va_start(ap, fmt);
    n = _vsnprintf(g_hold + g_held, 255, fmt, ap);
    va_end(ap);
    if (n > 0)
        g_held += n;
}

static BOOL flush(void)
{
    WCHAR vol[MAX_PATH], path[MAX_PATH], old[MAX_PATH];
    HANDLE f;
    DWORD put = 0, size;
    BOOL ok;
    if (!akt_find_stick(vol))
        return FALSE;
    _snwprintf(path, MAX_PATH, L"%s\\%s", vol, LOG_NAME);
    f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    size = GetFileSize(f, NULL);
    if (size != 0xFFFFFFFF && size > FILE_MAX) {
        CloseHandle(f);
        _snwprintf(old, MAX_PATH, L"%s\\%s", vol, OLD_NAME);
        DeleteFileW(old);
        MoveFileW(path, old);
        f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE)
            return FALSE;
    }
    SetFilePointer(f, 0, NULL, FILE_END);
    ok = WriteFile(f, g_hold, g_held, &put, NULL) && put == g_held;
    CloseHandle(f);
    if (ok)
        g_held = 0;
    return ok;
}

static DWORD WINAPI klog_thread(LPVOID arg)
{
    SYSTEMTIME st;
    KHdr h;
    DWORD pos, n, want;
    (void)arg;
    if (!(g_hold = (char *)malloc(HOLD_MAX)))
        return 0;
    if (!khdr(&h)) {
        hold_text("\r\n[s2hklog: kernel log unreadable (IOCTL 0x%08lx, error %lu)]\r\n", (DWORD)IOCTL_KLOG,
                  GetLastError());
        while (!flush())
            Sleep(2000);
        return 0;
    }
    GetLocalTime(&st);
    hold_text("\r\n==================== %04u-%02u-%02u %02u:%02u:%02u s2hklog: svc start, tick %lu, "
              "ring %lu..%lu ====================\r\n",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetTickCount(), h.start, h.committed);
    pos = h.start;
    for (;;) {
        if (khdr(&h)) {
            if ((LONG)(h.start - pos) > 0) {
                hold_text("\r\n[s2hklog: %lu bytes overwritten before they were read]\r\n", h.start - pos);
                pos = h.start;
            }
            while ((LONG)(h.committed - pos) > 0 && g_held < HOLD_MAX) {
                want = h.committed - pos;
                if (want > CHUNK)
                    want = CHUNK;
                if (want > HOLD_MAX - g_held)
                    want = HOLD_MAX - g_held;
                if (!(n = kread(pos, g_hold + g_held, want)))
                    break;
                g_held += n;
                pos += n;
            }
        }
        if (g_held)
            flush();
        Sleep(POLL_MS);
    }
    return 0;
}

void klog_start(void)
{
    HANDLE t;
    if (GetFileAttributesW(DEBUG_CFG) == INVALID_FILE_ATTRIBUTES)
        return;
    if ((t = CreateThread(NULL, 0, klog_thread, NULL, 0, NULL)) != NULL)
        CloseHandle(t);
}
