/*
 * Car mic -> dongle (Google Assistant / Siri / calls).
 *
 * mic_tx_filter rewrites AutoKit's outgoing Command 15 (box mic, which SYNC
 * 2 dongles don't have) to Command 7 (head-unit mic). The dongle then sends
 * Command 1/2 to start/stop; between those we upload S16LE PCM as type-7
 * messages at the dectype from AUDIO_INPUT_CONFIG, 320-byte chunks x4 per
 * USB write (like the Android app).
 *
 * Each input line opens one opener and only delivers data while a RAC
 * source is routed in. The cabin mic (0x110E) can go to the Vr sink
 * (0x1206) or the Dov sink (0x1207); line numbers come from
 * gns\RAC\WaveSinkDevId. Vr is Ford VR's own line (busy), so Dov wins in
 * practice. Each candidate is tried for 700 ms; the line that worked last
 * time is tried first.
 *
 * Some lines deliver garbage at ~5x the requested rate and burn CPU. The
 * loop drops buffers identical to the last one and measures the real rate
 * over the first 500 ms, resampling to the dongle's format if needed.
 *
 * Calls (8 kHz mono) go through SYNC's echo canceller (akt_aec.h); akboost
 * plays the call through it as the reference.
 *
 * Files: "boxmic" = leave AutoKit's Command 15 alone; "micdev" = pin to one
 * wave input line (routed to Dov if that line is Dov, else Vr).
 */
#include <windows.h>
#include <stdio.h>
#include "akdiag.h"
#include "akt_aec.h"

#define MIC_BUFS 10
#define MIC_MS 40
#define MIC_CHUNK 320 /* bytes per upload message, as the Android app */
#define MIC_BATCH 4    /* upload messages per USB write */
#define MIC_PROBE_MS 500
#define MIC_BOOST_Q8 512 /* +6 dB: car mic is quiet on the phone side */

#define SRC_MIC 0x110E
#define SINK_VR 0x1206  /* RAC Vr sink (wave input line from WaveSinkDevId.Vr) */
#define SINK_DOV 0x1207 /* RAC Dov sink (WaveSinkDevId.Dov) */
#define PROPS_MIC 401   /* "vca mic to internal": no AEC, priority 6500 */

extern akd_usb_event_fn g_event;
void akb_send_command(DWORD cmd);
void akb_send_raw(const BYTE *msg, DWORD len);
BOOL akb_app_file(const WCHAR *name, WCHAR *path);
BOOL akb_rac(DWORD source, DWORD sink, DWORD props, DWORD *route);
void akb_rac_release(DWORD route);

static volatile LONG g_mic_want; /* dongle asked for audio */
static volatile DWORD g_mic_dectype = 5;
static HANDLE g_mic_wake;
static BOOL g_scanned;

static void mic_say(const char *fmt, ...)
{
    char a[240];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(a, sizeof(a) - 1, fmt, ap);
    va_end(ap);
    a[sizeof(a) - 1] = 0;
    if (g_event)
        g_event(a, 0, 0);
}

static void dectype_format(DWORD dt, DWORD *rate, WORD *ch)
{
    *ch = 1;
    switch (dt) {
    case 3: *rate = 8000; break;
    case 6: *rate = 24000; break;
    case 7: *rate = 16000; *ch = 2; break;
    case 1: case 2: *rate = 44100; *ch = 2; break;
    case 4: *rate = 48000; *ch = 2; break;
    default: *rate = 16000; break;
    }
}

/* Diagnostic: list all input lines once if nothing worked. */
static void scan_lines(const WAVEFORMATEX *wf)
{
    char a[160];
    int n = 0;
    UINT i, devs = waveInGetNumDevs();
    a[0] = 0;
    for (i = 0; i < devs && i < 16; i++) {
        HWAVEIN h;
        MMRESULT r = waveInOpen(&h, i, wf, 0, 0, CALLBACK_NULL);
        if (r == MMSYSERR_NOERROR)
            waveInClose(h);
        n += _snprintf(a + n, sizeof(a) - n, " %u:%s", i, r == MMSYSERR_NOERROR ? "free" : r == MMSYSERR_ALLOCATED ? "busy" : "err");
        if (n >= (int)sizeof(a) - 12)
            break;
    }
    mic_say("mic: %u wave input lines;%s", devs, a);
}

