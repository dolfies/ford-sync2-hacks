/*
 * Paired phones for akboost's Devices screen.
 *
 * The dongle sends its paired list as type 18 (see akt_devices.h). Which phone
 * is connecting comes as type 35/36 (the 17-char MAC) and in the type 25 JSON
 * {"MDLinkType":"AndroidAuto",...,"btMacAddr":"..","btName":".."}; Plugged
 * (type 2) carries the phone type. The dongle keeps neither the type nor a
 * time per phone, so devices.txt (app folder, "MAC\ttype\tYYYY-MM-DD HH:MM")
 * remembers them from the sessions seen here.
 *
 * Forget = type 18 back with the other lines.
 */
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "akdiag.h"
#include "akt_devices.h"

extern akd_usb_event_fn g_event;
BOOL akb_app_file(const WCHAR *name, WCHAR *path);
void akb_send_raw(const BYTE *msg, DWORD len);

#define RAW_MAX 4096
#define LINE_MAX 260
#define HIST_MAX 32

typedef struct {
    char mac[18], type[16], last[20];
} Hist;

static CRITICAL_SECTION g_dcs;
static BYTE g_raw[RAW_MAX];          /* type 18 payload being received */
static DWORD g_rawn;
static AkDev g_dev[AKD_MAX_DEV];
static char g_line[AKD_MAX_DEV][LINE_MAX]; /* each phone's list line, without "\n" */
static int g_ndev;
static DWORD g_seq = 1;
static BOOL g_link, g_session;
static char g_cur_mac[18], g_cur_type[16];
static Hist g_hist[HIST_MAX];
static int g_nhist = -1;             /* -1: devices.txt not read yet */

static void say(const char *fmt, ...)
{
    char msg[160];
    va_list ap;
    if (!g_event)
        return;
    va_start(ap, fmt);
    _vsnprintf(msg, sizeof(msg) - 1, fmt, ap);
    va_end(ap);
    msg[sizeof(msg) - 1] = 0;
    g_event(msg, 0, 0);
}

