/*
 * Display side of akturbo's video.
 */

#define AKV_DDSD_CAPS 0x1
#define AKV_DDSD_HEIGHT 0x2
#define AKV_DDSD_WIDTH 0x4
#define AKV_DDSD_PIXELFORMAT 0x1000
#define AKV_DDSCAPS_OVERLAY 0x10
#define AKV_DDSCAPS_PRIMARY 0x40
#define AKV_DDSCAPS_VIDEOMEMORY 0x100
#define AKV_DDPF_FOURCC 0x4
#define AKV_OVER_SHOW 0x4400 /* as MiniMedia: show, dest colour key 0 */
#define AKV_OVER_HIDE 0x20
#define AKV_LOCK_WAITNOTBUSY 0x8
#define AKV_YV12 ((DWORD)'Y' | (DWORD)'V' << 8 | (DWORD)'1' << 16 | (DWORD)'2' << 24)

typedef HRESULT (*akv_fn)(void *, ...);
#define AKV_CALL(obj, slot) ((akv_fn)((void **)*(void **)(obj))[slot])

static int akv_state; /* 0 not set up (yet), 1 overlay up */
static DWORD akv_retry_at; /* after a failed setup: not before this tick */
static int akv_w, akv_h;
static void *akv_dd, *akv_primary, *akv_surf;
static BOOL akv_shown;
static DWORD akv_last_frame, akv_last_black;
static CRITICAL_SECTION akv_cs;
static DWORD akv_refreshes, akv_refresh_us, akv_refresh_max; /* UpdateOverlay calls and their cost */
static DWORD akv_refresh_min = 0xFFFFFFFF; /* min ~ avg: the IPU copy itself; min << avg: vsync waits */

static void akp_pause_stop(void);  /* vpu.c: VPU off, overlay kept */
static void akp_session_end(void); /* vpu.c: VPU off, phone gone */

/* Reverse camera / power-down: while the manual-reset event
   "AKTurbo/VideoPause" is set, nothing is drawn, the VPU is
   stopped and the overlay hidden (kept allocated) so Ford gets the
   display's overlay slot */
static HANDLE akv_pause_ev;
static BOOL akv_paused(void)
{
    if (!akv_pause_ev)
        akv_pause_ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/VideoPause");
    return akv_pause_ev && WaitForSingleObject(akv_pause_ev, 0) == WAIT_OBJECT_0;
}

/* Phone session over (libBoxUSB sets the manual-reset event on Unplugged /
   link closed / link error, resets it on the next Plugged): the overlay must
   not keep the last Android Auto frame over AutoKit's own pages */
static HANDLE akv_nosess_ev;
static BOOL akv_nosession(void)
{
    if (!akv_nosess_ev)
        akv_nosess_ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/NoSession");
    return akv_nosess_ev && WaitForSingleObject(akv_nosess_ev, 0) == WAIT_OBJECT_0;
}

/* akboost's Devices screen is open over AutoKit (akboost/devices.c) */
static HANDLE akv_cover_ev;
static BOOL akv_covered(void)
{
    if (!akv_cover_ev)
        akv_cover_ev = CreateEventW(NULL, TRUE, FALSE, L"AKTurbo/DevicesOpen");
    return akv_cover_ev && WaitForSingleObject(akv_cover_ev, 0) == WAIT_OBJECT_0;
}

static void akv_log(const char *fmt, ...)
{
    char a[300];
    WCHAR w[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a, sizeof(a), fmt, ap);
    va_end(ap);
    _snwprintf(w, 319, L"AKD video out: %hs\r\n", a);
    w[319] = 0;
    OutputDebugStringW(w);
}

/* Every overlay hide/show, with why */
static void akv_vis(const char *what, const char *why)
{
    static int n;
    if (++n <= 300 || n % 20 == 0)
        akv_log("overlay %s: %s (#%d, tick %lu)", what, why, n, GetTickCount());
}

