/*
 * H.264 on SYNC 2's i.MX51 VPU.
 */

#define AKP_IOCTL(fn) (0x220000u | ((fn) << 2))
#define AKP_ALLOC AKP_IOCTL(0xFA2)
#define AKP_FREE AKP_IOCTL(0xFA3)
#define AKP_VA2PHYS AKP_IOCTL(0xFA4)
#define AKP_DEC_OPEN AKP_IOCTL(0xFA5)
#define AKP_DEC_CLOSE AKP_IOCTL(0xFA6)
#define AKP_DEC_ESC AKP_IOCTL(0xFA7)
#define AKP_DEC_INITIAL_INFO AKP_IOCTL(0xFA8)
#define AKP_DEC_REGISTER_FB AKP_IOCTL(0xFA9)
#define AKP_DEC_UPDATE_BS AKP_IOCTL(0xFAB)
#define AKP_DEC_START AKP_IOCTL(0xFAC)
#define AKP_DEC_OUTPUT AKP_IOCTL(0xFAD)
#define AKP_DEC_CLR_DISP AKP_IOCTL(0xFAF)
#define AKP_DEC_GIVE_COMMAND AKP_IOCTL(0xFB0)
/* vpu_DecGiveCommand (vpu.dll c160d0a0) */
#define AKP_CMD_ENABLE_ROTATION 0
#define AKP_CMD_SET_ROTATION_ANGLE 5
#define AKP_CMD_SET_ROTATOR_OUTPUT 6
#define AKP_CMD_SET_ROTATOR_STRIDE 7

#define AKP_BS_SIZE (512 * 1024)
#define AKP_PS_SIZE 0x28000
#define AKP_MAX_FB 10
#define AKP_SLOW_US 100000

typedef struct { DWORD phys, uva, kva; } AkpMem;

static int akp_state;     /* 0 closed, 1 opened (waiting for SPS+IDR), 2 decoding, -1 wedged */
static DWORD akp_retry_at; /* after a failure: not before this tick */
static int akp_fails;
static HANDLE akp_dev = INVALID_HANDLE_VALUE, akp_ev;
static DWORD akp_hd, akp_w, akp_h;
static AkpMem akp_bs, akp_ps, akp_slice, akp_fbm[AKP_MAX_FB];
static void *akp_fbs[AKP_MAX_FB], *akp_slices; /* the same, as DirectDraw surfaces */
static BOOL akp_exiting;
static DWORD akp_fb[AKP_MAX_FB][4]; /* FrameBuffer {Y, Cb, Cr, MvCol} physical */
static DWORD akp_bufinfo[2];
static int akp_nfb, akp_prev_disp = -1, akp_errs, akp_hung;
static DWORD akp_t_dec, akp_t_show, akp_n, akp_frames;
static DWORD akp_sec_t, akp_sec_dec, akp_sec_pics, akp_sec_ref, akp_sec_wait, akp_t_wait;
static HANDLE akp_ref_go, akp_ref_idle; /* refresh thread: picture ready / no refresh in flight */
static int akp_ref_sync;                /* no refresh thread: refresh on the decode thread */

static BOOL akp_ioc(DWORD code, void *in, DWORD nin, void *out, DWORD nout)
{
    DWORD got = 0;
    return DeviceIoControl(akp_dev, code, in, nin, out, nout, &got, NULL);
}

/* Calls whose output is just the u32 RetCode; 0 = ok. */
static DWORD akp_call(DWORD code, DWORD *args, DWORD n)
{
    DWORD ret = 0xFFFFFFFF;
    if (!akp_ioc(code, args, n * 4, &ret, 4))
        return 0xFFFFFFFF;
    return ret;
}

static BOOL akp_alloc(DWORD size, AkpMem *m)
{
    memset(m, 0, sizeof(*m));
    return akp_ioc(AKP_ALLOC, &size, 4, m, sizeof(*m)) && m->phys && m->uva;
}

static void akp_free(AkpMem *m)
{
    if (m->phys)
        akp_ioc(AKP_FREE, m, sizeof(*m), NULL, 0);
    memset(m, 0, sizeof(*m));
}

