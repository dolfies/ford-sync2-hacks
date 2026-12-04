/*
 * Phone audio out: jitter-buffered streams, mixed into one output on wave
 * device 7 (which only takes one open stream). Every input rate is resampled
 * to 48 kHz stereo by linear interpolation and summed in the feeder thread.
 * During a call the output is 8 kHz mono instead, the only format SYNC's echo
 * canceller takes, so the far end doesn't hear itself from the speakers.
 *
 * The ring holds a target delay; wireless AA burst-delivers after 0.3-2 s
 * gaps, so playing as it arrives would run the device dry and let the delay
 * grow forever. Each stream buffers to the target first and runs up to 0.3%
 * off rate to shed clock drift. The target adapts to the link's observed
 * gaps (one value for all streams so ducking stays aligned); shorter during
 * calls.
 */
#include <windows.h>
#include "akt_aec.h"

void akb_say(const char *fmt, ...);
int WINAPI CeGetThreadPriority(HANDLE);
BOOL WINAPI CeSetThreadPriority(HANDLE, int);

typedef MMRESULT (*t_wo_hdr)(HWAVEOUT, LPWAVEHDR, UINT);
typedef MMRESULT (*t_wo_h)(HWAVEOUT);
typedef MMRESULT (*t_wo_open)(HWAVEOUT *, UINT, const WAVEFORMATEX *, DWORD, DWORD, DWORD);

#define AQ_OUT_RATE 48000     /* SYNC's audio hardware rate */
#define AQ_CHUNK_MS 20
#define AQ_CHUNK (AQ_OUT_RATE * AQ_CHUNK_MS / 1000) /* output frames per device buffer, at most */
#define AQ_NBUF 5             /* device buffers: 100 ms queued in the driver */
#define AQ_MAX 8              /* streams */
#define AQ_TARGET_MS 300      /* delay held in the ring, at least */
#define AQ_TARGET_CALL_MS 80  /* during a phone call: as low as the link allows */
#define AQ_STEP_MS 200        /* ran dry mid-stream: at least this much more delay */
#define AQ_EXTRA_MAX_MS 1700  /* up to 300 + 1700 ms */
#define AQ_EXTRA_CALL_MS 320  /* in calls up to 80 + 320 ms */
#define AQ_MARGIN_MS 150      /* kept beyond the longest arrival gap */
#define AQ_KEEP_CALL_MS 800   /* in calls never more than this */
#define AQ_PKT_MS 100         /* one dongle audio packet (80 ms) and change */
#define AQ_GAP_MS 100         /* no data for longer: an arrival gap */
#define AQ_TAIL_MS 250        /* prompt data stopped this long: play what's there */
#define AQ_STALL_MS 5000      /* the phone quiet for longer: a pause, not a stall */
#define AQ_AGAIN_MS 300000    /* a stall within this of the last: the link keeps doing it */
#define AQ_CALM_MS 30000      /* every dip this far above empty for this long ... */
#define AQ_SPARE_MS 180
#define AQ_EASE_MS 100        /* ... a quarter, at least this, less */
#define AQ_WIN_MS 1000        /* lowest level kept per window, over the last two */
#define AQ_DROP_MS 250        /* lowest level above target + this: skip it down */
#define AQ_DEAD_MS 40         /* within target +- this: exactly 1x speed */
#define AQ_MAXADJ 196         /* 0.3% of 65536 */
#define AQ_RING_MS 4000
#define AQ_XF 256             /* crossfade output frames on a skip (~5 ms) */
#define AQ_FADE 128           /* fade in / out output frames */
#define AQ_IDLE_MS 3000       /* no audio this long: the stream is idle */
#define AQ_HICCUP_MS 2000     /* ran dry and back within this: the same stream, late */
#define AQ_STUCK_MS 500       /* no device buffer back for this long: SYNC isn't playing it (no route) */
#define AQ_FEED_PRIO 240
#define AQ_UNITY 32768        /* gain, Q15 */
#define AQ_DUCK 9830          /* ducked: 0.3 (-10.5 dB) */
#define AQ_RAMP_MS 150        /* gain changes take this long */