/* gns\RAC\WaveSinkDevId.<name>, or def if unset. */
static UINT sink_line(const WCHAR *name, UINT def)
{
    HKEY k;
    DWORD v = 0, n = sizeof(v), type = 0;
    WCHAR value[48];
    UINT line = def;
    _snwprintf(value, 48, L"WaveSinkDevId.%s", name);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Ford\\DataManager\\gns\\RAC", 0, 0, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, value, NULL, &type, (BYTE *)&v, &n) == ERROR_SUCCESS && type == REG_DWORD && v < 16)
            line = v;
        RegCloseKey(k);
    }
    return line;
}

typedef struct {
    UINT line;
    DWORD sink;
    const char *name;
} MicPath;

/* Candidates in order; "micdev" pins to one line. */
static int mic_paths(MicPath *p)
{
    WCHAR path[MAX_PATH];
    FILE *f;
    unsigned v;
    UINT vr = sink_line(L"Vr", 4), dov = sink_line(L"Dov", 6);
    int n = 0;

    if (akb_app_file(L"micdev", path) && (f = _wfopen(path, L"r")) != NULL) {
        int ok = fscanf(f, "%u", &v) == 1;
        fclose(f);
        if (ok) {
            p[0].line = v;
            p[0].sink = v == dov ? SINK_DOV : SINK_VR;
            p[0].name = v == dov ? "Dov" : "Vr";
            return 1;
        }
    }
    p[n].line = vr; p[n].sink = SINK_VR; p[n].name = "Vr (Ford voice's line)"; n++;
    p[n].line = dov; p[n].sink = SINK_DOV; p[n].name = "Dov (911 modem's line)"; n++;
    return n;
}

static int g_good_path = -1; /* path that delivered audio last session */

/* Opens line + routes it, waits up to 700 ms for the first buffer. */
static BOOL try_path(const MicPath *p, const WAVEFORMATEX *wf, WAVEHDR *hdr, BYTE *mem, DWORD bytes, HWAVEIN *phw,
                     DWORD *proute)
{
    HWAVEIN hw = NULL;
    DWORD route = 0, t0;
    MMRESULT r;
    int i;
    BOOL got = FALSE;

    r = waveInOpen(&hw, p->line, wf, 0, 0, CALLBACK_NULL);
    if (r != MMSYSERR_NOERROR) {
        mic_say("mic: line %u (%s): %s (%u)", p->line, p->name,
                r == MMSYSERR_ALLOCATED ? "busy, another app holds it" : "open failed", r);
        return FALSE;
    }
    if (!akb_rac(SRC_MIC, p->sink, PROPS_MIC, &route))
        mic_say("mic: line %u (%s): RAC route mic -> 0x%lx refused", p->line, p->name, p->sink);
    for (i = 0; i < MIC_BUFS; i++) {
        memset(&hdr[i], 0, sizeof(hdr[i]));
        hdr[i].lpData = (LPSTR)(mem + i * bytes);
        hdr[i].dwBufferLength = bytes;
        waveInPrepareHeader(hw, &hdr[i], sizeof(hdr[i]));
        waveInAddBuffer(hw, &hdr[i], sizeof(hdr[i]));
    }
    r = waveInStart(hw);
    t0 = GetTickCount();
    while (r == MMSYSERR_NOERROR && !got && GetTickCount() - t0 < 700) {
        Sleep(20);
        for (i = 0; i < MIC_BUFS; i++)
            if (hdr[i].dwFlags & WHDR_DONE)
                got = TRUE;
    }
    mic_say("mic: line %u (%s): open, route %08lx, start %u, %s after %lu ms", p->line, p->name, route, r,
            got ? "audio flowing" : "NO audio", GetTickCount() - t0);
    if (got) {
        *phw = hw;
        *proute = route;
        return TRUE;
    }
    waveInReset(hw);
    for (i = 0; i < MIC_BUFS; i++)
        waveInUnprepareHeader(hw, &hdr[i], sizeof(hdr[i]));
    waveInClose(hw);
    if (route)
        akb_rac_release(route);
    return FALSE;
}