static DWORD akp_va2phys(const void *va)
{
    DWORD in[2] = { (DWORD)va, 1 }, phys = 0;
    return akp_ioc(AKP_VA2PHYS, in, 8, &phys, 4) ? phys : 0;
}

static void akp_close(void)
{
    int i;
    if (akp_hung)
        return; /* the driver still holds the instance and its buffers */
    akp_prev_disp = -1;
    if (akp_hd)
        akp_call(AKP_DEC_CLOSE, &akp_hd, 1);
    akp_hd = 0;
    for (i = 0; i < AKP_MAX_FB; i++) {
        akp_free(&akp_fbm[i]);
        if (!akp_exiting) /* at exit DirectDraw may be gone; the process takes them */
            akv_release(&akp_fbs[i]);
    }
    akp_free(&akp_slice);
    if (!akp_exiting)
        akv_release(&akp_slices);
    akp_free(&akp_ps);
    akp_free(&akp_bs);
    if (akp_ev)
        CloseHandle(akp_ev);
    akp_ev = NULL;
    if (akp_dev != INVALID_HANDLE_VALUE)
        CloseHandle(akp_dev);
    akp_dev = INVALID_HANDLE_VALUE;
}

/* Ask the dongle for a keyframe (the VPU can only start on one). */
static void akp_request_keyframe(void)
{
    typedef void (*t_send)(DWORD);
    t_send fn = (t_send)(void *)GetProcAddressW(GetModuleHandleW(L"libBoxUSB.dll"), L"akb_send_command");
    if (fn)
        fn(12);
}

static void akp_at_exit(void)
{
    akp_exiting = TRUE;
    akp_close();
}

/* Something went wrong: close the VPU and start again from the next keyframe
   (asked for at once if it was decoding), not before 2 s; longer after
   repeated failures (up to 30 s): asking the phone for a keyframe makes
   Android Auto reset its whole screen, which upsets the audio too */
static void akp_off(const char *why, DWORD code)
{
    BOOL was_running = akp_state == 2;
    DWORD wait;
    if (++akp_fails <= 30)
        akv_log("VPU stopped: %s (%ld); starting again on the next keyframe", why, (long)code);
    akp_close();
    if (akp_state >= 0)
        akp_state = 0;
    wait = 2000u << (akp_fails < 5 ? akp_fails - 1 : 4);
    akp_retry_at = GetTickCount() + (wait < 30000 ? wait : 30000);
    if (was_running)
        akp_request_keyframe();
}

/* Annex-B scan */
static void akp_nals(const BYTE *p, int n, BOOL *sps, BOOL *pps, BOOL *idr)
{
    int i;
    *sps = *pps = *idr = FALSE;
    for (i = 0; i + 3 < n; i++)
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            int t = p[i + 3] & 0x1F;
            if (t == 7)
                *sps = TRUE;
            else if (t == 8)
                *pps = TRUE;
            else if (t == 5)
                *idr = TRUE;
            i += 3;
        }
}

static BOOL akp_open(void)
{
    DWORD op[17], out[2] = { 0, 0xFFFFFFFF };

    akp_dev = CreateFileW(L"VPU1:", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                          OPEN_EXISTING, 0x10000000 /* as Freescale's wrapper */, NULL);
    if (akp_dev == INVALID_HANDLE_VALUE) {
        akp_off("VPU1: not available", GetLastError());
        return FALSE;
    }
    if (!akp_alloc(AKP_BS_SIZE, &akp_bs) || !akp_alloc(AKP_PS_SIZE, &akp_ps)) {
        akp_off("VPU memory allocation failed", 0);
        return FALSE;
    }
    memset(op, 0, sizeof(op));
    op[0] = 0;                    /* AVC */
    op[1] = akp_bs.phys;
    op[2] = akp_bs.uva;
    op[3] = AKP_BS_SIZE - 1024;
    op[5] = 0;                    /* reorderEnable: AA streams are low-delay */
    op[6] = 1;                    /* filePlayEnable: per-frame chunks */
    op[7] = 800;
    op[8] = 480;
    op[12] = akp_ps.phys;
    op[13] = AKP_PS_SIZE;
    op[14] = 0;                   /* planar output */
    if (!akp_ioc(AKP_DEC_OPEN, op, 0x44, out, 8) || out[1] != 0 || !out[0]) {
        akp_off("DEC_OPEN failed", out[1]);
        return FALSE;
    }
    akp_hd = out[0];
    /* The driver's IRQ thread signals this named auto-reset event when a
       picture is done (it exists already once the driver has run). */
    akp_ev = CreateEventW(NULL, FALSE, FALSE, L"Vpu PIC Run Command");
    akp_state = 1;
    return TRUE;
}