typedef struct {
    const char *name;
    int gain, gain_target;      /* Q15, applied as audio enters the ring */
    int boost;                  /* Q8 output boost, applied in the mix (256 = unity) */
    BYTE carry[4];              /* a frame split between two aq_push calls */
    DWORD ncarry;
    DWORD rate, ch, bpf;
    DWORD step0, out_rate;      /* input frames per output frame (16.16) at output rate out_rate */
    short *ring;
    DWORD cap, rd, wr, level;   /* input frames */
    DWORD frac, avg;            /* position between frames (16.16); smoothed level (frames << 4) */
    DWORD last_tgt;
    BOOL was_call;
    BOOL prompt;                /* audio comes in utterances */
    BOOL playing, resume;       /* resume: ran dry, waiting to go on */
    DWORD start_at, dry_at;
    DWORD gap, refill_at;       /* since running dry: longest arrival gap (ms), first data */
    DWORD wmin[2], win_at;      /* lowest level in this / the last window */
    int fade, fo;               /* fade-in / fade-out output frames left */
    DWORD xrd, xfrac;           /* crossfade after a skip: where we were */
    int xfn, xfi;
    long last[2];
    CRITICAL_SECTION cs;
    DWORD last_data;
    /* statistics since the last report */
    DWORD st_t0, st_in, st_out, st_under, st_drops, st_drop_ms, st_lmin, st_lmax, st_lsum, st_ln, st_gap;
    LONG st_adj_sum;
} AqStream;

/* Streams are only ever added: the feeder reads g_st[0 .. g_nst) without a
   lock (each slot published before g_nst grows). */
static struct {
    HWAVEOUT h;
    UINT dev;
    BOOL up;                    /* feeder running; it alone opens and closes h from then on */
    DWORD rate, ch, chunk;      /* chunk: frames per device buffer */
    BOOL call, aec;
    DWORD fail_at;
    WAVEHDR hdr[AQ_NBUF];
    BOOL queued[AQ_NBUF];
    int next;
    short *buf;
    long mix[AQ_CHUNK * 2];
    HANDLE ev;
    DWORD moved_at;
    BOOL stuck;
    DWORD st_dry, st_clip;
} g_out;
static AqStream *g_st[AQ_MAX];
static volatile LONG g_nst;

static DWORD g_extra_ms, g_calm_at; /* adaptive part of the delay */
static DWORD g_dip_ms = 0xFFFFFFFF;  /* least buffered on gap-resume since g_calm_at */
static DWORD g_stall_at;             /* last stall */
static t_wo_hdr o_write, o_prepare, o_unprepare;
static t_wo_h o_close, o_reset;
static t_wo_open o_open;
static BOOL g_aq_ok;

/* At most 40 a minute, so a long drive still logs its late trouble. */
static void aq_logline(AqStream *s, const char *what, DWORD v)
{
    static DWORD t0, lines;
    DWORD now = GetTickCount();
    if (now - t0 >= 60000) {
        if (lines > 40)
            akb_say("audio: %lu more lines not logged", lines - 40);
        t0 = now;
        lines = 0;
    }
    if (++lines <= 40)
        akb_say("audio (%s): %s %lu ms (level %lu ms, delay %lu ms)", s->name, what, v, s->level * 1000 / s->rate,
                s->last_tgt * 1000 / s->rate);
}

/* 0 idle, 1 ringing, 2 in a call */
static DWORD call_state(void)
{
    typedef DWORD (*t_cs)(void);
    static t_cs fn;
    if (!fn)
        fn = (t_cs)(void *)GetProcAddressW(GetModuleHandleW(L"libBoxUSB.dll"), L"akb_call_state");
    return fn ? fn() : 0;
}

/* Channel c at ring frame pos + frac (16.16). */
static __inline long aq_at(const AqStream *s, DWORD pos, DWORD frac, DWORD c)
{
    DWORD p1 = pos + 1 < s->cap ? pos + 1 : 0;
    long a = s->ring[pos * s->ch + c], b = s->ring[p1 * s->ch + c];
    return a + (((b - a) * (long)(frac >> 4)) >> 12);
}

static void aq_advance(AqStream *s, DWORD n)
{
    if (n > s->level)
        n = s->level;
    s->rd += n;
    if (s->rd >= s->cap)
        s->rd -= s->cap;
    s->level -= n;
}

/* Mono goes to both sides; a mono output gets both. */
static __inline void aq_mix(const AqStream *s, long *m, const long *v)
{
    if (g_out.ch == 1) {
        m[0] += (v[0] + v[s->ch - 1]) >> 1;
        return;
    }
    m[0] += v[0];
    m[1] += v[s->ch - 1];
}

