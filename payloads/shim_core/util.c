#include "shim_int.h"

HANDLE g_log = INVALID_HANDLE_VALUE;
BOOL g_reverting;
WCHAR g_left[MAX_LEFT][MAX_PATH];
int g_nleft;

void sc_logw(const WCHAR *fmt, ...)
{
    WCHAR w[1024];
    char a[1536];
    va_list ap;
    DWORD n, got;
    va_start(ap, fmt);
    _vsnwprintf(w, 1023, fmt, ap);
    va_end(ap);
    w[1023] = 0;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, a, sizeof(a) - 2, NULL, NULL);
    if (!n) return;
    a[n - 1] = '\r';
    a[n] = '\n';
    if (g_log != INVALID_HANDLE_VALUE)
        WriteFile(g_log, a, n + 1, &got, NULL);
    OutputDebugStringW(w);
}

void sc_open_log(void)
{
    g_log = CreateFileW(INSTALL_LOG, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (g_log != INVALID_HANDLE_VALUE)
        SetFilePointer(g_log, 0, NULL, FILE_END);
}

void a2w(const char *a, WCHAR *w, int cap)
{
    MultiByteToWideChar(CP_UTF8, 0, a, -1, w, cap);
}

int starts_with(const char *s, const char *pfx)
{
    return !strncmp(s, pfx, strlen(pfx));
}

void trim(char *s)
{
    char *end = s + strlen(s);
    while (end > s && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' ' || end[-1] == '\t'))
        *--end = 0;
    while (*s == ' ' || *s == '\t') memmove(s, s + 1, strlen(s));
}

const WCHAR *wcsistr(const WCHAR *h, const WCHAR *n)
{
    size_t nl = wcslen(n);
    for (; *h; h++)
        if (_wcsnicmp(h, n, nl) == 0)
            return h;
    return NULL;
}

BOOL wexists(const WCHAR *p)
{
    return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES;
}

BOOL gone(void)
{
    DWORD e = GetLastError();
    return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND;
}

BOOL read_file_text(const WCHAR *path, char **out, DWORD *out_size)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    DWORD size, got;
    char *buf;
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    size = GetFileSize(f, NULL);
    buf = malloc(size + 1);
    if (!buf || !ReadFile(f, buf, size, &got, NULL)) {
        CloseHandle(f); free(buf); return FALSE;
    }
    buf[size] = 0;
    CloseHandle(f);
    *out = buf; *out_size = size;
    return TRUE;
}

void append_file(const WCHAR *path, const char *s, DWORD n)
{
    DWORD got;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return;
    SetFilePointer(f, 0, NULL, FILE_END);
    WriteFile(f, s, n, &got, NULL);
    CloseHandle(f);
}

/* Absolute car path, or a path under the stick's payload\ */
void path_a2w(const char *s, WCHAR *out, int cap)
{
    WCHAR w[260];
    int i;
    a2w(s, w, 260);
    if (s[0] == '/' || s[0] == '\\')
        wcsncpy(out, w, cap - 1);
    else
        _snwprintf(out, cap - 1, L"%s\\payload\\%s", g_stick, w);
    out[cap - 1] = 0;
    for (i = 0; out[i]; i++)
        if (out[i] == L'/') out[i] = L'\\';
}

void ensure_dir(const WCHAR *path)
{
    WCHAR p[MAX_PATH], *s;
    wcsncpy(p, path, MAX_PATH - 1);
    p[MAX_PATH - 1] = 0;
    for (s = p + 1; *s; s++) {
        if (*s == L'\\') { *s = 0; CreateDirectoryW(p, NULL); *s = L'\\'; }
    }
    CreateDirectoryW(p, NULL);
}

BOOL copy_file(const WCHAR *src, const WCHAR *dst)
{
    WCHAR tmp[MAX_PATH], *last;
    wcsncpy(tmp, dst, MAX_PATH - 1); tmp[MAX_PATH - 1] = 0;
    last = wcsrchr(tmp, L'\\');
    if (last) { *last = 0; ensure_dir(tmp); }
    if (!CopyFileW(src, dst, FALSE)) {
        sc_logw(L"copy: %s -> %s failed (%lu)", src, dst, GetLastError());
        return FALSE;
    }
    return TRUE;
}

/* A file in use (loaded DLL or driver) is staged as <dst>.new */
BOOL install_file(const WCHAR *src, const WCHAR *dst)
{
    WCHAR tmp[MAX_PATH], staged[MAX_PATH], *last;
    DWORD err;
    wcsncpy(tmp, dst, MAX_PATH - 1); tmp[MAX_PATH - 1] = 0;
    last = wcsrchr(tmp, L'\\');
    if (last) { *last = 0; ensure_dir(tmp); }
    _snwprintf(staged, MAX_PATH, L"%s.new", dst);
    SetFileAttributesW(dst, FILE_ATTRIBUTE_NORMAL);
    if (CopyFileW(src, dst, FALSE)) {
        DeleteFileW(staged);
        return TRUE;
    }
    err = GetLastError();
    if (err == ERROR_SHARING_VIOLATION || err == ERROR_ACCESS_DENIED) {
        if (file_crc32(dst) == file_crc32(src)) {
            DeleteFileW(staged);
            sc_logw(L"copy: %s in use, already identical", dst);
            return TRUE;
        }
        if (CopyFileW(src, staged, FALSE)) {
            sc_logw(L"copy: %s in use; staged as %s", dst, staged);
            return TRUE;
        }
    }
    sc_logw(L"copy: %s -> %s failed (%lu)", src, dst, err);
    return FALSE;
}