typedef struct {
    DWORD h, ret;
    DWORD info[0x84 / 4];
} AkpInit;

static DWORD WINAPI akp_init_thread(LPVOID arg)
{
    AkpInit *c = arg;
    if (akp_ioc(AKP_DEC_INITIAL_INFO, &c->h, 4, c->info, sizeof(c->info)))
        c->ret = c->info[0x80 / 4];
    else
        c->ret = 0xFFFFFFFE;
    return 0;
}

/* Overlay surface memory as rotator output: physical Y/U/V of the YV12
   overlay, which must be one contiguous block. */
static BOOL akp_overlay_target(DWORD *fb, DWORD *stride)
{
    DWORD d[27], ysz, p0, pend;
    HRESULT r;

    if (akv_state == 0 && (int)(GetTickCount() - akv_retry_at) >= 0)
        akv_setup(akp_w, akp_h);
    if (akv_state != 1 || akv_w != (int)akp_w || akv_h != (int)akp_h)
        return FALSE;
    memset(d, 0, sizeof(d));
    d[0] = 108;
    if ((r = AKV_CALL(akv_surf, 19)(akv_surf, NULL, d, AKV_LOCK_WAITNOTBUSY, NULL)) < 0 || !d[8])
        return FALSE;
    ysz = d[4] * akp_h;
    p0 = akp_va2phys((BYTE *)d[8]);
    pend = akp_va2phys((BYTE *)d[8] + ysz * 3 / 2 - 1);
    AKV_CALL(akv_surf, 26)(akv_surf, NULL);
    akv_log("VPU target: overlay va %08lx pitch %lu phys %08lx..%08lx", d[8], d[4], p0, pend);
    if (!p0 || pend != p0 + ysz * 3 / 2 - 1 || (d[4] & 7) || d[4] < akp_w)
        return FALSE;
    fb[0] = p0;                  /* Y */
    fb[1] = p0 + ysz + ysz / 4;  /* Cb = U, after V in YV12 */
    fb[2] = p0 + ysz;            /* Cr = V */
    fb[3] = 0;
    *stride = d[4];
    return TRUE;
}

/* size bytes of physically contiguous memory the CPU never touches: a
   surface in DirectDraw video memory (Freescale's wrapper: YV12, caps
   VIDEOMEMORY), else the VPU driver's AllocPhysMem. Physical address, or 0. */
static DWORD akp_vmem(void **surf, AkpMem *m, DWORD size, BOOL *video)
{
    DWORD d[27], rows = ((size + akp_w * 3 / 2 - 1) / (akp_w * 3 / 2) + 15) & ~15u, p0, pend;

    *video = FALSE;
    if (akv_dd) {
        memset(d, 0, sizeof(d));
        d[0] = 108;
        d[1] = AKV_DDSD_CAPS | AKV_DDSD_HEIGHT | AKV_DDSD_WIDTH | AKV_DDSD_PIXELFORMAT;
        d[2] = rows;
        d[3] = akp_w;
        d[17] = 32;
        d[18] = AKV_DDPF_FOURCC;
        d[19] = AKV_YV12;
        d[20] = 12;
        d[25] = AKV_DDSCAPS_VIDEOMEMORY;
        if (AKV_CALL(akv_dd, 5)(akv_dd, d, surf, NULL) >= 0 && *surf) {
            memset(d, 0, sizeof(d));
            d[0] = 108;
            if (AKV_CALL(*surf, 19)(*surf, NULL, d, AKV_LOCK_WAITNOTBUSY, NULL) >= 0 && d[8]) {
                p0 = akp_va2phys((BYTE *)d[8]);
                pend = akp_va2phys((BYTE *)d[8] + size - 1);
                AKV_CALL(*surf, 26)(*surf, NULL);
                if (p0 && !(p0 & 7) && d[4] >= akp_w && d[4] * rows * 3 / 2 >= size && pend == p0 + size - 1) {
                    *video = TRUE;
                    return p0;
                }
            }
            akv_release(surf);
        }
    }
    return akp_alloc(size, m) ? m->phys : 0;
}