/* Silence, finishing any pending fade-out of the last sample first. */
static void aq_quiet(AqStream *s, long *mix, DWORD n)
{
    DWORD i, c;
    long v[2];
    for (i = 0; i < n && s->fo; i++, s->fo--) {
        for (c = 0; c < s->ch; c++)
            v[c] = s->last[c] * s->fo / AQ_FADE;
        aq_mix(s, mix + i * g_out.ch, v);
    }
}

/* Grow the shared delay, on a repeat to cover the gap if the audio came back late (faster than real time).
   Returns the frames to keep. Caller holds cs. */
static DWORD aq_stalled(AqStream *s, BOOL call, BOOL late, DWORD now)
{
    BOOL again = g_stall_at && now - g_stall_at < AQ_AGAIN_MS;
    DWORD ms = s->rate / 1000, base = call ? AQ_TARGET_CALL_MS : AQ_TARGET_MS, tgt;
    DWORD keep = late && again ? s->gap + AQ_MARGIN_MS : 0, want = g_extra_ms + AQ_STEP_MS;
    char what[80];

    g_stall_at = now | 1;

    if (keep > base + want)
        want = keep - base;
    if (want > AQ_EXTRA_MAX_MS)
        want = AQ_EXTRA_MAX_MS;
    g_dip_ms = 0;
    if (want > g_extra_ms) {
        g_extra_ms = want;
        g_calm_at = now;
        g_dip_ms = 0xFFFFFFFF;
    }
    tgt = base + (call && g_extra_ms > AQ_EXTRA_CALL_MS ? AQ_EXTRA_CALL_MS : g_extra_ms);
    s->last_tgt = tgt * ms;
    _snprintf(what, sizeof(what) - 1, "no data for %lu ms, then %s%s; delay now", s->gap,
              late ? "late audio" : "fresh audio", again ? " (again)" : "");
    what[sizeof(what) - 1] = 0;
    aq_logline(s, what, tgt);
    if (keep > (call ? AQ_KEEP_CALL_MS : AQ_RING_MS - 500))
        keep = call ? AQ_KEEP_CALL_MS : AQ_RING_MS - 500;
    return (keep > tgt ? keep : tgt) * ms;
}

