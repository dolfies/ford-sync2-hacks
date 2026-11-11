/*
 * vpuprobe.exe - checks whether SYNC 2's i.MX51 VPU can decode AutoKit's
 * H.264 from a normal process. Run from Total Commander on the USB stick;
 * writes vpuprobe.log next to itself.
 *
 * Talks to the VPU kernel driver (VPU1:, vpu.dll) directly, the way
 * Freescale's mx51_vpu_dec_wrapper.dll does (IOCTLs and struct offsets from
 * its disassembly, see syncimg/extracted/REPORT.md). Decodes, in order of
 * availability: aa_video.h264 next to this exe (phone video captured by the
 * libBoxUSB proxy), then AutoKit's own Test.h264. For each stream it logs the
 * header info, per-frame decode time and output info, and a Y checksum of the
 * first frames (compare with FFmpeg's). Also logs the DirectDraw overlay
 * surface layout and physical addresses (for decoding straight into the
 * overlay later) and the copy speed out of VPU memory.
 *
 * The VPU's header parse can block forever if the stream is bad; it runs on
 * a watchdog thread. If the log stops at "GET_INITIAL_INFO", restart SYNC.
 */
#include <windows.h>
#include <stdio.h>

#define IOCTL(fn) (0x220000u | ((fn) << 2))
#define VPU_IS_BUSY IOCTL(0xFA0)
#define VPU_VERSION IOCTL(0xFA1)
#define VPU_ALLOC IOCTL(0xFA2)
#define VPU_FREE IOCTL(0xFA3)
#define VPU_VA2PHYS IOCTL(0xFA4)
#define VPU_DEC_OPEN IOCTL(0xFA5)
#define VPU_DEC_CLOSE IOCTL(0xFA6)
#define VPU_DEC_ESC IOCTL(0xFA7)
#define VPU_DEC_INITIAL_INFO IOCTL(0xFA8)
#define VPU_DEC_REGISTER_FB IOCTL(0xFA9)
#define VPU_DEC_GET_BS IOCTL(0xFAA)
#define VPU_DEC_UPDATE_BS IOCTL(0xFAB)
#define VPU_DEC_START IOCTL(0xFAC)
#define VPU_DEC_OUTPUT IOCTL(0xFAD)
#define VPU_DEC_FLUSH IOCTL(0xFAE)
#define VPU_DEC_CLR_DISP IOCTL(0xFAF)

#define BS_SIZE (512 * 1024)
#define PS_SIZE 0x28000
#define MAX_FB 12

typedef struct { DWORD phys, uva, kva; } PhysMem;
typedef struct { DWORD y, cb, cr, mvcol; } FrameBuffer;