/* First SPS+IDR packet: header parse (watchdog), frame buffers, rotator. */
static BOOL akp_start_sequence(const BYTE *pkt, int n)
{
    DWORD args[5], r, out_fb[4], stride, angle = 0, i, ysz, minfb, slice_kb, ph;
    int nvid = 0;
    BOOL video;
    AkpInit *c;
    HANDLE th;

    memcpy((void *)akp_bs.uva, pkt, n);
    args[0] = akp_hd;
    args[1] = n;
    if ((r = akp_call(AKP_DEC_UPDATE_BS, args, 2)) != 0) {
        akp_off("UPDATE_BITSTREAM failed", r);
        return FALSE;
    }
    args[1] = 1; /* escape on an empty bitstream instead of waiting forever */
    akp_call(AKP_DEC_ESC, args, 2);
    c = calloc(1, sizeof(*c)); /* leaked on purpose if the parse hangs */
    if (!c) {
        akp_off("out of memory", 0);
        return FALSE;
    }
    c->h = akp_hd;
    c->ret = 0xFFFFFFFD;
    if (!(th = CreateThread(NULL, 0, akp_init_thread, c, 0, NULL))) {
        free(c);
        akp_off("thread", 0);
        return FALSE;
    }
    if (WaitForSingleObject(th, 1500) != WAIT_OBJECT_0) {
        /* The driver holds its lock and our buffers while parsing: leave
           everything as it is (leaked) and never touch the VPU again. */
        CloseHandle(th);
        akp_state = -1;
        akp_hung = 1;
        akv_log("VPU header parse hung: no video until AutoKit restarts (the VPU may stay busy until SYNC restarts)");
        return FALSE;
    }
    CloseHandle(th);
    args[1] = 0;
    akp_call(AKP_DEC_ESC, args, 2);
    r = c->ret;
    akp_w = c->info[0];
    akp_h = c->info[1];
    minfb = c->info[0x30 / 4];
    slice_kb = c->info[0x3C / 4] ? c->info[0x3C / 4] : 512;
    free(c);
    akv_log("VPU header: ret %ld, %lux%lu, min %lu frame buffers", (long)r, akp_w, akp_h, minfb);
    if (r != 0 || akp_w < 64 || akp_h < 64 || akp_w > 1920 || akp_h > 1088 || (akp_w & 15) || (akp_h & 15)) {
        akp_off("unsupported stream header", r);
        return FALSE;
    }
    if (!akp_overlay_target(out_fb, &stride)) {
        akp_off("no contiguous YV12 overlay to decode into yet", akv_state);
        return FALSE;
    }
    if (minfb < 1 || minfb > AKP_MAX_FB) {
        akp_off("unsupported frame buffer count", minfb);
        return FALSE;
    }
    /* minFrameBufferCount + 2 as Freescale's wrapper; the minimum will do */
    akp_nfb = (int)minfb + 2 > AKP_MAX_FB ? AKP_MAX_FB : (int)minfb + 2;
    ysz = akp_w * akp_h;
    for (i = 0; i < (DWORD)akp_nfb; i++) {
        if (!(ph = akp_vmem(&akp_fbs[i], &akp_fbm[i], ysz * 3 / 2 + ysz / 4, &video))) {
            if (i < minfb) {
                akp_off("frame buffer allocation failed", i);
                return FALSE;
            }
            akp_nfb = (int)i;
            break;
        }
        nvid += video;
        akp_fb[i][0] = ph;
        akp_fb[i][1] = ph + ysz;
        akp_fb[i][2] = ph + ysz + ysz / 4;
        akp_fb[i][3] = ph + ysz * 3 / 2;
    }
    if (!(ph = akp_vmem(&akp_slices, &akp_slice, slice_kb * 1024, &video))) {
        akp_off("slice buffer allocation failed", 0);
        return FALSE;
    }
    akp_bufinfo[0] = ph;
    akp_bufinfo[1] = slice_kb * 1024;
    args[0] = akp_hd;
    args[1] = (DWORD)akp_fb;
    args[2] = akp_nfb;
    args[3] = akp_w;
    args[4] = (DWORD)akp_bufinfo;
    if ((r = akp_call(AKP_DEC_REGISTER_FB, args, 5)) != 0) {
        akp_off("REGISTER_FRAME_BUF failed", r);
        return FALSE;
    }
    /* Post-processor output = the overlay: angle 0, overlay stride. */
    args[0] = akp_hd;
    args[1] = AKP_CMD_SET_ROTATOR_OUTPUT;
    args[2] = (DWORD)out_fb;
    if ((r = akp_call(AKP_DEC_GIVE_COMMAND, args, 3)) == 0) {
        args[1] = AKP_CMD_SET_ROTATOR_STRIDE;
        args[2] = (DWORD)&stride;
        r = akp_call(AKP_DEC_GIVE_COMMAND, args, 3);
    }
    if (r == 0) {
        args[1] = AKP_CMD_SET_ROTATION_ANGLE;
        args[2] = (DWORD)&angle;
        r = akp_call(AKP_DEC_GIVE_COMMAND, args, 3);
    }
    if (r == 0) {
        args[1] = AKP_CMD_ENABLE_ROTATION;
        args[2] = 0;
        r = akp_call(AKP_DEC_GIVE_COMMAND, args, 3);
    }
    if (r != 0) {
        akp_off("rotator setup failed", r);
        return FALSE;
    }
    akv_log("VPU decoding %lux%lu straight into the overlay (%d frame buffers, %d in video memory; slice buffer in %s)",
            akp_w, akp_h, akp_nfb, nvid, video ? "video memory" : "system memory");
    akp_state = 2;
    akp_fails = 0;
    return TRUE;
}