/* n output frames of the stream, added to mix. Caller holds cs. */
static void aq_render(AqStream *s, long *mix, DWORD n)
{
    BOOL call = call_state() != 0, utter = s->prompt && !call;
    DWORD ms = s->rate / 1000, i, c, k, tgt, low, now = GetTickCount(), step;
    long err, v[2];
    BOOL shrink;

    if (s->out_rate != g_out.rate) {
        s->out_rate = g_out.rate;
        s->step0 = (DWORD)(((unsigned __int64)s->rate << 16) / g_out.rate);
    }
    step = s->step0;

    if (g_extra_ms && now - g_calm_at >= AQ_CALM_MS) {
        if (g_dip_ms >= AQ_SPARE_MS) {
            DWORD ease = g_extra_ms / 4 > AQ_EASE_MS ? g_extra_ms / 4 : AQ_EASE_MS;
            g_extra_ms = g_extra_ms > ease ? g_extra_ms - ease : 0;
            aq_logline(s, "link calm; delay eased to", AQ_TARGET_MS + g_extra_ms);
        }
        g_calm_at = now;
        g_dip_ms = 0xFFFFFFFF;
    }
    tgt = call ? AQ_TARGET_CALL_MS + (g_extra_ms < AQ_EXTRA_CALL_MS ? g_extra_ms : AQ_EXTRA_CALL_MS)
               : AQ_TARGET_MS + g_extra_ms;
    tgt *= ms;
    /* a call started: jump to the shorter delay */
    shrink = s->playing && call && !s->was_call && s->level > tgt + AQ_DEAD_MS * ms;
    s->was_call = call;
    s->last_tgt = tgt;
    if (!s->playing) {
        DWORD took = now - s->refill_at;
        BOOL late = s->refill_at && s->level / ms > took + took / 2 + AQ_PKT_MS;
        /* an utterance shorter than the delay plays once its data stops */
        BOOL tail = utter && s->level >= 2 && now - s->last_data >= AQ_TAIL_MS;
        if ((s->level < tgt || s->level < 2) && !tail) {
            aq_quiet(s, mix, n);
            return;
        }
        s->playing = TRUE;
        s->fade = AQ_FADE;
        s->frac = 0;
        s->xfn = s->xfi = 0;
        s->start_at = now;
        /* A stall: data came back soon, or late. A longer pause with fresh
           audio after it is new audio. */
        if (s->resume && !utter && s->gap <= AQ_STALL_MS &&
            (late || (s->refill_at && s->refill_at - s->dry_at < AQ_HICCUP_MS))) {
            DWORD keep = aq_stalled(s, call, late, now);
            tgt = s->last_tgt;
            if (s->level > keep + 2 * AQ_DEAD_MS * ms) {
                k = s->level - keep;
                aq_advance(s, k);
                s->st_drops++;
                s->st_drop_ms += k / ms;
                aq_logline(s, "back; late audio skipped:", k / ms);
            }
        }
        s->resume = FALSE;
        s->avg = s->level << 4;
        s->wmin[0] = s->wmin[1] = s->level;
        s->win_at = now;
    }
    if (now - s->win_at >= AQ_WIN_MS) {
        s->wmin[1] = s->wmin[0];
        s->wmin[0] = s->level;
        s->win_at = now;
    }
    low = s->wmin[0] < s->wmin[1] ? s->wmin[0] : s->wmin[1];
    if (shrink || (low > tgt + AQ_DROP_MS * ms && now - s->start_at >= AQ_HICCUP_MS)) {
        /* A call started, or audio piled up that no arrival gap has needed
           for a while: drop the oldest down to the target, crossfading.
           Judged by the low points, not the level right after a burst. */
        s->xrd = s->rd;
        s->xfrac = s->frac;
        s->xfn = AQ_XF;
        s->xfi = 0;
        k = shrink ? s->level - tgt : low - tgt;
        aq_advance(s, k);
        s->wmin[0] = s->wmin[0] > k ? s->wmin[0] - k : 0;
        s->wmin[1] = s->wmin[1] > k ? s->wmin[1] - k : 0;
        s->avg = s->level << 4;
        s->st_drops++;
        s->st_drop_ms += k / ms;
        aq_logline(s, "late audio skipped:", k / ms);
    }
    /* clock drift: smoothed level vs target -> up to 0.3% faster/slower */
    s->avg += ((long)(s->level << 4) - (long)s->avg) / 32;
    err = ((long)(s->avg >> 4) - (long)tgt) / (long)ms;
    if (err > AQ_DEAD_MS || err < -AQ_DEAD_MS) {
        long adj = (err > 0 ? err - AQ_DEAD_MS : err + AQ_DEAD_MS) * 2;
        if (adj > AQ_MAXADJ)
            adj = AQ_MAXADJ;
        if (adj < -AQ_MAXADJ)
            adj = -AQ_MAXADJ;
        step = (DWORD)((long)s->step0 + (long)s->step0 * adj / 65536);
        s->st_adj_sum += adj;
    } else if (s->step0 == 65536) {
        s->frac = 0; /* same rate on target: pass samples through verbatim */
    }
    for (i = 0; i < n && s->level >= 2; i++) {
        for (c = 0; c < s->ch; c++) {
            v[c] = aq_at(s, s->rd, s->frac, c);
            if (s->xfi < s->xfn)
                v[c] = (aq_at(s, s->xrd, s->xfrac, c) * (s->xfn - s->xfi) + v[c] * s->xfi) / s->xfn;
            if (s->fade)
                v[c] = v[c] * (AQ_FADE - s->fade) / AQ_FADE;
            if (s->boost != 256)
                v[c] = (v[c] * s->boost) >> 8;
            s->last[c] = v[c];
        }
        aq_mix(s, mix + i * g_out.ch, v);
        if (s->xfi < s->xfn) {
            s->xfi++;
            s->xfrac += step;
            s->xrd += s->xfrac >> 16;
            if (s->xrd >= s->cap)
                s->xrd -= s->cap;
            s->xfrac &= 0xFFFF;
        }
        if (s->fade)
            s->fade--;
        s->frac += step;
        s->st_out += s->frac >> 16;
        aq_advance(s, s->frac >> 16);
        s->frac &= 0xFFFF;
    }
    if (i < n) {
        /* ran dry: fade out, then silence until rebuffered to target */
        s->fo = AQ_FADE;
        s->playing = FALSE;
        s->resume = TRUE;
        s->dry_at = now;
        s->gap = s->refill_at = 0;
        aq_quiet(s, mix + i * g_out.ch, n - i);
        if (!utter) {
            s->st_under++;
            aq_logline(s, "ran dry; rebuffering", tgt / ms);
        }
    }
    if (s->level < s->wmin[0])
        s->wmin[0] = s->level;
    if (s->level < s->st_lmin)
        s->st_lmin = s->level;
    if (s->level > s->st_lmax)
        s->st_lmax = s->level;
    s->st_lsum += s->level / ms;
    s->st_ln++;
}