static void copy_bounded(char *dst, const char *src, int n, int cap)
{
    if (n > cap - 1)
        n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* UTF-8 name cut to fit `cap` without splitting a character */
static void copy_utf8(char *dst, const char *src, int n, int cap)
{
    if (n > cap - 1) {
        n = cap - 1;
        while (n > 0 && ((BYTE)src[n] & 0xC0) == 0x80)
            n--;
    }
    copy_bounded(dst, src, n, cap);
}

static BOOL is_mac(const char *s)
{
    int i;
    for (i = 0; i < 17; i++) {
        char c = s[i];
        if (i % 3 == 2 ? c != ':' : !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') || (c >= 'a' && c <= 'f')))
            return FALSE;
    }
    return TRUE;
}

static void hist_load(void)
{
    WCHAR path[MAX_PATH];
    char line[96];
    FILE *f;
    g_nhist = 0;
    akb_app_file(L"devices.txt", path);
    if (!(f = _wfopen(path, L"r")))
        return;
    while (g_nhist < HIST_MAX && fgets(line, sizeof(line), f)) {
        char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL, *e;
        if (!t2 || t1 - line != 17 || !is_mac(line))
            continue;
        if ((e = strpbrk(t2 + 1, "\r\n")) != NULL)
            *e = 0;
        copy_bounded(g_hist[g_nhist].mac, line, 17, 18);
        copy_bounded(g_hist[g_nhist].type, t1 + 1, (int)(t2 - t1 - 1), 16);
        copy_bounded(g_hist[g_nhist].last, t2 + 1, (int)strlen(t2 + 1), 20);
        g_nhist++;
    }
    fclose(f);
}

static void hist_save(void)
{
    WCHAR path[MAX_PATH];
    FILE *f;
    int i;
    akb_app_file(L"devices.txt", path);
    if (!(f = _wfopen(path, L"w")))
        return;
    for (i = 0; i < g_nhist; i++)
        fprintf(f, "%s\t%s\t%s\n", g_hist[i].mac, g_hist[i].type, g_hist[i].last);
    fclose(f);
}

static Hist *hist_find(const char *mac)
{
    int i;
    if (g_nhist < 0)
        hist_load();
    for (i = 0; i < g_nhist; i++)
        if (!_stricmp(g_hist[i].mac, mac))
            return &g_hist[i];
    return NULL;
}

/* The connected phone's session, newest first */
static void hist_record(const char *mac, const char *type)
{
    SYSTEMTIME st;
    Hist h;
    int i;
    if (g_nhist < 0)
        hist_load();
    copy_bounded(h.mac, mac, 17, 18);
    copy_bounded(h.type, type, (int)strlen(type), 16);
    GetLocalTime(&st);
    _snprintf(h.last, sizeof(h.last) - 1, "%04u-%02u-%02u %02u:%02u", st.wYear, st.wMonth, st.wDay, st.wHour,
              st.wMinute);
    h.last[sizeof(h.last) - 1] = 0;
    for (i = 0; i < g_nhist && _stricmp(g_hist[i].mac, mac); i++)
        ;
    if (i < g_nhist) {
        if (!h.type[0])
            memcpy(h.type, g_hist[i].type, sizeof(h.type)); /* keep a type learnt earlier */
    } else if (g_nhist == HIST_MAX) {
        i--; /* the oldest goes */
    } else {
        g_nhist++;
    }
    memmove(&g_hist[1], &g_hist[0], sizeof(Hist) * i);
    g_hist[0] = h;
    hist_save();
}

static void fill_extra(AkDev *d)
{
    Hist *h = hist_find(d->mac);
    d->type[0] = d->last[0] = 0;
    if (h) {
        memcpy(d->type, h->type, sizeof(d->type));
        memcpy(d->last, h->last, sizeof(d->last));
    }
    d->connected = g_session && !_stricmp(d->mac, g_cur_mac);
}

static void refresh_extra(void)
{
    int i;
    for (i = 0; i < g_ndev; i++)
        fill_extra(&g_dev[i]);
    g_seq++;
}

static const char *type_name(DWORD phone_type)
{
    switch (phone_type) {
    case 1: return "Android mirror";
    case 3: return "CarPlay";
    case 4: return "iPhone mirror";
    case 5: return "Android Auto";
    case 6: return "HiCar";
    case 7: return "CarLink";
    }
    return "";
}

/* "key":"value" from a bounded JSON text */
static BOOL json_str(const char *js, const char *key, char *out, int cap)
{
    char pat[40];
    const char *s, *e;
    _snprintf(pat, sizeof(pat) - 1, "\"%s\":\"", key);
    pat[sizeof(pat) - 1] = 0;
    if (!(s = strstr(js, pat)))
        return FALSE;
    s += strlen(pat);
    if (!(e = strchr(s, '"')))
        return FALSE;
    copy_bounded(out, s, (int)(e - s), cap);
    return TRUE;
}

static void parse_list(void)
{
    DWORD i = 0;
    int n = 0;
    while (i < g_rawn && n < AKD_MAX_DEV) {
        DWORD s = i, e;
        while (i < g_rawn && g_raw[i] != '\n' && g_raw[i])
            i++;
        e = i;
        while (e > s && g_raw[e - 1] == '\r')
            e--;
        if (e - s >= 17 && is_mac((const char *)g_raw + s) && e - s < LINE_MAX) {
            copy_bounded(g_line[n], (const char *)g_raw + s, (int)(e - s), LINE_MAX);
            copy_bounded(g_dev[n].mac, (const char *)g_raw + s, 17, 18);
            copy_utf8(g_dev[n].name, (const char *)g_raw + s + 17, (int)(e - s - 17), sizeof(g_dev[n].name));
            n++;
        }
        i++;
    }
    g_ndev = n;
    refresh_extra();
    say("devices: the dongle lists %d paired phone(s)", n);
}

void dev_init(void)
{
    InitializeCriticalSection(&g_dcs);
}

/* Type 18 payload bytes [pos, pos + n) as they stream in (feed()) */
void dev_list_bytes(DWORD pos, const BYTE *b, DWORD n)
{
    EnterCriticalSection(&g_dcs);
    if (!pos)
        g_rawn = 0;
    if (pos == g_rawn) {
        DWORD c = RAW_MAX - g_rawn < n ? RAW_MAX - g_rawn : n;
        memcpy(g_raw + g_rawn, b, c);
        g_rawn += c;
    }
    LeaveCriticalSection(&g_dcs);
}

/* Every complete message from the dongle */
void dev_on_msg(DWORD type, const BYTE *cap, DWORD capn, DWORD len)
{
    EnterCriticalSection(&g_dcs);
    switch (type) {
    case 1: /* Open reply */
        g_link = TRUE;
        g_seq++;
        break;
    case 18:
        if (!len)
            g_rawn = 0; /* no payload bytes came through dev_list_bytes */
        if (g_rawn == len)
            parse_list();
        else
            say("devices: paired list cut short (%d of %d bytes); ignored", (int)g_rawn, (int)len);
        break;
    case 35:
    case 36:
        if (capn >= 17 && is_mac((const char *)cap)) {
            copy_bounded(g_cur_mac, (const char *)cap, 17, 18);
            refresh_extra();
        }
        break;
    case 25: {
        char js[513], mac[18], link[24];
        DWORD n = capn < sizeof(js) - 1 ? capn : sizeof(js) - 1;
        memcpy(js, cap, n);
        js[n] = 0;
        if (json_str(js, "btMacAddr", mac, sizeof(mac)) && strlen(mac) == 17 && is_mac(mac) &&
            json_str(js, "MDLinkType", link, sizeof(link))) {
            const char *t = !strcmp(link, "AndroidAuto") ? "Android Auto" : link;
            memcpy(g_cur_mac, mac, sizeof(g_cur_mac));
            copy_bounded(g_cur_type, t, (int)strlen(t), sizeof(g_cur_type));
            if (g_session)
                hist_record(g_cur_mac, g_cur_type);
            refresh_extra();
        }
        break;
    }
    case 2: /* Plugged: u32 phone type */
        g_session = TRUE;
        if (capn >= 4 && !g_cur_type[0]) {
            const char *t = type_name(cap[0] | cap[1] << 8 | cap[2] << 16 | (DWORD)cap[3] << 24);
            copy_bounded(g_cur_type, t, (int)strlen(t), sizeof(g_cur_type));
        }
        if (g_cur_mac[0])
            hist_record(g_cur_mac, g_cur_type);
        refresh_extra();
        break;
    case 4: /* Unplugged */
        g_session = FALSE;
        g_cur_type[0] = 0;
        refresh_extra();
        break;
    }
    LeaveCriticalSection(&g_dcs);
}

/* host_close: the dongle link is gone (the list stays for display) */
void dev_link_down(void)
{
    EnterCriticalSection(&g_dcs);
    g_link = g_session = FALSE;
    g_cur_type[0] = 0;
    refresh_extra();
    LeaveCriticalSection(&g_dcs);
}

__declspec(dllexport) int akb_dev_list(AkDev *out, int max, DWORD *seq, BOOL *link)
{
    int n;
    EnterCriticalSection(&g_dcs);
    n = g_ndev < max ? g_ndev : max;
    memcpy(out, g_dev, sizeof(AkDev) * n);
    if (seq)
        *seq = g_seq;
    if (link)
        *link = g_link;
    LeaveCriticalSection(&g_dcs);
    return n;
}

__declspec(dllexport) BOOL akb_dev_forget(const char *mac)
{
    static BYTE msg[16 + RAW_MAX];
    DWORD len = 0, h[4];
    int i, j, idx = -1, left;

    EnterCriticalSection(&g_dcs);
    for (i = 0; i < g_ndev; i++)
        if (!_stricmp(g_dev[i].mac, mac))
            idx = i;
    if (!g_link || idx < 0) {
        LeaveCriticalSection(&g_dcs);
        say("devices: forget %s refused (%s)", mac, g_link ? "not in the list" : "dongle not connected");
        return FALSE;
    }
    for (i = 0; i < g_ndev; i++) {
        DWORD n = (DWORD)strlen(g_line[i]);
        if (i == idx || len + n + 2 > RAW_MAX)
            continue;
        memcpy(msg + 16 + len, g_line[i], n);
        len += n;
        msg[16 + len++] = '\n';
    }
    msg[16 + len++] = 0;
    for (i = idx, j = idx + 1; j < g_ndev; i++, j++) {
        g_dev[i] = g_dev[j];
        memcpy(g_line[i], g_line[j], LINE_MAX);
    }
    g_ndev--;
    if (g_nhist < 0)
        hist_load();
    for (i = 0; i < g_nhist && _stricmp(g_hist[i].mac, mac); i++)
        ;
    if (i < g_nhist) {
        memmove(&g_hist[i], &g_hist[i + 1], sizeof(Hist) * (g_nhist - i - 1));
        g_nhist--;
        hist_save();
    }
    g_seq++;
    left = g_ndev;
    LeaveCriticalSection(&g_dcs);

    h[0] = 0x55AA55AAu;
    h[1] = len;
    h[2] = 18;
    h[3] = ~(DWORD)18;
    memcpy(msg, h, 16);
    akb_send_raw(msg, 16 + len);
    say("devices: forgot %s; sent the dongle %d remaining phone(s)", mac, left);
    return TRUE;
}