/* One access unit already at the start of the bitstream buffer. Returns 1
   if a picture was put on screen, 0 if none came out, -1 on failure */
static int akp_run(int n, DWORD *dec_us)
{
    DWORD args[2], dp[8], oi[0xB4 / 4], r, w, t0 = akv_us();
    int disp;

    memset(dp, 0, sizeof(dp));
    dp[5] = n; /* chunkSize */
    args[0] = akp_hd;
    args[1] = (DWORD)dp;
    if ((r = akp_call(AKP_DEC_START, args, 2)) != 0) {
        akp_off("START_ONE_FRAME failed", r);
        return -1;
    }
    /* Normally 10-15 ms. The driver keeps its lock until GET_OUTPUT_INFO,
       so on a slow picture keep waiting rather than abandon the decoder */
    w = akp_ev ? WaitForSingleObject(akp_ev, 200) : WAIT_TIMEOUT;
    if (w != WAIT_OBJECT_0 && akp_ev)
        w = WaitForSingleObject(akp_ev, 1000);
    memset(oi, 0, sizeof(oi));
    if (!akp_ioc(AKP_DEC_OUTPUT, &akp_hd, 4, oi, sizeof(oi)) || oi[0xB0 / 4] != 0) {
        akp_off("GET_OUTPUT_INFO failed", oi[0xB0 / 4]);
        return -1;
    }
    *dec_us = akv_us() - t0;
    if (w != WAIT_OBJECT_0) {
        akp_off("picture didn't finish within 1.2 s", 0);
        return -1;
    }
    if (oi[0x98 / 4] && (oi[0x98 / 4] != akp_h || oi[0x9C / 4] != akp_w)) {
        akp_off("video size changed", oi[0x9C / 4] << 16 | oi[0x98 / 4]);
        return -1;
    }
    if (!oi[0x24 / 4] || oi[0x0C / 4]) {
        if (++akp_errs <= 10)
            akv_log("VPU picture: success %lu, %lu bad macroblocks", oi[0x24 / 4], oi[0x0C / 4]);
    }
    disp = (int)oi[0];
    if (disp < 0 || disp >= akp_nfb)
        return 0;
    if (akp_prev_disp >= 0) {
        DWORD c[2] = { akp_hd, (DWORD)akp_prev_disp };
        akp_call(AKP_DEC_CLR_DISP, c, 2);
    }
    akp_prev_disp = disp;
    return 1;
}