/* Caller holds cs. */
static BOOL aq_idle(const AqStream *s)
{
    return !s->playing && !s->fo && s->level < (s->last_tgt ? s->last_tgt : 1) &&
           GetTickCount() - s->last_data > AQ_IDLE_MS;
}

static BOOL aq_load(void)
{
    HMODULE c;
    if (g_aq_ok)
        return TRUE;
    c = GetModuleHandleW(L"coredll.dll");
    o_write = (t_wo_hdr)(void *)GetProcAddressW(c, L"waveOutWrite");
    o_prepare = (t_wo_hdr)(void *)GetProcAddressW(c, L"waveOutPrepareHeader");
    o_unprepare = (t_wo_hdr)(void *)GetProcAddressW(c, L"waveOutUnprepareHeader");
    o_close = (t_wo_h)(void *)GetProcAddressW(c, L"waveOutClose");
    o_reset = (t_wo_h)(void *)GetProcAddressW(c, L"waveOutReset");
    o_open = (t_wo_open)(void *)GetProcAddressW(c, L"waveOutOpen");
    g_aq_ok = o_write && o_prepare && o_unprepare && o_close && o_reset && o_open;
    return g_aq_ok;
}

/* Stereo at 48 kHz, mono below. */
static BOOL aq_out_start(DWORD rate)
{
    WAVEFORMATEX f;
    HWAVEOUT h;
    MMRESULT r;
    DWORD ch = rate == AQ_OUT_RATE ? 2 : 1, chunk = rate * AQ_CHUNK_MS / 1000;
    int i;

    memset(&f, 0, sizeof(f));
    f.wFormatTag = WAVE_FORMAT_PCM;
    f.nChannels = (WORD)ch;
    f.nSamplesPerSec = rate;
    f.wBitsPerSample = 16;
    f.nBlockAlign = (WORD)(ch * 2);
    f.nAvgBytesPerSec = rate * ch * 2;
    if ((r = o_open(&h, g_out.dev, &f, (DWORD)g_out.ev, 0, CALLBACK_EVENT)) != MMSYSERR_NOERROR) {
        akb_say("audio: waveOutOpen device %u (%lu Hz, %lu ch) failed (%u)", g_out.dev, rate, ch, r);
        return FALSE;
    }
    for (i = 0; i < AQ_NBUF; i++) {
        memset(&g_out.hdr[i], 0, sizeof(WAVEHDR));
        g_out.hdr[i].lpData = (char *)(g_out.buf + i * AQ_CHUNK * 2);
        g_out.hdr[i].dwBufferLength = chunk * ch * 2;
        g_out.queued[i] = FALSE;
        if (o_prepare(h, &g_out.hdr[i], sizeof(WAVEHDR)) != MMSYSERR_NOERROR) {
            akb_say("audio: waveOutPrepareHeader failed");
            while (i-- > 0)
                o_unprepare(h, &g_out.hdr[i], sizeof(WAVEHDR));
            o_close(h);
            return FALSE;
        }
    }
    g_out.next = 0;
    g_out.rate = rate;
    g_out.ch = ch;
    g_out.chunk = chunk;
    g_out.moved_at = GetTickCount();
    g_out.h = h;
    return TRUE;
}

static void aq_out_close(void)
{
    int i;
    if (g_out.aec)
        akt_aec(g_out.dev, AKT_AEC_OUT, FALSE);
    g_out.aec = FALSE;
    o_reset(g_out.h);
    for (i = 0; i < AQ_NBUF; i++)
        o_unprepare(g_out.h, &g_out.hdr[i], sizeof(WAVEHDR));
    o_close(g_out.h);
    g_out.h = NULL;
}

