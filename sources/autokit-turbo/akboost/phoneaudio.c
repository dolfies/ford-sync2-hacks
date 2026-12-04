/*
 * All phone audio, played by us; AutoKit's own waveOut is stubbed.
 *
 * libBoxUSB routes every type-7 PCM piece here with (decType, audioType);
 * each pair gets its own jitter-buffered stream in audioq, mixed into the
 * one output on wave device 7. Music is ducked while a prompt/call/alert is
 * live, from its control message or its audio.
 */
#include <windows.h>

void akb_say(const char *fmt, ...);
UINT akb_wavedev(void);
void *aq_open_device(UINT dev, const WAVEFORMATEX *f, const char *name, int boost_q8, BOOL prompt);
void aq_push(void *s, const BYTE *data, DWORD n, BOOL duck);
void aq_report(void *s);
void aq_report_out(void);

#define PA_MAX 8
#define PA_RETRY_MS 2000

typedef struct {
    DWORD dec, at;    /* decType, audioType */
    void *aq;
    DWORD retry_at;   /* after a failed open: not before this tick */
    DWORD last;       /* last audio */
} PaStream;

static PaStream g_st[PA_MAX];
static int g_nst;
static DWORD g_ctrl_nav, g_ctrl_voice; /* control-message ticks (0 = stopped) */
static CRITICAL_SECTION g_cs;

void akb_audio_init(void)
{
    InitializeCriticalSection(&g_cs);
}

/* The Android app's table. */
static BOOL pa_format(DWORD dec, DWORD *rate, DWORD *ch)
{
    static const DWORD t[8][2] = { { 0, 0 }, { 44100, 2 }, { 44100, 2 }, { 8000, 1 },
                                   { 48000, 2 }, { 16000, 1 }, { 24000, 1 }, { 16000, 2 } };
    if (dec < 1 || dec > 7)
        return FALSE;
    *rate = t[dec][0];
    *ch = t[dec][1];
    return TRUE;
}

static BOOL pa_is_media(DWORD dec, DWORD at)
{
    return at == 1 && (dec == 1 || dec == 2 || dec == 4);
}

static const char *pa_name(DWORD dec, DWORD at)
{
    if (at == 2)
        return "navigation";
    if (pa_is_media(dec, at))
        return "media";
    if (dec == 3)
        return "call";
    return "voice";
}

/* Voice from the dongle comes through quieter than media. Q8, 256 = unity. */
static int pa_boost(DWORD dec, DWORD at)
{
    if (pa_is_media(dec, at))
        return 256;
    if (dec == 3)
        return 512;
    if (at == 2)
        return 320;
    return 384;
}

static BOOL recent(DWORD t, DWORD ms)
{
    return t && GetTickCount() - t < ms;
}

/* Caller holds g_cs. */
static BOOL pa_duck(void)
{
    BOOL nav_now = FALSE, nav_alive = FALSE, voice_now = FALSE, voice_alive = FALSE;
    int i;
    for (i = 0; i < g_nst; i++) {
        if (pa_is_media(g_st[i].dec, g_st[i].at))
            continue;
        if (g_st[i].at == 2) {
            nav_now |= recent(g_st[i].last, 400);
            nav_alive |= recent(g_st[i].last, 2000);
        } else {
            voice_now |= recent(g_st[i].last, 400);
            voice_alive |= recent(g_st[i].last, 2000);
        }
    }
    return nav_now || voice_now || (g_ctrl_nav && (recent(g_ctrl_nav, 30000) || nav_alive)) ||
           (g_ctrl_voice && (recent(g_ctrl_voice, 30000) || voice_alive));
}

__declspec(dllexport) void akb_audio_pcm(DWORD dec, DWORD at, const BYTE *pcm, DWORD n)
{
    PaStream *st = NULL;
    DWORD rate, ch;
    int i;

    if (!pa_format(dec, &rate, &ch))
        return;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < g_nst; i++)
        if (g_st[i].dec == dec && g_st[i].at == at)
            st = &g_st[i];
    if (!st && g_nst < PA_MAX) {
        st = &g_st[g_nst++];
        memset(st, 0, sizeof(*st));
        st->dec = dec;
        st->at = at;
    }
    if (st && !st->aq && (int)(GetTickCount() - st->retry_at) >= 0) {
        WAVEFORMATEX f;
        memset(&f, 0, sizeof(f));
        f.wFormatTag = WAVE_FORMAT_PCM;
        f.nChannels = (WORD)ch;
        f.nSamplesPerSec = rate;
        f.wBitsPerSample = 16;
        f.nBlockAlign = (WORD)(ch * 2);
        f.nAvgBytesPerSec = rate * ch * 2;
        /* only music and calls stream */
        if (!(st->aq = aq_open_device(akb_wavedev(), &f, pa_name(dec, at), pa_boost(dec, at),
                                      !pa_is_media(dec, at) && dec != 3)))
            st->retry_at = GetTickCount() + PA_RETRY_MS;
    }
    if (st && st->aq) {
        st->last = GetTickCount() | 1;
        aq_push(st->aq, pcm, n, pa_is_media(dec, at) && pa_duck());
    }
    LeaveCriticalSection(&g_cs);
}

__declspec(dllexport) void akb_audio_ctrl(DWORD dec, DWORD at, DWORD cmd)
{
    DWORD now = GetTickCount() | 1;
    (void)dec;
    EnterCriticalSection(&g_cs);
    switch (cmd) {
    case 6: /* NAVI_START */
        g_ctrl_nav = now;
        break;
    case 7: /* NAVI_STOP */
        g_ctrl_nav = 0;
        break;
    case 2: /* OUTPUT_STOP */
        if (at == 2)
            g_ctrl_nav = 0;
        break;
    case 4:  /* PHONECALL_START */
    case 8:  /* SIRI_START */
    case 12: /* ALERT_START (ringtone) */
    case 14: /* PHONECALL_INCOMING */
        g_ctrl_voice = now;
        break;
    case 5:
    case 9:
    case 13:
        g_ctrl_voice = 0;
        break;
    }
    LeaveCriticalSection(&g_cs);
}

void akb_audio_report(void)
{
    int i;
    EnterCriticalSection(&g_cs);
    for (i = 0; i < g_nst; i++)
        if (g_st[i].aq)
            aq_report(g_st[i].aq);
    LeaveCriticalSection(&g_cs);
    aq_report_out();
}