/* Capture restarts so the rate probe only sees cancelled audio. */
static BOOL mic_aec(HWAVEIN hw, UINT line, WAVEHDR *hdr)
{
    MMRESULT r = akt_aec(line, AKT_AEC_IN, TRUE);
    int i;

    mic_say("mic: line %u: SYNC echo canceller %s (%u)", line, r == MMSYSERR_NOERROR ? "on" : "refused", r);
    if (r != MMSYSERR_NOERROR)
        return FALSE;
    waveInReset(hw);
    for (i = 0; i < MIC_BUFS; i++) {
        hdr[i].dwFlags &= ~WHDR_DONE;
        hdr[i].dwBytesRecorded = 0;
        waveInAddBuffer(hw, &hdr[i], sizeof(hdr[i]));
    }
    waveInStart(hw);
    return TRUE;
}

typedef struct {
    DWORD raw, dups, sent, add_err;
    int peak;
} MicStats;

#define PROBE_MAX (192000 * MIC_PROBE_MS / 1000 + 8192)
typedef struct {
    BOOL decided;
    DWORD first;               /* first input tick */
    DWORD probe_n;
    BYTE probe[PROBE_MAX];
    DWORD in_rate, out_rate;
    WORD in_ch, out_ch;
    DWORD pos;                 /* resampler, 16.16 */
    int last;                  /* previous input sample (mono) */
    BOOL have_last;
    BYTE out[MIC_CHUNK * MIC_BATCH * 4];
    DWORD out_n;
    char fmt[48];
} Conv;

static DWORD fnv(const void *p, DWORD n)
{
    const BYTE *b = p;
    DWORD h = 2166136261u, i;
    for (i = 0; i < n; i++)
        h = (h ^ b[i]) * 16777619u;
    return h | 1;
}

static int peak16(const void *p, DWORD n, int peak)
{
    const short *s = p;
    DWORD i;
    for (i = 0; i < n / 2; i++) {
        int v = s[i] < 0 ? -s[i] : s[i];
        if (v > peak)
            peak = v;
    }
    return peak;
}

static void conv_reset(Conv *cv)
{
    cv->decided = FALSE;
    cv->first = 0;
    cv->probe_n = 0;
    cv->pos = 0;
    cv->have_last = FALSE;
    cv->out_n = 0;
    strcpy(cv->fmt, "measuring");
}

/* Whole 320-byte chunks, batched MIC_BATCH per USB write; all=TRUE also sends the remainder. */
static void flush_out(Conv *cv, DWORD dt, DWORD *sent, BOOL all)
{
    BYTE msg[(28 + MIC_CHUNK) * MIC_BATCH];
    DWORD off = 0;
    while (cv->out_n - off >= MIC_CHUNK || (all && cv->out_n > off)) {
        DWORD m = 0, k;
        for (k = 0; k < MIC_BATCH && (cv->out_n - off >= MIC_CHUNK || (all && cv->out_n > off)); k++) {
            DWORD c = cv->out_n - off < MIC_CHUNK ? cv->out_n - off : MIC_CHUNK, len = 12 + c;
            BYTE *p = msg + m;
            memcpy(p, "\xAA\x55\xAA\x55\0\0\0\0\x07\0\0\0\xF8\xFF\xFF\xFF", 16);
            memcpy(p + 4, &len, 4);
            memcpy(p + 16, &dt, 4); /* {decType, 0.0f, 3 = AUDIO_INPUT} */
            memset(p + 20, 0, 4);
            p[24] = 3;
            p[25] = p[26] = p[27] = 0;
            memcpy(p + 28, cv->out + off, c);
            m += 28 + c;
            off += c;
            *sent += c;
        }
        akb_send_raw(msg, m);
    }
    if (off) {
        memmove(cv->out, cv->out + off, cv->out_n - off);
        cv->out_n -= off;
    }
}