/* Every stream buffers to its target again, as at its start (not a stall). */
static void aq_rebuffer(int n, BOOL drop)
{
    int k;
    for (k = 0; k < n; k++) {
        AqStream *s = g_st[k];
        EnterCriticalSection(&s->cs);
        if (drop)
            aq_advance(s, s->level);
        s->playing = s->resume = FALSE;
        s->fo = 0;
        LeaveCriticalSection(&s->cs);
    }
}

/* Feeder thread: reopens the output when a call starts or ends. The empty
   device queue is refilled with silence while the streams rebuffer; filled
   from the rings it would run them dry. */
static void aq_out_call(BOOL call)
{
    DWORD now = GetTickCount();
    MMRESULT r;

    if (g_out.h ? call == g_out.call : now - g_out.fail_at < 2000)
        return;
    g_out.call = call;
    if (g_out.h)
        aq_out_close();
    if (call && aq_out_start(AKT_AEC_RATE)) {
        r = akt_aec(g_out.dev, AKT_AEC_OUT, TRUE);
        g_out.aec = r == MMSYSERR_NOERROR;
        akb_say("audio: call: output at 8 kHz mono, SYNC echo canceller %s (%u)", g_out.aec ? "on" : "refused", r);
    } else if (aq_out_start(AQ_OUT_RATE)) {
        akb_say("audio: output at 48 kHz stereo");
    } else {
        g_out.fail_at = now;
        return;
    }
    aq_rebuffer(g_nst, FALSE);
}

/* Audio that arrives while SYNC isn't playing the device would play late once
   it does (run s2h_try8: 2-3 s of it on every return to AutoKit, then skipped). */
static void aq_stuck(int n)
{
    if (!g_out.stuck)
        akb_say("audio: SYNC stopped playing the output; phone audio dropped until it plays again");
    g_out.stuck = TRUE;
    aq_rebuffer(n, TRUE);
}

/* Returns how many device buffers are still queued (0 = device is idle). */
static int aq_feed(void)
{
    int i, j, k, n = g_nst, played = 0, queued = 0, unused = 0;
    DWORD now = GetTickCount();

    aq_out_call(call_state() == 2);
    if (!g_out.h)
        return 0;
    for (i = 0; i < AQ_NBUF; i++) {
        if (!g_out.queued[i])
            unused++;
        else if (g_out.hdr[i].dwFlags & WHDR_DONE)
            played++;
    }
    if (played == AQ_NBUF)
        g_out.st_dry++; /* device drained before we refilled; we were late */
    if (played || unused) {
        if (g_out.stuck)
            akb_say("audio: SYNC playing the output again after %lu ms", now - g_out.moved_at);
        g_out.stuck = FALSE;
        g_out.moved_at = now;
    } else if (now - g_out.moved_at >= AQ_STUCK_MS) {
        aq_stuck(n);
    }
    for (i = 0; i < AQ_NBUF; i++) {
        WAVEHDR *h = &g_out.hdr[g_out.next];
        short *o = (short *)h->lpData;
        BOOL any = FALSE;
        if (g_out.queued[g_out.next] && !(h->dwFlags & WHDR_DONE))
            break;
        memset(g_out.mix, 0, g_out.chunk * g_out.ch * sizeof(long));
        for (k = 0; k < n; k++) {
            AqStream *s = g_st[k];
            EnterCriticalSection(&s->cs);
            if (!aq_idle(s)) {
                aq_render(s, g_out.mix, g_out.chunk);
                any = TRUE;
            }
            LeaveCriticalSection(&s->cs);
        }
        if (!any) {
            g_out.queued[g_out.next] = FALSE;
            break;
        }
        for (j = 0; j < (int)(g_out.chunk * g_out.ch); j++) {
            long v = g_out.mix[j];
            if (v > 32767 || v < -32768) {
                v = v > 0 ? 32767 : -32768;
                g_out.st_clip++;
            }
            o[j] = (short)v;
        }
        h->dwFlags &= ~WHDR_DONE;
        g_out.queued[g_out.next] = o_write(g_out.h, h, sizeof(*h)) == MMSYSERR_NOERROR;
        g_out.next = (g_out.next + 1) % AQ_NBUF;
    }
    for (i = 0; i < AQ_NBUF; i++)
        if (g_out.queued[i] && !(g_out.hdr[i].dwFlags & WHDR_DONE))
            queued++;
    return queued;
}