static FILE *g_log;
static HANDLE g_vpu = INVALID_HANDLE_VALUE;
static LARGE_INTEGER g_qpf;

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    if (g_log) {
        vfprintf(g_log, fmt, ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
    va_end(ap);
}

static DWORD us(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (DWORD)(t.QuadPart * 1000000 / g_qpf.QuadPart);
}

static BOOL ioc(DWORD code, void *in, DWORD inn, void *out, DWORD outn)
{
    DWORD got = 0;
    BOOL ok = DeviceIoControl(g_vpu, code, in, inn, out, outn, &got, NULL);
    if (!ok)
        logf_("  IOCTL %08lx failed, error %lu", code, GetLastError());
    return ok;
}

/* Simple calls: in = args, out = u32 RetCode. Returns RetCode (0 = ok). */
static DWORD vcall(DWORD code, DWORD *args, DWORD nargs)
{
    DWORD ret = 0xFFFFFFFF;
    if (!ioc(code, args, nargs * 4, &ret, 4))
        return 0xFFFFFFFF;
    return ret;
}

static BOOL alloc(DWORD size, PhysMem *m)
{
    memset(m, 0, sizeof(*m));
    if (!ioc(VPU_ALLOC, &size, 4, m, sizeof(*m)) || !m->phys || !m->uva) {
        logf_("  ALLOC_PHY_MEM %lu failed (phys %08lx va %08lx)", size, m->phys, m->uva);
        return FALSE;
    }
    return TRUE;
}

static void vfree(PhysMem *m)
{
    if (m->phys)
        ioc(VPU_FREE, m, sizeof(*m), NULL, 0);
    memset(m, 0, sizeof(*m));
}

static DWORD va2phys(const void *va, DWORD size)
{
    DWORD in[2] = { (DWORD)va, size }, phys = 0;
    if (!ioc(VPU_VA2PHYS, in, 8, &phys, 4))
        return 0;
    return phys;
}

/* ---- Annex-B access units ------------------------------------------------ */

typedef struct { const BYTE *p; DWORD n; } Nal;

static int next_nal(const BYTE *d, DWORD len, DWORD *pos, Nal *out)
{
    DWORD i = *pos, s;
    while (i + 3 <= len && !(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1))
        i++;
    if (i + 3 > len)
        return 0;
    s = i; /* start code included (3 bytes; a leading 0 joins the previous NAL's tail) */
    i += 3;
    while (i + 3 <= len && !(d[i] == 0 && d[i + 1] == 0 && (d[i + 2] == 1 || (d[i + 2] == 0 && i + 3 < len && d[i + 3] == 1))))
        i++;
    if (i + 3 > len)
        i = len;
    out->p = d + s;
    out->n = i - s;
    *pos = i;
    return 1;
}

static int nal_type(const Nal *n) { return n->p[3] & 0x1F; }
static int first_slice(const Nal *n) { return n->n > 4 && (n->p[4] & 0x80); } /* first_mb_in_slice == 0 */

/* Splits into access units: offsets into d, AU i = [au[i], au[i+1]). */
static DWORD split_aus(const BYTE *d, DWORD len, DWORD *au, DWORD max)
{
    DWORD pos = 0, n = 0;
    BOOL have_slice = FALSE;
    Nal nal;
    while (n < max && next_nal(d, len, &pos, &nal)) {
        int t = nal_type(&nal);
        BOOL vcl = t == 1 || t == 5;
        if (n == 0 || (have_slice && (!vcl || first_slice(&nal)))) {
            au[n++] = (DWORD)(nal.p - d);
            have_slice = FALSE;
        }
        if (vcl)
            have_slice = TRUE;
    }
    if (n < max)
        au[n] = len;
    return n;
}

/* ---- VPU decode test ------------------------------------------------------ */

typedef struct {
    DWORD h;
    BYTE info[0x84];
    DWORD ret;
    BOOL done;
} InitCall;

static DWORD WINAPI initial_info_thread(LPVOID arg)
{
    InitCall *c = arg;
    memset(c->info, 0, sizeof(c->info));
    if (ioc(VPU_DEC_INITIAL_INFO, &c->h, 4, c->info, sizeof(c->info)))
        c->ret = *(DWORD *)(c->info + 0x80);
    else
        c->ret = 0xFFFFFFFF;
    c->done = TRUE;
    return 0;
}

static DWORD ychecksum(const BYTE *y, DWORD stride, DWORD w, DWORD h)
{
    DWORD s = 0, i, j;
    for (j = 0; j < h; j++)
        for (i = 0; i < w; i++)
            s = s * 31 + y[j * stride + i];
    return s;
}

/* Decodes one stream file. nv12: chroma interleave. Returns TRUE if frames came out. */
static BOOL decode_test(const WCHAR *file, BOOL nv12, BOOL update_per_frame)
{
    HANDLE f, ev = NULL, th;
    BYTE *data = NULL;
    DWORD len = 0, got, nau, *au = NULL, i, w, h, stride, hh, nfb, minfb, slice_kb;
    DWORD op[17], dp[8], oi[0x2D], hd = 0, args[5], r, t0, t1, tsum = 0, tmax = 0, shown = 0, decoded = 0;
    PhysMem bs, ps, slice, fbm[MAX_FB];
    FrameBuffer fb[MAX_FB];
    DWORD bufinfo[2];
    InitCall ic;
    int prev_disp = -1;
    BOOL ok = FALSE;

    memset(&bs, 0, sizeof(bs));
    memset(&ps, 0, sizeof(ps));
    memset(&slice, 0, sizeof(slice));
    memset(fbm, 0, sizeof(fbm));
    f = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE)
        return FALSE;
    len = GetFileSize(f, NULL);
    if (len > 64u << 20)
        len = 64u << 20;
    data = malloc(len + 4);
    if (!data || !ReadFile(f, data, len, &got, NULL) || got != len) {
        CloseHandle(f);
        free(data);
        return FALSE;
    }
    CloseHandle(f);
    au = malloc(sizeof(DWORD) * 20001);
    nau = split_aus(data, len, au, 20000);
    logf_("\n== decode %ls (%lu bytes, %lu access units), %s, %s", file, len, nau, nv12 ? "NV12" : "YV12/I420",
          update_per_frame ? "UPDATE_BITSTREAM per frame" : "per-frame chunkSize only");
    for (i = 0; i < nau && i < 4; i++)
        logf_("  AU %lu: %lu bytes, first NAL type %d", i, au[i + 1] - au[i], data[au[i] + 3] & 0x1F);
    if (nau < 2)
        goto out;

    if (!alloc(BS_SIZE, &bs) || !alloc(PS_SIZE, &ps))
        goto out;
    logf_("  bitstream phys %08lx va %08lx; ps phys %08lx", bs.phys, bs.uva, ps.phys);

    memset(op, 0, sizeof(op));
    op[0] = 0;              /* AVC */
    op[1] = bs.phys;
    op[2] = bs.uva;
    op[3] = BS_SIZE - 1024;
    op[5] = 0;              /* reorderEnable: low-delay */
    op[6] = 1;              /* filePlayEnable: per-frame chunks */
    op[7] = 800;
    op[8] = 480;
    op[12] = ps.phys;
    op[13] = PS_SIZE;
    op[14] = nv12;
    {
        DWORD out[2] = { 0, 0xFFFFFFFF };
        if (!ioc(VPU_DEC_OPEN, op, 0x44, out, 8) || out[1] != 0) {
            logf_("  DEC_OPEN ret %ld", (long)out[1]);
            goto out;
        }
        hd = out[0];
        logf_("  DEC_OPEN ok, handle %08lx", hd);
    }

    /* Headers + first frame for the sequence parse. */
    memcpy((void *)bs.uva, data + au[0], au[1] - au[0]);
    args[0] = hd;
    args[1] = au[1] - au[0];
    r = vcall(VPU_DEC_UPDATE_BS, args, 2);
    logf_("  UPDATE_BITSTREAM %lu = %ld", args[1], (long)r);
    args[1] = 1;
    r = vcall(VPU_DEC_ESC, args, 2);
    logf_("  ESC_SEQ_INIT 1 = %ld", (long)r);
    logf_("  GET_INITIAL_INFO ... (if the log ends here, restart SYNC)");
    memset(&ic, 0, sizeof(ic));
    ic.h = hd;
    th = CreateThread(NULL, 0, initial_info_thread, &ic, 0, NULL);
    if (!th || WaitForSingleObject(th, 5000) != WAIT_OBJECT_0) {
        logf_("  GET_INITIAL_INFO HUNG (5 s). The VPU may stay locked until SYNC restarts.");
        hd = 0; /* don't touch it again */
        goto out;
    }
    CloseHandle(th);
    args[1] = 0;
    vcall(VPU_DEC_ESC, args, 2);
    {
        DWORD *ii = (DWORD *)ic.info;
        logf_("  GET_INITIAL_INFO ret %ld: %lux%lu fps %lu crop %lu (%lu,%lu,%lu,%lu) minFB %lu bufDelay %lu worstSlice %lu KB",
              (long)ic.ret, ii[0], ii[1], ii[2], ii[3], ii[4], ii[5], ii[6], ii[7], ii[12], ii[13], ii[15]);
        for (i = 0; i < 0x80 / 4; i += 8)
            logf_("    +%02lx: %08lx %08lx %08lx %08lx %08lx %08lx %08lx %08lx", i * 4, ii[i], ii[i + 1], ii[i + 2],
                  ii[i + 3], ii[i + 4], ii[i + 5], ii[i + 6], ii[i + 7]);
        if (ic.ret != 0)
            goto out;
        w = ii[0];
        h = ii[1];
        minfb = ii[12];
        slice_kb = ii[15] ? ii[15] : 512;
    }
    stride = (w + 15) & ~15u;
    hh = (h + 15) & ~15u;
    nfb = minfb + 2;
    if (nfb > MAX_FB)
        nfb = MAX_FB;
    for (i = 0; i < nfb; i++) {
        DWORD ysz = stride * hh;
        if (!alloc(ysz * 3 / 2 + ysz / 4, &fbm[i]))
            goto out;
        fb[i].y = fbm[i].phys;
        fb[i].cb = fbm[i].phys + ysz;
        fb[i].cr = nv12 ? fb[i].cb : fbm[i].phys + ysz + ysz / 4;
        fb[i].mvcol = fbm[i].phys + ysz * 3 / 2;
    }
    if (!alloc(slice_kb * 1024, &slice))
        goto out;
    bufinfo[0] = slice.phys;
    bufinfo[1] = slice_kb * 1024;
    args[0] = hd;
    args[1] = (DWORD)fb;
    args[2] = nfb;
    args[3] = stride;
    args[4] = (DWORD)bufinfo;
    r = vcall(VPU_DEC_REGISTER_FB, args, 5);
    logf_("  REGISTER_FRAME_BUF %lu x stride %lu = %ld", nfb, stride, (long)r);
    if (r != 0)
        goto out;

    ev = CreateEventW(NULL, FALSE, FALSE, L"Vpu PIC Run Command");
    logf_("  completion event %s", GetLastError() == ERROR_ALREADY_EXISTS ? "exists (driver created it)" : "NEW (driver may not signal it)");

    for (i = 0; i < nau; i++) {
        DWORD n = au[i + 1] - au[i];
        DWORD wr;
        if (n > BS_SIZE - 1024) {
            logf_("  AU %lu too big (%lu)", i, n);
            continue;
        }
        if (i > 0 || !update_per_frame)
            memcpy((void *)bs.uva, data + au[i], n);
        if (update_per_frame && i > 0) {
            args[0] = hd;
            args[1] = n;
            vcall(VPU_DEC_UPDATE_BS, args, 2);
        }
        memset(dp, 0, sizeof(dp));
        dp[5] = n; /* chunkSize */
        args[0] = hd;
        args[1] = (DWORD)dp;
        t0 = us();
        r = vcall(VPU_DEC_START, args, 2);
        if (r != 0) {
            logf_("  AU %lu: START_ONE_FRAME = %ld", i, (long)r);
            if (i > 5 && !decoded)
                break;
            continue;
        }
        wr = ev ? WaitForSingleObject(ev, 500) : WAIT_TIMEOUT;
        memset(oi, 0, sizeof(oi));
        ioc(VPU_DEC_OUTPUT, &hd, 4, oi, 0xB4);
        t1 = us();
        tsum += t1 - t0;
        if (t1 - t0 > tmax)
            tmax = t1 - t0;
        if ((int)oi[1] >= 0)
            decoded++;
        if (i < 12 || (int)oi[0] < -1)
            logf_("  AU %lu (%lu B): %lu us%s, ret %ld disp %ld dec %ld type %lu errMB %lu success %lu ps %lu slice %lu size %lux%lu",
                  i, n, t1 - t0, wr == WAIT_OBJECT_0 ? "" : " (event timeout)", (long)oi[0x2C], (long)oi[0], (long)oi[1],
                  oi[2], oi[3], oi[9], oi[7], oi[8], oi[0x27], oi[0x26]);
        if ((int)oi[0] >= 0 && (int)oi[0] < (int)nfb) {
            DWORD idx = oi[0];
            if (shown < 6) {
                DWORD c0 = us(), cs = ychecksum((BYTE *)fbm[idx].uva, stride, w < 800 ? w : 800, h < 480 ? h : 480);
                logf_("    frame %lu (AU %lu) in buffer %lu: Y checksum %08lx (read %lu us, uncached)", shown, i, idx, cs, us() - c0);
            }
            shown++;
            if (prev_disp >= 0) {
                args[0] = hd;
                args[1] = (DWORD)prev_disp;
                vcall(VPU_DEC_CLR_DISP, args, 2);
            }
            prev_disp = (int)idx;
        }
    }
    logf_("  RESULT: %lu AUs, %lu decoded, %lu shown, decode avg %lu us max %lu us", nau, decoded, shown,
          nau ? tsum / nau : 0, tmax);
    ok = shown > 0;

    if (shown && prev_disp >= 0) {
        /* Copy speed out of VPU memory (uncached) into normal memory. */
        BYTE *tmp = malloc(stride * hh);
        if (tmp) {
            DWORD c0 = us();
            memcpy(tmp, (void *)fbm[prev_disp].uva, stride * hh);
            logf_("  copy one Y plane (%lu KB) from VPU memory: %lu us", stride * hh / 1024, us() - c0);
            free(tmp);
        }
    }
out:
    if (hd) {
        r = vcall(VPU_DEC_CLOSE, &hd, 1);
        logf_("  DEC_CLOSE = %ld", (long)r);
    }
    if (ev)
        CloseHandle(ev);
    for (i = 0; i < MAX_FB; i++)
        vfree(&fbm[i]);
    vfree(&slice);
    vfree(&ps);
    vfree(&bs);
    free(au);
    free(data);
    return ok;
}