static __inline short mic_boost(int v)
{
    v = (v * MIC_BOOST_Q8) >> 8;
    return (short)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

/* S16 in_rate/in_ch -> S16 out_rate/out_ch, linear interp on the mono mix,
   MIC_BOOST_Q8 gain with clipping. */
static void convert(Conv *cv, MicStats *st, const BYTE *in, DWORD n, DWORD dt, DWORD *sent)
{
    const short *s = (const short *)in;
    DWORD frames = n / (2u * cv->in_ch), i;
    DWORD step = (DWORD)(((unsigned __int64)cv->in_rate << 16) / cv->out_rate);

    if (cv->in_rate == cv->out_rate && cv->in_ch == cv->out_ch) {
        DWORD off = 0;
        DWORD samples = n / 2;
        while (off < samples) {
            DWORD room = (sizeof(cv->out) - cv->out_n) / 2;
            DWORD c = samples - off < room ? samples - off : room;
            DWORD j;
            for (j = 0; j < c; j++) {
                short o = mic_boost(s[off + j]);
                memcpy(cv->out + cv->out_n, &o, 2);
                cv->out_n += 2;
            }
            off += c;
            st->sent += c * 2;
            flush_out(cv, dt, sent, FALSE);
        }
        return;
    }
    for (i = 0; i < frames; i++) {
        int cur = cv->in_ch == 2 ? (s[2 * i] + s[2 * i + 1]) / 2 : s[i];
        if (!cv->have_last) {
            cv->last = cur;
            cv->have_last = TRUE;
        }
        while (cv->pos < 0x10000) {
            int v = cv->last + (int)(((__int64)(cur - cv->last) * (int)cv->pos) >> 16);
            short o = mic_boost(v);
            int k;
            for (k = 0; k < cv->out_ch; k++) {
                if (cv->out_n + 2 > sizeof(cv->out))
                    flush_out(cv, dt, sent, FALSE);
                memcpy(cv->out + cv->out_n, &o, 2);
                cv->out_n += 2;
                st->sent += 2;
            }
            cv->pos += step;
        }
        cv->pos -= 0x10000;
        cv->last = cur;
    }
    flush_out(cv, dt, sent, FALSE);
}

/* After MIC_PROBE_MS: pick the common PCM format closest to the measured byte rate. */
static void decide_format(Conv *cv, MicStats *st, DWORD dt, DWORD *sent)
{
    static const DWORD rates[] = { 8000, 11025, 16000, 22050, 24000, 32000, 44100, 48000 };
    DWORD ms = GetTickCount() - cv->first, measured, best_err = 0xFFFFFFFF, nominal;
    unsigned i, c;

    if (ms < 50)
        ms = 50;
    measured = (DWORD)((unsigned __int64)cv->probe_n * 1000 / ms);
    nominal = cv->out_rate * cv->out_ch * 2;
    cv->in_rate = cv->out_rate;
    cv->in_ch = cv->out_ch;
    if (measured < nominal * 4 / 5 || measured > nominal * 5 / 4) {
        for (c = 1; c <= 2; c++)
            for (i = 0; i < sizeof(rates) / sizeof(*rates); i++) {
                DWORD br = rates[i] * c * 2, err = br > measured ? br - measured : measured - br;
                if (err < best_err) {
                    best_err = err;
                    cv->in_rate = rates[i];
                    cv->in_ch = (WORD)c;
                }
            }
    }
    _snprintf(cv->fmt, sizeof(cv->fmt), "%lu Hz %u ch%s", cv->in_rate, cv->in_ch,
              cv->in_rate == cv->out_rate && cv->in_ch == cv->out_ch ? "" : " (converted)");
    mic_say("mic: input measured %lu B/s over %lu ms (requested %lu B/s) -> treated as %s", measured, ms, nominal,
            cv->fmt);
    cv->decided = TRUE;
    convert(cv, st, cv->probe, cv->probe_n, dt, sent);
    cv->probe_n = 0;
}

static void feed_input(Conv *cv, MicStats *st, const BYTE *in, DWORD n, DWORD dt, DWORD *sent)
{
    if (!cv->first)
        cv->first = GetTickCount();
    if (cv->decided) {
        convert(cv, st, in, n, dt, sent);
        return;
    }
    if (cv->probe_n + n > sizeof(cv->probe))
        n = sizeof(cv->probe) - cv->probe_n;
    memcpy(cv->probe + cv->probe_n, in, n);
    cv->probe_n += n;
}

/* Records until the dongle says stop. FALSE = no line delivered any audio. */
static BOOL mic_session(void)
{
    WAVEFORMATEX wf;
    WAVEHDR hdr[MIC_BUFS];
    BYTE *mem = NULL;
    HWAVEIN hw = NULL;
    DWORD route = 0, rate, bytes, dt = g_mic_dectype, sent = 0, t0 = GetTickCount(), tsec = t0;
    DWORD last_hash[MIC_BUFS], prev_hash = 0, next = 0;
    MicPath paths[4];
    int npaths = mic_paths(paths), i, k, peak = 0, secs_logged = 0, used = -1;
    static Conv cv;
    MicStats st;
    WORD ch;
    BOOL ok = FALSE, aec = FALSE;
    const char *why = "dongle sent stop (Command 2)";

    dectype_format(dt, &rate, &ch);
    bytes = (rate * ch * 2 * MIC_MS / 1000) & ~3u;
    memset(&wf, 0, sizeof(wf));
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = ch;
    wf.nSamplesPerSec = rate;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = (WORD)(ch * 2);
    wf.nAvgBytesPerSec = rate * wf.nBlockAlign;
    if (!(mem = malloc(bytes * MIC_BUFS)))
        goto out;
    memset(last_hash, 0, sizeof(last_hash));
    memset(&st, 0, sizeof(st));
    conv_reset(&cv);

    if (g_good_path >= 0 && g_good_path < npaths && try_path(&paths[g_good_path], &wf, hdr, mem, bytes, &hw, &route))
        used = g_good_path;
    for (k = 0; used < 0 && k < npaths && g_mic_want; k++)
        if (k != g_good_path && try_path(&paths[k], &wf, hdr, mem, bytes, &hw, &route))
            used = k;
    if (used < 0) {
        if (!g_scanned) {
            g_scanned = TRUE;
            scan_lines(&wf);
        }
        goto out;
    }
    if (g_good_path != used)
        mic_say("mic: using line %u (%s) from now on", paths[used].line, paths[used].name);
    g_good_path = used;
    ok = TRUE;
    cv.out_rate = rate;
    cv.out_ch = ch;
    if (rate == AKT_AEC_RATE && ch == 1)
        aec = mic_aec(hw, paths[used].line, hdr);
    while (g_mic_want) {
        DWORD now;
        Sleep(10);
        /* FIFO: the driver returns buffers in queue order. */
        while (hdr[next].dwFlags & WHDR_DONE) {
            DWORD n = hdr[next].dwBytesRecorded, h = n ? fnv(hdr[next].lpData, n) : 0;
            MMRESULT ar;
            st.raw += n;
            int bp = n ? peak16(hdr[next].lpData, n, 0) : 0;
            /* zero buffers are real silence, not duplicates */
            if (bp && (h == last_hash[next] || h == prev_hash)) {
                st.dups++;
            } else if (n) {
                if (bp > st.peak)
                    st.peak = bp;
                feed_input(&cv, &st, (const BYTE *)hdr[next].lpData, n, dt, &sent);
            }
            last_hash[next] = h;
            prev_hash = h;
            hdr[next].dwFlags &= ~WHDR_DONE;
            hdr[next].dwBytesRecorded = 0;
            if ((ar = waveInAddBuffer(hw, &hdr[next], sizeof(hdr[next]))) != MMSYSERR_NOERROR && !st.add_err) {
                st.add_err = ar;
                mic_say("mic: waveInAddBuffer failed (%u)", ar);
            }
            next = (next + 1) % MIC_BUFS;
        }
        if (!cv.decided && cv.first && GetTickCount() - cv.first >= MIC_PROBE_MS)
            decide_format(&cv, &st, dt, &sent);
        now = GetTickCount();
        if (now - tsec >= 1000) {
            /* peak 0 for the first few seconds means the route didn't take */
            if (secs_logged < 6)
                mic_say("mic: line %u: recorded %lu B/s (%lu stale/duplicate buffers), sent %lu B/s, peak %d, input %s",
                        paths[used].line, st.raw, st.dups, st.sent, st.peak, cv.fmt);
            secs_logged++;
            if (st.peak > peak)
                peak = st.peak;
            st.raw = st.dups = st.sent = 0;
            st.peak = 0;
            tsec = now;
        }
    }
    if (!cv.decided && cv.first)
        decide_format(&cv, &st, dt, &sent);
    flush_out(&cv, dt, &sent, TRUE);
out:
    if (aec)
        akt_aec(paths[used].line, AKT_AEC_IN, FALSE);
    if (hw) {
        waveInReset(hw);
        for (i = 0; i < MIC_BUFS; i++)
            waveInUnprepareHeader(hw, &hdr[i], sizeof(hdr[i]));
        waveInClose(hw);
    }
    if (route)
        akb_rac_release(route);
    if (ok)
        mic_say("mic: stop after %lu ms (%s): %lu bytes sent from line %u, peak level %d", GetTickCount() - t0, why,
                sent, paths[used].line, peak > st.peak ? peak : st.peak);
    else
        mic_say("mic: no line delivered car mic audio; the assistant won't hear anything (see lines above)");
    free(mem);
    return ok;
}

static DWORD WINAPI mic_thread(LPVOID arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(g_mic_wake, INFINITE);
        if (g_mic_want)
            mic_session();
    }
    return 0;
}