static DWORD WINAPI aq_feeder(LPVOID arg)
{
    DWORD wait = 10;
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_out.ev, wait);
        wait = aq_feed() ? 10 : INFINITE;
    }
    return 0;
}

static BOOL aq_out_open(UINT dev)
{
    HANDLE th;
    int prio;

    if (g_out.up)
        return TRUE;
    if (!aq_load())
        return FALSE;
    if (!g_out.ev)
        g_out.ev = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_out.buf)
        g_out.buf = malloc(AQ_NBUF * AQ_CHUNK * 4);
    if (!g_out.ev || !g_out.buf)
        return FALSE;
    g_out.dev = dev;
    if (!aq_out_start(AQ_OUT_RATE))
        return FALSE;
    if (!(th = CreateThread(NULL, 0, aq_feeder, NULL, CREATE_SUSPENDED, NULL))) {
        akb_say("audio: output setup failed");
        aq_out_close();
        return FALSE;
    }
    if (!CeSetThreadPriority(th, AQ_FEED_PRIO))
        CeSetThreadPriority(th, 248);
    prio = CeGetThreadPriority(th);
    g_out.up = TRUE;
    ResumeThread(th);
    CloseHandle(th);
    akb_say("audio: output on wave device %u at 48000 Hz stereo; every phone stream is mixed into it (feeder prio %d)",
            dev, prio);
    return TRUE;
}

/* 16-bit PCM, 1-2 channels, 8-48 kHz. boost_q8 is a Q8 output gain; prompt:
   the stream comes in utterances. */
void *aq_open_device(UINT dev, const WAVEFORMATEX *f, const char *name, int boost_q8, BOOL prompt)
{
    AqStream *s;

    if (!f || f->wBitsPerSample != 16 || f->nChannels < 1 || f->nChannels > 2 || f->nSamplesPerSec < 8000 ||
        f->nSamplesPerSec > 48000 || g_nst >= AQ_MAX || !aq_out_open(dev) || !(s = calloc(1, sizeof(*s))))
        return NULL;
    s->name = name;
    s->rate = f->nSamplesPerSec;
    s->ch = f->nChannels;
    s->bpf = s->ch * 2;
    s->cap = s->rate * AQ_RING_MS / 1000;
    s->gain = s->gain_target = AQ_UNITY;
    s->boost = boost_q8 > 0 ? boost_q8 : 256;
    s->prompt = prompt;
    s->st_lmin = 0xFFFFFFFF;
    s->st_t0 = GetTickCount();
    if (!(s->ring = malloc(s->cap * s->bpf))) {
        free(s);
        return NULL;
    }
    InitializeCriticalSection(&s->cs);
    g_st[g_nst] = s;
    InterlockedIncrement((LONG *)&g_nst);
    akb_say("audio (%s): %lu Hz, %lu ch, mixed into the output (delay %lu ms, up to %d; %d-%d ms in calls; boost %d/256)",
            name, s->rate, s->ch, AQ_TARGET_MS + g_extra_ms, AQ_TARGET_MS + AQ_EXTRA_MAX_MS, AQ_TARGET_CALL_MS,
            AQ_TARGET_CALL_MS + AQ_EXTRA_CALL_MS, s->boost);
    return s;
}