/* Phone session ended: close the VPU. Caller holds akv_cs */
static void akp_session_end(void)
{
    if (akp_state > 0) {
        akp_close();
        akp_state = 0;
        akv_log("VPU closed: phone session ended");
    }
}

/* Reverse camera / power-down: stop the VPU writing. Caller holds
   akv_cs. Restarts on the next SPS+IDR into the same overlay */
static void akp_pause_stop(void)
{
    if (akp_state > 0) {
        akp_close();
        akp_state = 0;
        akv_log("video paused: VPU stopped, overlay %s", akv_shown ? "still shown" : "hidden, kept");
    }
}

/* The display refresh runs on its own thread, so AutoKit's decode
   thread goes back for the next packet meanwhile instead of doing decode +
   refresh + its own work back to back. There is one overlay buffer, so the
   VPU only writes the next picture into it once the refresh is done : no tearing,
   but also no overlap: ~12 ms decode + ~17 ms refresh per picture, against up to 30 pictures a
   second from the phone. Any extra load and the backlog in AutoKit's 40-packet queue grows until it
   overflows; AutoKit then throws the queue away and asks for a keyframe,
   which makes Android Auto black out and redraw its screen.
   So when the decoder is behind (the next packet was already waiting when it
   came back for it), every other picture is decoded without its own refresh
   (12 ms instead of 29): the next picture's refresh shows the newer one, and
   if none comes within AKP_DEFER_MS the skipped one is shown after all */
#define AKP_DEFER_MS 40
static volatile BOOL akp_dirty;  /* a picture in the overlay not pushed to the display yet */
static volatile DWORD akp_due;   /* when to push it */
static DWORD akp_left_us;        /* decode thread last left akp_decode */
static int akp_behind;           /* consecutive packets that were already waiting */
static BOOL akp_deferred_last;
static DWORD akp_sec_defer, akp_behind_max;

static DWORD WINAPI akp_refresh_thread(LPVOID arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(akp_ref_go, INFINITE);
        for (;;) {
            long left;
            EnterCriticalSection(&akv_cs);
            if (!akp_dirty) {
                LeaveCriticalSection(&akv_cs);
                break;
            }
            left = (long)(akp_due - GetTickCount());
            if (left > 0) {
                /* a deferred picture: a newer one (or its own time) comes first */
                LeaveCriticalSection(&akv_cs);
                WaitForSingleObject(akp_ref_go, (DWORD)left);
                continue;
            }
            akp_dirty = FALSE;
            /* not if the watchdog hid the overlay or a pause / session end
               stopped the VPU meanwhile */
            if (akp_state == 2 && akv_state == 1 && akv_surf && akv_shown)
                akv_refresh();
            LeaveCriticalSection(&akv_cs);
        }
        SetEvent(akp_ref_idle);
    }
    return 0;
}

/* Decode thread, akv_cs held: a new picture is in the overlay. defer: show
   it only if no newer one comes within AKP_DEFER_MS (catching up) */