/* 0 = leave AutoKit's Command 15 (box mic) alone. */
DWORD mic_mode_command(void)
{
    WCHAR path[MAX_PATH];
    if (akb_app_file(L"boxmic", path))
        return 0;
    return 7;
}

/* Call under the tx lock before sending. Returns buf, or a patched copy
   where Command 15 (box mic) became mic_mode_command(). Streaming parser:
   AutoKit splits messages across host_sends. */
const void *mic_tx_filter(const void *buf, unsigned len)
{
    static BYTE hdr[16], copy[4096];
    static DWORD hn, need, type, plen, ppos;
    const BYTE *b = buf;
    BYTE *out = NULL;
    DWORD mode = 0;
    unsigned i = 0;

    while (i < len) {
        if (hn < 16) {
            hdr[hn++] = b[i++];
            if (hn < 16)
                continue;
            plen = hdr[4] | hdr[5] << 8 | hdr[6] << 16 | (DWORD)hdr[7] << 24;
            type = hdr[8] | hdr[9] << 8 | hdr[10] << 16 | (DWORD)hdr[11] << 24;
            if (hdr[0] != 0xAA || hdr[1] != 0x55 || hdr[2] != 0xAA || hdr[3] != 0x55 || plen > 0x1000000) {
                memmove(hdr, hdr + 1, 15); /* slide and resync */
                hn = 15;
                continue;
            }
            need = plen;
            ppos = 0;
            if (!need)
                hn = 0;
            continue;
        }
        if (type != 8 || plen != 4) {
            DWORD skip = need < len - i ? need : len - i;
            i += skip;
            need -= skip;
            if (!need)
                hn = 0;
            continue;
        }
        if (ppos < 4) {
            /* First byte 0x0F uniquely identifies Command 15 (271, 527, ... don't exist). */
            if (ppos == 0 && b[i] == 15 && (len - i < 4 || (!b[i + 1] && !b[i + 2] && !b[i + 3]))) {
                if (!mode)
                    mode = mic_mode_command();
                if (mode && len <= sizeof(copy)) {
                    if (!out) {
                        memcpy(copy, buf, len);
                        out = copy;
                    }
                    out[i] = (BYTE)mode;
                    mic_say("mic: AutoKit's Command 15 (box mic) -> %lu (%s mic)", mode, mode == 7 ? "car" : "phone");
                }
            }
            ppos++;
        }
        i++;
        if (!--need)
            hn = 0;
    }
    return out ? out : buf;
}

/* Called from the rx parser; never blocks. */
void mic_on_command(DWORD cmd)
{
    if (cmd != 1 && cmd != 2)
        return;
    if (!g_mic_wake) {
        HANDLE th;
        g_mic_wake = CreateEvent(NULL, FALSE, FALSE, NULL);
        if ((th = CreateThread(NULL, 0, mic_thread, NULL, 0, NULL)) != NULL) {
            SetThreadPriority(th, THREAD_PRIORITY_NORMAL); /* must stay below the video decoder */
            CloseHandle(th);
        }
    }
    InterlockedExchange(&g_mic_want, cmd == 1);
    SetEvent(g_mic_wake);
}

void mic_on_input_config(DWORD dectype)
{
    g_mic_dectype = dectype;
}