/* Caller holds cs. */
static void aq_put(AqStream *s, const BYTE *src, DWORD n)
{
    DWORD room, first, i, c, w0, now = GetTickCount(), gap = now - s->last_data;

    if (n > s->cap) {
        src += (n - s->cap) * s->bpf;
        n = s->cap;
    }
    if (gap > AQ_GAP_MS && s->last_data && (s->playing || !s->prompt)) {
        if (gap > s->st_gap)
            s->st_gap = gap;
        if (s->playing && !s->prompt && s->level * 1000 / s->rate < g_dip_ms)
            g_dip_ms = s->level * 1000 / s->rate;
    }
    if (s->resume && !s->playing) {
        if (!s->refill_at)
            s->refill_at = now;
        if (gap > s->gap)
            s->gap = gap;
    }
    room = s->cap - s->level;
    if (n > room)
        aq_advance(s, n - room); /* shouldn't happen at the delays we keep */
    w0 = s->wr;
    first = s->cap - s->wr < n ? s->cap - s->wr : n;
    memcpy(s->ring + s->wr * s->ch, src, first * s->bpf);
    memcpy(s->ring, src + first * s->bpf, (n - first) * s->bpf);
    s->wr = (s->wr + n) % s->cap;
    s->level += n;
    s->st_in += n;
    s->last_data = now;
    if (s->gain == AQ_UNITY && s->gain_target == AQ_UNITY)
        return;
    {
        int step = AQ_UNITY / (int)(s->rate * AQ_RAMP_MS / 1000) + 1;
        for (i = 0; i < n; i++) {
            short *fr = s->ring + ((w0 + i) % s->cap) * s->ch;
            if (s->gain < s->gain_target)
                s->gain = s->gain + step > s->gain_target ? s->gain_target : s->gain + step;
            else if (s->gain > s->gain_target)
                s->gain = s->gain - step < s->gain_target ? s->gain_target : s->gain - step;
            for (c = 0; c < s->ch; c++)
                fr[c] = (short)((fr[c] * s->gain) >> 15);
        }
    }
}

/* A frame may be split across calls. */
void aq_push(void *p, const BYTE *data, DWORD n, BOOL duck)
{
    AqStream *s = p;
    DWORD k;

    EnterCriticalSection(&s->cs);
    s->gain_target = duck ? AQ_DUCK : AQ_UNITY;
    while (n) {
        if (s->ncarry || n < s->bpf) {
            k = s->bpf - s->ncarry < n ? s->bpf - s->ncarry : n;
            memcpy(s->carry + s->ncarry, data, k);
            s->ncarry += k;
            data += k;
            n -= k;
            if (s->ncarry == s->bpf) {
                aq_put(s, s->carry, 1);
                s->ncarry = 0;
            }
            continue;
        }
        k = n / s->bpf;
        aq_put(s, data, k);
        data += k * s->bpf;
        n -= k * s->bpf;
    }
    LeaveCriticalSection(&s->cs);
    SetEvent(g_out.ev);
}

void aq_report(void *p)
{
    AqStream *s = p;
    DWORD el, ms, in, out, under, drops, drop_ms, lmin, lmax, lavg, gap;
    long adj;

    EnterCriticalSection(&s->cs);
    el = GetTickCount() - s->st_t0;
    ms = s->rate / 1000;
    in = s->st_in;
    out = s->st_out;
    under = s->st_under;
    drops = s->st_drops;
    drop_ms = s->st_drop_ms;
    gap = s->st_gap;
    lmin = s->st_lmin == 0xFFFFFFFF ? 0 : s->st_lmin / ms;
    lmax = s->st_lmax / ms;
    lavg = s->st_ln ? s->st_lsum / s->st_ln : 0;
    adj = s->st_ln ? s->st_adj_sum / (long)s->st_ln : 0;
    s->st_t0 = GetTickCount();
    s->st_in = s->st_out = s->st_under = s->st_drops = s->st_drop_ms = s->st_gap = 0;
    s->st_lmin = 0xFFFFFFFF;
    s->st_lmax = s->st_lsum = s->st_ln = 0;
    s->st_adj_sum = 0;
    LeaveCriticalSection(&s->cs);
    if (!in || !el)
        return;
    adj = adj * 10000 / 65536;
    akb_say("audio (%s): last %lu s: in %lu Hz, out %lu Hz, buffered %lu..%lu ms (avg %lu, delay now %lu), "
            "longest gap %lu ms, ran dry %lu x, skipped %lu x (%lu ms), speed %s%ld.%02ld%%",
            s->name, el / 1000, (DWORD)((unsigned __int64)in * 1000 / el), (DWORD)((unsigned __int64)out * 1000 / el),
            lmin, lmax, lavg, s->last_tgt / ms, gap, under, drops, drop_ms, adj < 0 ? "-" : "+",
            (adj < 0 ? -adj : adj) / 100, (adj < 0 ? -adj : adj) % 100);
}

void aq_report_out(void)
{
    DWORD dry = g_out.st_dry, clip = g_out.st_clip;
    g_out.st_dry = g_out.st_clip = 0;
    if (dry || clip)
        akb_say("audio: output last 30 s: device starved %lu x, %lu samples clipped in the mix", dry, clip);
}