BOOL copy_tree(const WCHAR *src_dir, const WCHAR *dst_dir)
{
    WCHAR pat[MAX_PATH], src[MAX_PATH], dst[MAX_PATH];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    BOOL ok = TRUE;
    ensure_dir(dst_dir);
    _snwprintf(pat, MAX_PATH, L"%s\\*", src_dir);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        sc_logw(L"copy_tree: cannot open %s", src_dir);
        return FALSE;
    }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        _snwprintf(src, MAX_PATH, L"%s\\%s", src_dir, fd.cFileName);
        _snwprintf(dst, MAX_PATH, L"%s\\%s", dst_dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!copy_tree(src, dst)) ok = FALSE;
        } else {
            if (!install_file(src, dst)) ok = FALSE;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return ok;
}

DWORD crc32_read(HANDLE h, DWORD len)
{
    static DWORD table[256];
    BYTE buf[4096];
    DWORD crc = 0xFFFFFFFFu, got, i;
    if (!table[1]) {
        for (i = 0; i < 256; i++) {
            DWORD c = i; int j;
            for (j = 0; j < 8; j++) c = (c >> 1) ^ (0xEDB88320u & -(c & 1));
            table[i] = c;
        }
    }
    while (len && ReadFile(h, buf, len < sizeof(buf) ? len : sizeof(buf), &got, NULL) && got) {
        for (i = 0; i < got; i++)
            crc = (crc >> 8) ^ table[(crc ^ buf[i]) & 0xFF];
        len -= got;
    }
    return ~crc;
}

DWORD file_crc32(const WCHAR *path)
{
    DWORD crc;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    crc = crc32_read(h, ~0u);
    CloseHandle(h);
    return crc;
}

void in_use(const WCHAR *path)
{
    char a[MAX_PATH * 3];
    int n;
    sc_logw(L"  in use: %s", path);
    if (!g_reverting) {
        if (g_nleft < MAX_LEFT)
            wcsncpy(g_left[g_nleft++], path, MAX_PATH - 1);
        return;
    }
    if ((n = WideCharToMultiByte(CP_UTF8, 0, path, -1, a, sizeof(a) - 2, NULL, NULL)) <= 0)
        return;
    a[n - 1] = '\r';
    a[n] = '\n';
    append_file(DELETE_LATER, a, n + 1);
}

typedef struct {
    DWORD dwSize, cntUsage, th32ProcessID, th32DefaultHeapID, th32ModuleID, cntThreads,
        th32ParentProcessID;
    LONG pcPriClassBase;
    DWORD dwFlags;
    WCHAR szExeFile[MAX_PATH];
    DWORD th32MemoryBase, th32AccessKey;
} SC_PROCESSENTRY32;
typedef HANDLE (*t_snap)(DWORD, DWORD);
typedef BOOL (*t_walk)(HANDLE, SC_PROCESSENTRY32 *);
typedef BOOL (*t_closesnap)(HANDLE);

int kill_by_name(const WCHAR *const *names)
{
    HMODULE th = LoadLibraryW(L"toolhelp.dll");
    t_snap snap;
    t_walk first, next;
    t_closesnap closesnap;
    SC_PROCESSENTRY32 pe;
    HANDLE s, p;
    BOOL more;
    int killed = 0, i;
    if (!th)
        th = GetModuleHandleW(L"coredll.dll");
    snap = (t_snap)(void *)GetProcAddressW(th, L"CreateToolhelp32Snapshot");
    first = (t_walk)(void *)GetProcAddressW(th, L"Process32First");
    next = (t_walk)(void *)GetProcAddressW(th, L"Process32Next");
    closesnap = (t_closesnap)(void *)GetProcAddressW(th, L"CloseToolhelp32Snapshot");
    if (!snap || !first || !next) {
        sc_logw(L"stop_autokit: toolhelp unavailable");
        return 0;
    }
    if ((s = snap(2 /* TH32CS_SNAPPROCESS */, 0)) == INVALID_HANDLE_VALUE)
        return 0;
    pe.dwSize = sizeof(pe);
    for (more = first(s, &pe); more; more = next(s, &pe)) {
        for (i = 0; names[i] && _wcsicmp(pe.szExeFile, names[i]); i++)
            ;
        if (!names[i] || pe.th32ProcessID == GetCurrentProcessId() ||
            (p = OpenProcess(0, FALSE, pe.th32ProcessID)) == NULL)
            continue;
        if (TerminateProcess(p, 0) && WaitForSingleObject(p, 5000) == WAIT_OBJECT_0) {
            sc_logw(L"stop_autokit: ended %s (pid %lu)", pe.szExeFile, pe.th32ProcessID);
            killed++;
        } else {
            sc_logw(L"stop_autokit: could not end %s (%lu)", pe.szExeFile, GetLastError());
        }
        CloseHandle(p);
    }
    if (closesnap)
        closesnap(s);
    else
        CloseHandle(s);
    return killed;
}