/* ---- DirectDraw overlay layout ------------------------------------------- */

typedef HRESULT (*dd_fn)(void *, ...);
#define DDCALL(obj, slot) ((dd_fn)((void **)*(void **)(obj))[slot])

static HRESULT CALLBACK attached_cb(void *surf, void *desc, void *ctx)
{
    (void)desc;
    if (!*(void **)ctx) {
        *(void **)ctx = surf;
        return 0;
    }
    DDCALL(surf, 2)(surf);
    return 1;
}

static void surface_report(const char *what, void *s, DWORD h)
{
    DWORD d[27];
    memset(d, 0, sizeof(d));
    d[0] = 108;
    if (DDCALL(s, 19)(s, NULL, d, 8, NULL) < 0) {
        logf_("  %s: Lock failed", what);
        return;
    }
    {
        BYTE *va = (BYTE *)d[8];
        DWORD pitch = d[4], ysz = pitch * h;
        DWORD p0 = va2phys(va, 1), p1 = va2phys(va + ysz - 1, 1), pv = va2phys(va + ysz, 1),
              pu = va2phys(va + ysz + ysz / 4, 1), pend = va2phys(va + ysz * 3 / 2 - 1, 1);
        logf_("  %s: va %08lx pitch %lu, phys Y %08lx (Y end %08lx, %s) V %08lx U %08lx end %08lx (%s)", what,
              (DWORD)va, pitch, p0, p1, p1 == p0 + ysz - 1 ? "contiguous" : "NOT contiguous", pv, pu, pend,
              pend == p0 + ysz * 3 / 2 - 1 ? "whole frame contiguous" : "planes not contiguous");
    }
    DDCALL(s, 26)(s, NULL);
}