/* Who has the foreground instead of AutoKit */
static void akv_who(char *out, int n)
{
    HWND f = GetForegroundWindow();
    WCHAR cls[48];
    DWORD pid = 0;
    cls[0] = 0;
    if (f) {
        GetClassNameW(f, cls, 47);
        GetWindowThreadProcessId(f, &pid);
    }
    cls[47] = 0;
    _snprintf(out, n, "foreground %08lx class \"%ls\" pid %08lx", (DWORD)f, cls, pid);
    out[n - 1] = 0;
}

static DWORD akv_us(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (DWORD)(t.QuadPart * 1000000 / f.QuadPart);
}

static HWND akv_front(void)
{
    HWND w = FindWindowW(L"AutoPlay", NULL);
    DWORD pid = 0;
    if (!w || !IsWindowVisible(w) || akv_covered())
        return NULL;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId() ? w : NULL;
}

static void akv_release(void **p)
{
    if (*p) {
        AKV_CALL(*p, 2)(*p);
        *p = NULL;
    }
}

/* Paint AutoKit's window black: the colour-keyed overlay shows through it */
static void akv_black(HWND w)
{
    RECT r;
    HDC dc = GetDC(w);
    if (!dc)
        return;
    GetClientRect(w, &r);
    PatBlt(dc, 0, 0, r.right, r.bottom, BLACKNESS);
    ReleaseDC(w, dc);
    akv_last_black = GetTickCount();
}

/* Black level. ddraw_ipu's overlay CSC (DP sync flow, table CSCY2R_A0) lacks
   the -16 luma offset: limited-range video (Android Auto, CarPlay) shows black
   as RGB 19 and lifts every dark grey, where compression blocks then show. */
#define AKV_IOCTL_CSC 0x80002008u
#define AKV_CSC_RETRY_MS 2000
typedef struct { DWORD result, conf, csc0, csc1; } AkvCsc; /* akbtn.c AkbCsc */
static int akv_csc_on;
static int akv_csc_off;
static DWORD akv_csc_seen, akv_csc_retry;