static void akp_refresh(BOOL defer)
{
    if (!akp_ref_go && !akp_ref_sync) {
        int prio = CeGetThreadPriority(GetCurrentThread());
        HANDLE th = NULL;
        akp_ref_go = CreateEventW(NULL, FALSE, FALSE, NULL);
        akp_ref_idle = CreateEventW(NULL, TRUE, TRUE, NULL);
        if (akp_ref_go && akp_ref_idle)
            th = CreateThread(NULL, 0, akp_refresh_thread, NULL, CREATE_SUSPENDED, NULL);
        if (th) {
            CeSetThreadPriority(th, prio); /* as urgent as the decode thread */
            ResumeThread(th);
            CloseHandle(th);
            akv_log("display refresh on its own thread (prio %d)", prio);
        } else {
            akv_log("no refresh thread (%lu); refreshing on the decode thread", GetLastError());
            if (akp_ref_go)
                CloseHandle(akp_ref_go);
            if (akp_ref_idle)
                CloseHandle(akp_ref_idle);
            akp_ref_go = akp_ref_idle = NULL;
            akp_ref_sync = 1;
        }
    }
    if (akp_ref_sync) {
        akv_refresh();
        return;
    }
    akp_dirty = TRUE;
    akp_due = GetTickCount() + (defer ? AKP_DEFER_MS : 0);
    if (!defer)
        ResetEvent(akp_ref_idle); /* the next picture waits for this one to be shown */
    SetEvent(akp_ref_go);
}

/* Decode thread, before taking akv_cs (the refresh thread needs it): the
   previous picture must be on screen before the VPU overwrites it */
static void akp_refresh_wait(void)
{
    DWORD t0, us;
    if (!akp_ref_idle || WaitForSingleObject(akp_ref_idle, 0) == WAIT_OBJECT_0)
        return;
    t0 = akv_us();
    if (WaitForSingleObject(akp_ref_idle, 300) != WAIT_OBJECT_0) {
        static int logs;
        if (++logs <= 10)
            akv_log("display refresh still busy after 300 ms; decoding anyway");
    }
    us = akv_us() - t0;
    akp_sec_wait += us;
    akp_t_wait += us;
}

/* Every packet. Returns 1 if the VPU decoded it, 0 if it was dropped */
static int akp_decode_locked(const AVPacket *avpkt, DWORD *dec_us, HWND win, HWND *black);

/* Window-system calls (is AutoKit in front, painting its window black) are
   made outside akv_cs: they can wait for another process, and the refresh
   thread and the watchdog need the lock meanwhile. */
static int akp_decode(const AVPacket *avpkt, DWORD *dec_us)
{
    int r;
    HWND win, black = NULL;
    /* Behind? AutoKit came straight back with the next packet: its queue
       wasn't empty. (When caught up it waits for the phone in between.) */
    if (akp_left_us && akv_us() - akp_left_us < 3000) {
        if (++akp_behind > (int)akp_behind_max)
            akp_behind_max = akp_behind;
    } else {
        akp_behind = 0;
    }
    akv_init_once();
    akp_refresh_wait();
    win = akv_front();
    EnterCriticalSection(&akv_cs); /* the watchdog may tear down meanwhile */
    r = akp_decode_locked(avpkt, dec_us, win, &black);
    LeaveCriticalSection(&akv_cs);
    if (black)
        akv_black(black);
    akp_left_us = akv_us();
    return r;
}