static void overlay_report(void)
{
    typedef HRESULT (*t_ddc)(void *, void **, void *);
    HMODULE ddraw = LoadLibraryW(L"ddraw.dll");
    t_ddc ddc = ddraw ? (t_ddc)(void *)GetProcAddressW(ddraw, L"DirectDrawCreate") : NULL;
    void *dd = NULL, *front = NULL, *back = NULL, *back2 = NULL;
    DWORD d[27];
    HRESULT r;
    HDC dc;
    int esc = 0x1870F;

    logf_("\n== DirectDraw overlay layout");
    dc = GetDC(NULL);
    logf_("  ExtEscape QUERYESCSUPPORT 0x1870F (cache mode) = %d", ExtEscape(dc, 8, 4, (LPCSTR)&esc, 0, NULL));
    ReleaseDC(NULL, dc);
    if (!ddc || ddc(NULL, &dd, NULL) < 0 || !dd) {
        logf_("  no DirectDraw");
        return;
    }
    DDCALL(dd, 17)(dd, NULL, 8);
    memset(d, 0, sizeof(d));
    d[0] = 108;
    d[1] = 0x1 | 0x2 | 0x4 | 0x1000 | 0x20;
    d[2] = 480;
    d[3] = 800;
    d[6] = 2;
    d[17] = 32;
    d[18] = 4;
    d[19] = 'Y' | 'V' << 8 | '1' << 16 | (DWORD)'2' << 24;
    d[20] = 12;
    d[25] = 0x10 | 0x4 | 0x100;
    r = DDCALL(dd, 5)(dd, d, &front, NULL);
    logf_("  YV12 overlay flip chain (2 back buffers): %08lx", (DWORD)r);
    if (r >= 0 && front) {
        DDCALL(front, 5)(front, &back, attached_cb);
        surface_report("front", front, 480);
        if (back) {
            surface_report("back", back, 480);
            r = DDCALL(front, 7)(front, NULL, 0xA);
            logf_("  Flip = %08lx; after flip:", (DWORD)r);
            surface_report("front", front, 480);
            surface_report("back", back, 480);
            DDCALL(back, 5)(back, &back2, attached_cb);
            if (back2)
                surface_report("back's attached", back2, 480);
        }
    }
    if (back2)
        DDCALL(back2, 2)(back2);
    if (back)
        DDCALL(back, 2)(back);
    if (front)
        DDCALL(front, 2)(front);
    /* Offscreen YV12 like Freescale's wrapper. */
    memset(d, 0, sizeof(d));
    d[0] = 108;
    d[1] = 0x1 | 0x2 | 0x4 | 0x1000;
    d[2] = 480;
    d[3] = 800;
    d[17] = 32;
    d[18] = 4;
    d[19] = 'Y' | 'V' << 8 | '1' << 16 | (DWORD)'2' << 24;
    d[20] = 12;
    d[25] = 0x100;
    front = NULL;
    r = DDCALL(dd, 5)(dd, d, &front, NULL);
    logf_("  YV12 offscreen video-memory surface: %08lx", (DWORD)r);
    if (r >= 0 && front) {
        surface_report("offscreen", front, 480);
        DDCALL(front, 2)(front);
    }
    DDCALL(dd, 2)(dd);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show)
{
    WCHAR self[MAX_PATH], path[MAX_PATH], *sl;
    DWORD v = 0, busy = 0;
    BOOL any = FALSE;
    static const WCHAR *const autokit_test = L"\\SyncExtendedPack\\Apps\\Media\\AutoKit\\Test.h264";

    (void)inst; (void)prev; (void)cmd; (void)show;
    /* One at a time: several copies fight over the VPU (and a slow start
       invites tapping it again). */
    CreateMutexW(NULL, TRUE, L"AutoKitTurbo.vpuprobe");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(NULL, L"vpuprobe is already running - wait for its \"done\" message.", L"vpuprobe",
                    MB_OK | MB_TOPMOST);
        return 0;
    }
    QueryPerformanceFrequency(&g_qpf);
    GetModuleFileNameW(NULL, self, MAX_PATH);
    if ((sl = wcsrchr(self, L'\\')) != NULL)
        *sl = 0;
    _snwprintf(path, MAX_PATH, L"%s\\vpuprobe.log", self);
    g_log = _wfopen(path, L"w");
    logf_("vpuprobe: SYNC 2 VPU hardware decode probe");

    g_vpu = CreateFileW(L"VPU1:", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                        0x10000000, NULL);
    if (g_vpu == INVALID_HANDLE_VALUE) {
        logf_("open VPU1: failed, error %lu", GetLastError());
        MessageBoxW(NULL, L"VPU driver not available - see vpuprobe.log", L"vpuprobe", MB_OK | MB_TOPMOST);
        return 1;
    }
    ioc(VPU_VERSION, NULL, 0, &v, 4);
    ioc(VPU_IS_BUSY, NULL, 0, &busy, 4);
    logf_("VPU1: open; firmware version %lu.%lu.%lu (raw %08lx), busy %lu", (v >> 12) & 15, (v >> 8) & 15, v & 255, v,
          busy);
    {
        PhysMem m;
        if (alloc(1 << 20, &m)) {
            BYTE *tmp = malloc(1 << 20);
            DWORD t0 = us();
            if (tmp) {
                memcpy(tmp, (void *)m.uva, 1 << 20);
                logf_("ALLOC_PHY_MEM 1 MB: phys %08lx va %08lx kva %08lx; uncached read %lu MB/s", m.phys, m.uva, m.kva,
                      (DWORD)(1000000ull / ((us() - t0) | 1)));
                free(tmp);
            }
            vfree(&m);
        }
    }

    _snwprintf(path, MAX_PATH, L"%s\\aa_video.h264", self);
    if (GetFileAttributesW(path) != 0xFFFFFFFF) {
        any |= decode_test(path, FALSE, FALSE);
        if (!any)
            any |= decode_test(path, FALSE, TRUE);
        decode_test(path, TRUE, FALSE);
    } else {
        logf_("\n(no aa_video.h264 next to vpuprobe.exe - run AutoKit with debug logging on to capture one)");
    }
    if (GetFileAttributesW(autokit_test) != 0xFFFFFFFF) {
        BOOL ok = decode_test(autokit_test, FALSE, FALSE);
        if (!ok)
            ok = decode_test(autokit_test, FALSE, TRUE);
        any |= ok;
    }
    overlay_report();
    CloseHandle(g_vpu);
    logf_("\ndone: hardware decode %s", any ? "WORKS" : "did not produce frames");
    if (g_log)
        fclose(g_log);
    MessageBoxW(NULL, any ? L"VPU decode works. Bring back vpuprobe.log." : L"Done - bring back vpuprobe.log.",
                L"vpuprobe", MB_OK | MB_TOPMOST);
    return 0;
}