/* FALSE: akbtn.dll not loaded (yet), or one without the IOCTL */
static BOOL akv_csc_io(BOOL ours, AkvCsc *c)
{
    HANDLE h = CreateFileW(L"AKB1:", 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD in = ours, got = 0;
    BOOL ok;
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    ok = DeviceIoControl(h, AKV_IOCTL_CSC, &in, 4, c, sizeof(*c), &got, NULL) && got >= sizeof(*c);
    CloseHandle(h);
    return ok;
}

/* fix: overlay just shown (or still shown: re-check); !fix: being hidden */
static void akv_csc(BOOL fix)
{
    static int unavailable_logged;
    AkvCsc c;
    if (akv_csc_off || (!fix && !akv_csc_on) || (fix && (int)(GetTickCount() - akv_csc_retry) < 0))
        return;
    if (!akv_csc_seen++ && akt_has(GetModuleHandleW(L"avcodec-56.dll"), L"nocsc")) {
        akv_log("colour: nocsc: overlay colour conversion left as the driver sets it");
        akv_csc_off = 1;
        return;
    }
    if (!akv_csc_io(fix, &c)) {
        if (!unavailable_logged++)
            akv_log("colour: akbtn.dll unavailable (%lu); black level not corrected yet", GetLastError());
        akv_csc_retry = GetTickCount() + AKV_CSC_RETRY_MS;
        return;
    }
    if (c.result == 1 || c.result == 2) {
        akv_log("colour: %s; black level left alone (DP_COM_CONF_SYNC %08lx, DP_CSC_SYNC %08lx %08lx)",
                c.result == 2 ? "display driver not the one akbtn.dll knows" : "overlay CSC offsets not Ford's",
                c.conf, c.csc0, c.csc1);
        akv_csc_off = 1;
        return;
    }
    if (c.result == 3 && akv_csc_seen <= 200)
        akv_log("colour: overlay black level %s (DP_COM_CONF_SYNC %08lx, DP_CSC_SYNC %08lx %08lx before)",
                fix ? "corrected" : "back to Ford's", c.conf, c.csc0, c.csc1);
    akv_csc_on = fix;
}

static HRESULT akv_show(void)
{
    RECT dst = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    DWORD fx[7] = { 28, 0, 0, 0, 0, 0, 0 };
    HRESULT r;
    if (akv_paused() || akv_nosession())
        return E_FAIL; /* never take the overlay back while paused / without a phone */
    r = AKV_CALL(akv_surf, 27)(akv_surf, NULL, akv_primary, &dst, AKV_OVER_SHOW, fx);
    if (r >= 0 && !akv_csc_on)
        akv_csc(TRUE);
    return r;
}

static void akv_hide_now(void)
{
    AKV_CALL(akv_surf, 27)(akv_surf, NULL, akv_primary, NULL, AKV_OVER_HIDE, NULL);
    akv_shown = FALSE;
    akv_csc(FALSE);
}

static void akv_refresh(void)
{
    DWORD t0 = akv_us(), us;
    akv_show();
    if ((akv_refreshes & 63) == 63 && akv_csc_on)
        akv_csc(TRUE);
    us = akv_us() - t0;
    akv_refresh_us += us;
    if (us > akv_refresh_max)
        akv_refresh_max = us;
    if (us < akv_refresh_min)
        akv_refresh_min = us;
    akv_refreshes++;
}

static DWORD WINAPI akv_watchdog(LPVOID arg)
{
    int not_front = 0;
    BOOL was_paused = FALSE;
    (void)arg;
    akv_paused();
    for (;;) {
        HWND w;
        BOOL visible, front, paused;
        char who[120];
        if (akv_pause_ev && !akv_paused())
            WaitForSingleObject(akv_pause_ev, 150);
        else
            Sleep(150);
        paused = akv_paused();
        if (paused && !was_paused)
            akv_log("pause seen at tick %lu: VPU stopped, overlay hidden (kept)", GetTickCount());
        was_paused = paused;
        if ((paused || akv_nosession()) && akv_surf && akv_shown) {
            akv_hide_now();
            akv_vis("hidden", paused ? "video paused" : "phone session ended");
        }
        w = FindWindowW(L"AutoPlay", NULL);
        visible = w && IsWindowVisible(w);
        front = visible && akv_front() != NULL;
        who[0] = 0;
        if (visible && !front && not_front >= 1 && akv_shown)
            akv_who(who, sizeof(who));
        EnterCriticalSection(&akv_cs);
        if (paused) {
            akp_pause_stop();
            not_front = 0;
        } else if (akv_nosession()) {
            akp_session_end(); /* DirectDraw kept; the next SPS+IDR restarts the VPU */
            not_front = 0;
        } else if (akv_surf && akv_state == 1) {
            if (!visible) {
                /* Never leave the overlay over Ford's screen */
                if (akv_shown)
                    akv_vis("hidden", "AutoKit window gone");
                akv_hide_now();
                not_front = 0;
            } else if (akv_covered()) {
                if (akv_shown) {
                    akv_vis("hidden", "Devices screen open");
                    akv_hide_now();
                }
                not_front = 0;
            } else if (!front) {
                if (++not_front >= 2) {
                    if (akv_shown) {
                        akv_vis("hidden", "AutoKit not in front");
                        if (who[0])
                            akv_log("  (%s)", who);
                    }
                    akv_hide_now();
                }
            } else {
                not_front = 0;
            }
        }
        LeaveCriticalSection(&akv_cs);
    }
    return 0;
}

/* Once: the lock and the watchdog, and our three DLLs pinned */
static void akv_init_once(void)
{
    static const WCHAR *dlls[] = { L"avcodec-56.dll", L"avutil-54.dll", L"avformat-56.dll" };
    static LONG done;
    WCHAR path[MAX_PATH];
    unsigned i;
    if (InterlockedExchange(&done, 1))
        return;
    for (i = 0; i < sizeof(dlls) / sizeof(*dlls); i++) {
        HMODULE m = GetModuleHandleW(dlls[i]);
        if (m && (!GetModuleFileNameW(m, path, MAX_PATH) || !LoadLibraryW(path)))
            akv_log("could not pin %ls (%lu)", dlls[i], GetLastError());
    }
    InitializeCriticalSection(&akv_cs);
    CloseHandle(CreateThread(NULL, 0, akv_watchdog, NULL, 0, NULL));
}

/* Fill the overlay with black, so no garbage can show before the first picture lands in it */
static void akv_clear(void *s, int h)
{
    DWORD d[27];
    BYTE *p;
    int pitch;

    memset(d, 0, sizeof(d));
    d[0] = 108;
    if (!s || AKV_CALL(s, 19)(s, NULL, d, AKV_LOCK_WAITNOTBUSY, NULL) < 0 || !d[8])
        return;
    p = (BYTE *)d[8];
    pitch = (int)d[4];
    memset(p, 16, pitch * h);                 /* Y */
    memset(p + pitch * h, 128, pitch * h / 2); /* V, U */
    AKV_CALL(s, 26)(s, NULL);
}

/* The YV12 overlay for w x h; akv_state = 1 when up, else tried again after
   3 s (e.g. another overlay held the display's slot). Caller holds akv_cs */
static void akv_setup(int w, int h)
{
    typedef HRESULT (*t_ddc)(void *, void **, void *);
    HMODULE ddraw;
    t_ddc ddc;
    DWORD d[27];
    HRESULT r;

    akv_state = 0;
    akv_retry_at = GetTickCount() + 3000;
    if (!(ddraw = LoadLibraryW(L"ddraw.dll")) || !(ddc = (t_ddc)(void *)GetProcAddressW(ddraw, L"DirectDrawCreate"))) {
        akv_log("no DirectDraw");
        return;
    }
    if ((r = ddc(NULL, &akv_dd, NULL)) < 0 || !akv_dd) {
        akv_log("DirectDrawCreate failed %08lx", (DWORD)r);
        return;
    }
    if (AKV_CALL(akv_dd, 17)(akv_dd, FindWindowW(L"AutoPlay", NULL), 8 /* DDSCL_NORMAL */) < 0)
        AKV_CALL(akv_dd, 17)(akv_dd, FindWindowW(L"AutoPlay", NULL), 0);
    memset(d, 0, sizeof(d));
    d[0] = 108;
    d[1] = AKV_DDSD_CAPS;
    d[25] = AKV_DDSCAPS_PRIMARY;
    if ((r = AKV_CALL(akv_dd, 5)(akv_dd, d, &akv_primary, NULL)) < 0) {
        akv_log("primary surface failed %08lx", (DWORD)r);
        akv_release(&akv_dd);
        return;
    }
    memset(d, 0, sizeof(d));
    d[0] = 108;
    d[1] = AKV_DDSD_CAPS | AKV_DDSD_HEIGHT | AKV_DDSD_WIDTH | AKV_DDSD_PIXELFORMAT;
    d[2] = h;
    d[3] = w;
    d[17] = 32; /* pixel format size */
    d[18] = AKV_DDPF_FOURCC;
    d[19] = AKV_YV12;
    d[20] = 12;
    d[25] = AKV_DDSCAPS_OVERLAY | AKV_DDSCAPS_VIDEOMEMORY;
    if ((r = AKV_CALL(akv_dd, 5)(akv_dd, d, &akv_surf, NULL)) < 0) {
        akv_log("YV12 overlay: %08lx", (DWORD)r);
        goto fail;
    }
    akv_clear(akv_surf, h);
    if ((r = akv_show()) < 0) {
        akv_log("YV12 overlay show: %08lx", (DWORD)r);
        akv_release(&akv_surf);
        goto fail;
    }
    akv_shown = TRUE;
    akv_vis("shown", "overlay created");
    akv_state = 1;
    akv_w = w;
    akv_h = h;
    akv_log("using a YV12 overlay %dx%d", w, h);
    return;
fail:
    akv_log("no display overlay yet; trying again in 3 s");
    akv_release(&akv_primary);
    akv_release(&akv_dd);
}