static int akp_decode_locked(const AVPacket *avpkt, DWORD *dec_us, HWND win, HWND *black)
{
    const BYTE *p = avpkt ? avpkt->data : NULL;
    int n = avpkt ? avpkt->size : 0, shown;
    BOOL sps, pps, idr;
    DWORD t1;

    if (akp_state < 0 || !p || n <= 0)
        return 0;
    if (n > AKP_BS_SIZE - 1024) {
        if (akp_state == 2)
            akp_off("packet too big", n);
        return 0;
    }
    if (akp_state <= 1) {
        static DWORD kf_asked;
        if (akp_state == 0 && (int)(GetTickCount() - akp_retry_at) < 0)
            return 0;
        /* Start only on screen (the overlay setup shows it) and on a packet
           the VPU can start from; ask the dongle for one meanwhile. */
        if (!win)
            return 0;
        akp_nals(p, n, &sps, &pps, &idr);
        if (!(sps && pps && idr)) {
            if (GetTickCount() - kf_asked > 3000) {
                kf_asked = GetTickCount();
                akp_request_keyframe();
            }
            return 0;
        }
        if (akp_state == 0) {
            static BOOL atexit_done;
            if (!akp_open())
                return 0;
            if (!atexit_done) {
                atexit(akp_at_exit);
                atexit_done = TRUE;
            }
        }
        if (!akp_start_sequence(p, n))
            return 0;
    } else {
        memcpy((void *)akp_bs.uva, p, n);
    }
    shown = akp_run(n, dec_us);
    if (shown < 0)
        return 0;
    t1 = akv_us();
    if (shown && win) {
        if (!akv_shown) {
            akv_show();
            akv_shown = TRUE;
            akv_vis("shown", "VPU frame");
            *black = win;
        } else {
            /* the display only takes the picture when told; behind: every
               other one only if nothing newer follows (see akp_refresh_thread) */
            BOOL defer = akp_behind >= 2 && !akp_deferred_last && !akp_ref_sync;
            akp_refresh(defer);
            akp_deferred_last = defer;
            akp_sec_defer += defer;
            if (GetTickCount() - akv_last_black > 2000) {
                akv_last_black = GetTickCount();
                *black = win;
            }
        }
        akv_last_frame = GetTickCount();
    }
    akp_t_dec += *dec_us;
    akp_t_show += akv_us() - t1;
    akp_frames += shown;
    akp_sec_dec++;
    akp_sec_pics += shown;
    if (GetTickCount() - akp_sec_t >= 1000) {
        static int sec_logs, bad_logs;
        DWORD refs = akv_refreshes - akp_sec_ref;
        /* Per second: packets decoded, pictures written by the rotator,
           display refreshes (and their cost, on the refresh thread), time
           the decode thread waited for a refresh to finish. First 20 s, then
           every 30 s, and any second that went wrong (pictures not
           refreshed, a slow refresh, a long wait) */
        BOOL bad = refs + 2 + akp_sec_defer < akp_sec_pics || akv_refresh_max > 60000 || akp_sec_wait > 100000 ||
                   akp_behind_max >= 6;
        if (++sec_logs <= 20 || sec_logs % 30 == 0 || (bad && ++bad_logs <= 300))
            akv_log("VPU last %lu ms%s: %lu decoded, %lu pictures written, %lu refreshes (avg %lu us, min %lu us, "
                    "max %lu us), waited %lu ms for the display, behind for up to %lu packets (%lu pictures shown "
                    "late or skipped)",
                    GetTickCount() - akp_sec_t, bad ? " (TROUBLE)" : "", akp_sec_dec, akp_sec_pics, refs,
                    refs ? akv_refresh_us / refs : 0, refs ? akv_refresh_min : 0, akv_refresh_max,
                    akp_sec_wait / 1000, akp_behind_max, akp_sec_defer);
        akp_sec_t = GetTickCount();
        akp_sec_dec = akp_sec_pics = akp_sec_wait = akp_sec_defer = akp_behind_max = 0;
        akp_sec_ref = akv_refreshes;
        akv_refresh_us = akv_refresh_max = 0;
        akv_refresh_min = 0xFFFFFFFF;
    }
    if (*dec_us > AKP_SLOW_US) {
        static int slow_logs;
        if (++slow_logs <= 30)
            akv_log("SLOW VPU frame: decode %lu ms (%d bytes)", *dec_us / 1000, n);
    }
    if (++akp_n == 150) {
        akv_log("VPU 150 packets: decode avg %lu us, show avg %lu us, wait for display avg %lu us, %lu pictures",
                akp_t_dec / 150, akp_t_show / 150, akp_t_wait / 150, akp_frames);
        akp_t_dec = akp_t_show = akp_t_wait = akp_n = akp_frames = 0;
    }
    return 1;
}
