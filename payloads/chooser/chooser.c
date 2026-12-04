/*
 * On-screen install chooser (touchscreen).
 *
 * Reads manifest.txt, writes choices.txt in the stick's sync2hacks folder
 * (the command line, else our own folder). Ford's UI is hidden while it runs
 * (common/ford_ui.h); hardware buttons are left to Ford (EVM key messages are
 * broadcast, so anything we did with them Ford would do too).
 *
 * Cancel exits 1. Install writes choices.txt; when the shim created
 * APPLY_EVENT we set it and stay up as the "Installing" screen until
 * QUIT_EVENT, so Ford's UI stays hidden until the shim reboots. With an older
 * shim (no event) we exit 0 instead.
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include "../common/ford_ui.h"
#include "../common/progress.h"

static WCHAR MANIFEST_TXT[MAX_PATH], CHOICES_TXT[MAX_PATH], LOG_TXT[MAX_PATH];

/* Record of the last install */
#define INSTALLED_TXT L"\\Sync2Hacks\\installed.txt"
static BOOL g_update;
static char g_prev_offered[2048], g_prev_applied[2048]; /* comma-separated */
#define MAX_PREV 80
static char g_prev_name[MAX_PREV][32], g_prev_ver[MAX_PREV][9];
static int g_nprev;
static S2HProgress *g_prog;

#define APPLY_EVENT L"Sync2Hacks/ChooserApply"
#define QUIT_EVENT  L"Sync2Hacks/ChooserQuit"
/* the shim reboots long before this; if it died, give the screen back */
#define INSTALL_CAP_MS (10 * 60 * 1000)

#define SCREEN_W 800
#define SCREEN_H 480
#define MAX_UNITS 64

static HANDLE g_log = INVALID_HANDLE_VALUE;

static void logw(const WCHAR *fmt, ...)
{
    WCHAR w[512];
    char a[1024];
    va_list ap;
    DWORD n, got;
    va_start(ap, fmt);
    _vsnwprintf(w, 511, fmt, ap);
    va_end(ap);
    w[511] = 0;
    n = WideCharToMultiByte(CP_UTF8, 0, w, -1, a, sizeof(a) - 2, NULL, NULL);
    if (!n) return;
    a[n - 1] = '\r';
    a[n] = '\n';
    if (g_log != INVALID_HANDLE_VALUE)
        WriteFile(g_log, a, n + 1, &got, NULL);
    OutputDebugStringW(w);
}

typedef struct {
    char name[32];
    char title[80];
    char deps[128];      /* comma-separated */
    char desc[160];
    BOOL default_on;
    BOOL hidden;
    BOOL exclusive;      /* when ticked, every other unit is off and can't be ticked */
    BOOL forced;         /* -i at build time: ticked by default even when updating */
    char version[9];     /* differs from the car's = an update */
    char group[32];      /* radio group: one row, at most one member ticked */
    char follow[128];    /* comma-separated leader-group members that pick this one */
    char conflicts[128]; /* comma-separated: ticking either unticks the other */

    BOOL want;           /* the user's tick */
    BOOL enabled;
    BOOL by_dep;         /* enabled only because something else depends on us */
    BOOL locked;         /* an exclusive unit is ticked */
    BOOL pinned;         /* group row set by the user: stops following */
} Unit;

static Unit g_units[MAX_UNITS];
static int g_nunits;

static void trim(char *s)
{
    char *end = s + strlen(s);
    while (end > s && (end[-1] == '\r' || end[-1] == '\n' || end[-1] == ' '))
        *--end = 0;
    while (*s == ' ') memmove(s, s + 1, strlen(s));
}

static void copy_bounded(char *dst, const char *src, int cap)
{
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}

static BOOL parse_manifest(void)
{
    HANDLE f = CreateFileW(MANIFEST_TXT, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, 0, NULL);
    DWORD size, got;
    char *buf, *line, *next;
    Unit *u = NULL;

    if (f == INVALID_HANDLE_VALUE) {
        logw(L"parse_manifest: can't open %s (err %lu)", MANIFEST_TXT, GetLastError());
        return FALSE;
    }
    size = GetFileSize(f, NULL);
    buf = malloc(size + 1);
    if (!buf || !ReadFile(f, buf, size, &got, NULL)) {
        logw(L"parse_manifest: read failed");
        CloseHandle(f);
        free(buf);
        return FALSE;
    }
    buf[size] = 0;
    CloseHandle(f);

    line = buf;
    while (line < buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (!*line || line[0] == '#') {
        } else if (!strncmp(line, "unit=", 5)) {
            if (g_nunits == MAX_UNITS) break;
            u = &g_units[g_nunits++];
            memset(u, 0, sizeof(*u));
            copy_bounded(u->name, line + 5, sizeof(u->name));
        } else if (u && !strncmp(line, "title=", 6)) {
            copy_bounded(u->title, line + 6, sizeof(u->title));
        } else if (u && !strncmp(line, "default=", 8)) {
            u->default_on = !strcmp(line + 8, "yes");
        } else if (u && !strncmp(line, "hidden=", 7)) {
            u->hidden = !strcmp(line + 7, "yes");
        } else if (u && !strncmp(line, "exclusive=", 10)) {
            u->exclusive = !strcmp(line + 10, "yes");
        } else if (u && !strncmp(line, "forced=", 7)) {
            u->forced = !strcmp(line + 7, "yes");
        } else if (u && !strncmp(line, "version=", 8)) {
            copy_bounded(u->version, line + 8, sizeof(u->version));
        } else if (u && !strncmp(line, "group=", 6)) {
            copy_bounded(u->group, line + 6, sizeof(u->group));
        } else if (u && !strncmp(line, "follow=", 7)) {
            copy_bounded(u->follow, line + 7, sizeof(u->follow));
        } else if (u && !strncmp(line, "conflicts=", 10)) {
            copy_bounded(u->conflicts, line + 10, sizeof(u->conflicts));
        } else if (u && !strncmp(line, "depends=", 8)) {
            copy_bounded(u->deps, line + 8, sizeof(u->deps));
        } else if (u && !strncmp(line, "desc=", 5)) {
            /* keep only the first description line */
            if (!u->desc[0])
                copy_bounded(u->desc, line + 5, sizeof(u->desc));
        }
        line = next ? next + 1 : buf + size;
    }
    free(buf);
    logw(L"parse_manifest: %d units", g_nunits);
    return g_nunits > 0;
}

static void load_installed(void)
{
    HANDLE f = CreateFileW(INSTALLED_TXT, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD size, got;
    char *buf, *line, *next;
    size_t n = 0;
    if (f == INVALID_HANDLE_VALUE)
        return;
    size = GetFileSize(f, NULL);
    buf = malloc(size + 1);
    if (!buf || !ReadFile(f, buf, size, &got, NULL)) {
        CloseHandle(f);
        free(buf);
        return;
    }
    CloseHandle(f);
    buf[got] = 0;
    for (line = buf; line < buf + got; line = next ? next + 1 : buf + got) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (!strncmp(line, "offered=", 8)) {
            copy_bounded(g_prev_offered, line + 8, sizeof(g_prev_offered));
        } else if (*line && line[0] != '#' && g_nprev < MAX_PREV && n + strlen(line) + 2 < sizeof(g_prev_applied)) {
            /* "<unit> <version>" */
            char *sp = strchr(line, ' ');
            g_prev_ver[g_nprev][0] = 0;
            if (sp) {
                *sp = 0;
                copy_bounded(g_prev_ver[g_nprev], sp + 1, sizeof(g_prev_ver[0]));
            }
            copy_bounded(g_prev_name[g_nprev++], line, sizeof(g_prev_name[0]));
            n += _snprintf(g_prev_applied + n, sizeof(g_prev_applied) - n, "%s%s", n ? "," : "", line);
        }
    }
    free(buf);
    g_update = TRUE;
    logw(L"update: previously applied %hs", g_prev_applied);
}

static int find_unit(const char *name)
{
    int i;
    for (i = 0; i < g_nunits; i++)
        if (!strcmp(g_units[i].name, name))
            return i;
    return -1;
}

static void expand_deps(void)
{
    int i, changed = 1;
    while (changed) {
        changed = 0;
        for (i = 0; i < g_nunits; i++) {
            if (!g_units[i].enabled || !g_units[i].deps[0]) continue;
            char tmp[128], *p;
            copy_bounded(tmp, g_units[i].deps, sizeof(tmp));
            for (p = strtok(tmp, ","); p; p = strtok(NULL, ",")) {
                int j = find_unit(p);
                if (j >= 0 && !g_units[j].enabled) {
                    g_units[j].enabled = TRUE;
                    g_units[j].by_dep = TRUE;
                    changed = 1;
                }
            }
        }
    }
}

static void recompute(void)
{
    int i, ex = -1;
    for (i = 0; i < g_nunits && ex < 0; i++)
        if (g_units[i].exclusive && g_units[i].want)
            ex = i;
    for (i = 0; i < g_nunits; i++) {
        Unit *u = &g_units[i];
        u->enabled = ex < 0 ? u->want : i == ex;
        u->by_dep = FALSE;
        u->locked = ex >= 0 && i != ex;
    }
    expand_deps();
}

static BOOL same_group(int a, int b)
{
    return g_units[a].group[0] && !strcmp(g_units[a].group, g_units[b].group);
}

static BOOL in_list(const char *p, const char *name)
{
    size_t n = strlen(name);
    while (*p) {
        if (!strncmp(p, name, n) && (p[n] == ',' || !p[n]))
            return TRUE;
        if (!(p = strchr(p, ',')))
            break;
        p++;
    }
    return FALSE;
}

static BOOL lists(int j, const char *name)
{
    return in_list(g_units[j].follow, name);
}

static void untick_conflicts(int i)
{
    int j;
    for (j = 0; j < g_nunits; j++)
        if (in_list(g_units[i].conflicts, g_units[j].name) || in_list(g_units[j].conflicts, g_units[i].name))
            g_units[j].want = FALSE;
}

static BOOL leads(int head, int k)
{
    int i;
    for (i = 0; i < g_nunits; i++)
        if (same_group(i, head) && lists(k, g_units[i].name))
            return TRUE;
    return FALSE;
}

static void pin_group(int head)
{
    int j;
    for (j = 0; j < g_nunits; j++)
        if (same_group(j, head)) g_units[j].pinned = TRUE;
}

static void follow_from(int head)
{
    int pick = -1, k, j;
    for (j = 0; j < g_nunits; j++)
        if (same_group(j, head) && g_units[j].want) pick = j;
    for (k = 0; k < g_nunits; k++) {
        if (!g_units[k].follow[0] || g_units[k].pinned || !leads(head, k))
            continue;
        for (j = 0; j < g_nunits; j++)
            if (same_group(j, k))
                g_units[j].want = pick >= 0 && lists(j, g_units[pick].name);
    }
}

static BOOL row_head(int i);

static void apply_memory(void)
{
    int i, j, pick;
    BOOL known, settings, forced;
    for (i = 0; i < g_nunits; i++) {
        Unit *u = &g_units[i];
        if (u->hidden || u->exclusive || u->forced)
            continue;
        if (!u->group[0]) {
            if (in_list(g_prev_offered, u->name))
                u->want = in_list(g_prev_applied, u->name);
            continue;
        }
        if (!row_head(i))
            continue;
        known = settings = forced = FALSE;
        pick = -1;
        for (j = 0; j < g_nunits; j++) {
            if (!same_group(j, i)) continue;
            known |= in_list(g_prev_offered, g_units[j].name);
            settings |= g_units[j].default_on;
            forced |= g_units[j].forced;
            if (in_list(g_prev_applied, g_units[j].name))
                pick = j;
        }
        if (known && settings && !forced)
            for (j = 0; j < g_nunits; j++)
                if (same_group(j, i))
                    g_units[j].want = j == pick;
    }
}

static void init_defaults(void)
{
    int i, j;
    for (i = 0; i < g_nunits; i++) {
        g_units[i].want = g_units[i].default_on && !g_units[i].exclusive;
        g_units[i].pinned = FALSE;
    }
    for (i = 0; i < g_nunits; i++)
        if (g_units[i].want)
            for (j = i + 1; j < g_nunits; j++)
                if (same_group(i, j)) g_units[j].want = FALSE;
    /* a follower picked at build time (e.g. custom image) keeps that pick */
    for (i = 0; i < g_nunits; i++)
        if (g_units[i].group[0] && g_units[i].want)
            for (j = 0; j < g_nunits; j++)
                if (same_group(i, j) && g_units[j].follow[0]) pin_group(i);
    for (i = 0; i < g_nunits; i++)
        if (g_units[i].group[0])
            follow_from(i);
    if (g_update)
        apply_memory();
    for (i = 0; i < g_nunits; i++) /* -i picks win, then the first of a pair */
        if (g_units[i].want && g_units[i].forced)
            untick_conflicts(i);
    for (i = 0; i < g_nunits; i++)
        if (g_units[i].want)
            untick_conflicts(i);
    recompute();
}

static BOOL row_head(int i)
{
    int j;
    if (g_units[i].hidden) return FALSE;
    for (j = 0; j < i; j++)
        if (!g_units[j].hidden && same_group(j, i)) return FALSE;
    return TRUE;
}

static int visible_count(void)
{
    int i, n = 0;
    for (i = 0; i < g_nunits; i++)
        if (row_head(i)) n++;
    return n;
}

static int nth_visible(int idx)
{
    int i, n = 0;
    for (i = 0; i < g_nunits; i++) {
        if (!row_head(i)) continue;
        if (n == idx) return i;
        n++;
    }
    return -1;
}

static int group_pick(int head)
{
    int j;
    for (j = head; j < g_nunits; j++)
        if (same_group(j, head) && g_units[j].want) return j;
    return -1;
}

static void group_next(int head)
{
    int cur = group_pick(head), j;
    if (cur >= 0) g_units[cur].want = FALSE;
    for (j = cur < 0 ? head : cur + 1; j < g_nunits; j++)
        if (!g_units[j].hidden && same_group(j, head)) {
            g_units[j].want = TRUE;
            return;
        }
}

static void group_prev(int head)
{
    int cur = group_pick(head), j, prev = -1;
    for (j = head; j < g_nunits; j++) {
        if (g_units[j].hidden || !same_group(j, head)) continue;
        if (j == cur) break;
        prev = j;
    }
    if (cur >= 0) g_units[cur].want = FALSE;
    if (prev >= 0) g_units[prev].want = TRUE;
}

static const char *variant_of(const char *title)
{
    const char *c = strstr(title, ": ");
    return c ? c + 2 : title;
}

static BOOL write_choices(void)
{
    HANDLE f;
    DWORD got;
    char buf[2048];
    int i, n = 0;

    f = CreateFileW(CHOICES_TXT, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        logw(L"write_choices: can't open %s (%lu)", CHOICES_TXT, GetLastError());
        return FALSE;
    }
    n += _snprintf(buf + n, sizeof(buf) - n,
                   "# ford-sync2-hacks choices\n");
    for (i = 0; i < g_nunits && n < (int)sizeof(buf) - 64; i++) {
        if (!g_units[i].enabled) continue;
        n += _snprintf(buf + n, sizeof(buf) - n, "%s\n", g_units[i].name);
    }
    WriteFile(f, buf, n, &got, NULL);
    CloseHandle(f);
    logw(L"write_choices: %d bytes", n);
    return TRUE;
}


/* ---- ui --------------------------------------------------------- */

#define TITLE_H    48
#define ROW_H      56
#define LIST_Y     TITLE_H
#define LIST_ROWS  6
#define LIST_END   (LIST_Y + LIST_ROWS * ROW_H)    /* 384 */
#define DESC_Y     LIST_END                         /* 384..422 */
#define BTN_Y      424
#define BTN_H      52
#define BTN_W      190
#define BTN_X(i)   (8 + (i) * 198)
/* group rows: label | < | variant | > */
#define PREV_X0    330
#define PREV_X1    400
#define NEXT_X0    716
#define NEXT_X1    786
/* confirmation panel */
#define DLG_X0     100
#define DLG_Y0     110
#define DLG_X1     700
#define DLG_Y1     370
#define DLG_BTN_Y0 290
#define DLG_BTN_Y1 350
#define DRAG_PX    16

enum { MODE_LIST, MODE_CONFIRM, MODE_INSTALLING };
enum { HIT_NONE, HIT_ROW, HIT_UP, HIT_DOWN, HIT_CANCEL, HIT_INSTALL, HIT_BACK, HIT_GO };
enum { ZONE_ROW, ZONE_PREV, ZONE_NEXT };

typedef struct {
    int kind, row, zone; /* row: index into the visible rows */
} Hit;

static int g_mode, g_top, g_sel = -1, g_rc = 1;
static BOOL g_quit;
static DWORD g_install_t0;
static HWND g_wnd;
static HANDLE g_quit_ev;

static int max_top(void)
{
    int n = visible_count() - LIST_ROWS;
    return n > 0 ? n : 0;
}

static void set_top(int t)
{
    int m = max_top();
    g_top = t < 0 ? 0 : t > m ? m : t;
}

static int count_selected(int *exclusive)
{
    int i, n = 0;
    *exclusive = -1;
    for (i = 0; i < g_nunits; i++) {
        if (g_units[i].exclusive && g_units[i].enabled)
            *exclusive = i;
        if (row_head(i) && (g_units[i].group[0] ? group_pick(i) >= 0 : g_units[i].enabled))
            n++;
    }
    return n;
}

enum { CH_NONE, CH_ADD, CH_REMOVE, CH_UPDATE, CH_SET };

static const char *prev_version(const char *name)
{
    int i;
    for (i = 0; i < g_nprev; i++)
        if (!strcmp(g_prev_name[i], name)) return g_prev_ver[i];
    return "";
}

static int row_change(int ui)
{
    Unit *u = &g_units[ui];
    int j, pick, had = -1;
    BOOL was;
    if (!g_update)
        return CH_NONE;
    if (u->group[0]) {
        pick = group_pick(ui);
        if (pick < 0)
            return CH_NONE; /* No change */
        for (j = 0; j < g_nunits; j++)
            if (same_group(j, ui) && in_list(g_prev_applied, g_units[j].name)) had = j;
        if (pick != had)
            return CH_SET;
        return strcmp(g_units[pick].version, prev_version(g_units[pick].name)) ? CH_UPDATE : CH_NONE;
    }
    was = in_list(g_prev_applied, u->name);
    if (u->enabled != was)
        return u->enabled ? CH_ADD : CH_REMOVE;
    return u->enabled && strcmp(u->version, prev_version(u->name)) ? CH_UPDATE : CH_NONE;
}

static int count_removed(void)
{
    int i, n = 0;
    for (i = 0; i < g_nunits; i++)
        if (!g_units[i].group[0] && !g_units[i].exclusive && !g_units[i].enabled &&
            in_list(g_prev_applied, g_units[i].name) && !g_units[i].hidden)
            n++;
    return n;
}

static BOOL in(int x, int y, int x0, int y0, int x1, int y1)
{
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

static Hit hit_test(int x, int y)
{
    Hit h = { HIT_NONE, -1, ZONE_ROW };
    int nsel, ex;

    if (g_mode == MODE_INSTALLING)
        return h;
    if (g_mode == MODE_CONFIRM) {
        nsel = count_selected(&ex);
        if (nsel || ex >= 0) {
            if (in(x, y, DLG_X0 + 30, DLG_BTN_Y0, 390, DLG_BTN_Y1)) h.kind = HIT_BACK;
            if (in(x, y, 410, DLG_BTN_Y0, DLG_X1 - 30, DLG_BTN_Y1)) h.kind = HIT_GO;
        } else if (in(x, y, 270, DLG_BTN_Y0, 530, DLG_BTN_Y1)) {
            h.kind = HIT_BACK;
        }
        return h;
    }
    if (y >= LIST_Y && y < LIST_END) {
        int r = g_top + (y - LIST_Y) / ROW_H, ui = nth_visible(r);
        if (ui < 0)
            return h;
        h.kind = HIT_ROW;
        h.row = r;
        if (g_units[ui].group[0])
            h.zone = x >= PREV_X0 && x < PREV_X1 ? ZONE_PREV : x >= NEXT_X0 && x < NEXT_X1 ? ZONE_NEXT : ZONE_ROW;
        return h;
    }
    if (y >= BTN_Y && y < BTN_Y + BTN_H) {
        static const int kinds[4] = { HIT_UP, HIT_DOWN, HIT_CANCEL, HIT_INSTALL };
        int i;
        for (i = 0; i < 4; i++)
            if (x >= BTN_X(i) && x < BTN_X(i) + BTN_W)
                h.kind = kinds[i];
    }
    return h;
}

static void redraw(void)
{
    if (g_wnd)
        InvalidateRect(g_wnd, NULL, FALSE);
}

static void quit(int rc)
{
    g_rc = rc;
    g_quit = TRUE;
    if (g_wnd)
        PostQuitMessage(0);
}

static void start_install(void)
{
    HANDLE ev;
    if (!write_choices())
        return;
    ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, APPLY_EVENT);
    if (!ev) {
        logw(L"no %s (older shim): exit 0", APPLY_EVENT);
        quit(0);
        return;
    }
    SetEvent(ev);
    CloseHandle(ev);
    g_mode = MODE_INSTALLING;
    g_rc = 0;
    g_install_t0 = GetTickCount();
    g_prog = s2h_progress_map();
    logw(L"install handed to the shim");
    if (g_wnd)
        SetTimer(g_wnd, 2, 250, NULL);
    redraw();
}

static void act(Hit h, int x)
{
    int ui, ex;
    (void)x;
    switch (h.kind) {
    case HIT_ROW:
        g_sel = h.row;
        ui = nth_visible(h.row);
        if (ui >= 0 && !g_units[ui].locked) {
            if (!g_units[ui].group[0]) {
                g_units[ui].want = !g_units[ui].want;
                if (g_units[ui].want)
                    untick_conflicts(ui);
            } else {
                if (h.zone == ZONE_PREV)
                    group_prev(ui);
                else
                    group_next(ui);
                pin_group(ui);
                follow_from(ui);
            }
            recompute();
        }
        break;
    case HIT_UP:
        set_top(g_top - LIST_ROWS);
        break;
    case HIT_DOWN:
        set_top(g_top + LIST_ROWS);
        break;
    case HIT_CANCEL:
        logw(L"user cancelled");
        quit(1);
        break;
    case HIT_INSTALL:
        g_mode = MODE_CONFIRM;
        break;
    case HIT_BACK:
        g_mode = MODE_LIST;
        break;
    case HIT_GO:
        if (count_selected(&ex) || ex >= 0)
            start_install();
        break;
    }
    redraw();
}

static Hit g_press;
static int g_down_x, g_down_y, g_down_top;
static BOOL g_pressing, g_dragging;

static void on_down(int x, int y)
{
    g_press = hit_test(x, y);
    g_down_x = x;
    g_down_y = y;
    g_down_top = g_top;
    g_pressing = TRUE;
    g_dragging = FALSE;
    redraw();
}

static void on_move(int x, int y)
{
    (void)x;
    if (!g_pressing || g_mode != MODE_LIST || g_down_y < LIST_Y || g_down_y >= LIST_END)
        return;
    if (!g_dragging && abs(y - g_down_y) < DRAG_PX)
        return;
    g_dragging = TRUE;
    if (g_top != g_down_top + (g_down_y - y) / ROW_H) {
        set_top(g_down_top + (g_down_y - y) / ROW_H);
        redraw();
    }
}

static void on_up(int x, int y)
{
    Hit h = hit_test(x, y);
    BOOL was_tap = g_pressing && !g_dragging;
    g_pressing = FALSE;
    g_dragging = FALSE;
    if (was_tap && h.kind != HIT_NONE && h.kind == g_press.kind && h.row == g_press.row && h.zone == g_press.zone)
        act(h, x);
    else
        redraw();
}

/* ---- drawing --------------------------------------------------------- */

#define C_BG      RGB(0, 0, 0)
#define C_TITLE   RGB(18, 28, 42)
#define C_ROW0    RGB(10, 10, 10)
#define C_ROW1    RGB(20, 20, 20)
#define C_SEL     RGB(28, 44, 64)
#define C_PRESS   RGB(50, 70, 95)
#define C_TEXT    RGB(235, 235, 235)
#define C_DIM     RGB(95, 95, 95)
#define C_HINT    RGB(150, 180, 220)
#define C_GREEN   RGB(69, 161, 128)
#define C_DEPGRN  RGB(40, 92, 74)
#define C_PICK    RGB(255, 220, 80)
#define C_BTN     RGB(48, 48, 48)
#define C_CANCEL  RGB(110, 36, 36)
#define C_PEND    RGB(255, 150, 40)   /* update: this row changes the car */

static HFONT g_fn_title, g_fn_row, g_fn_small, g_fn_big;

static HFONT make_font(int h, int weight)
{
    LOGFONTW lf;
    memset(&lf, 0, sizeof(lf));
    wcscpy(lf.lfFaceName, L"Arial");
    lf.lfCharSet = ANSI_CHARSET;
    lf.lfQuality = DEFAULT_QUALITY;
    lf.lfHeight = h;
    lf.lfWeight = weight;
    return CreateFontIndirectW(&lf);
}

static void fill(HDC dc, int x0, int y0, int x1, int y1, COLORREF c)
{
    RECT r;
    HBRUSH b = CreateSolidBrush(c);
    r.left = x0; r.top = y0; r.right = x1; r.bottom = y1;
    FillRect(dc, &r, b);
    DeleteObject(b);
}

static void frame(HDC dc, int x0, int y0, int x1, int y1, COLORREF c)
{
    fill(dc, x0, y0, x1, y0 + 2, c);
    fill(dc, x0, y1 - 2, x1, y1, c);
    fill(dc, x0, y0, x0 + 2, y1, c);
    fill(dc, x1 - 2, y0, x1, y1, c);
}

static void text(HDC dc, HFONT f, COLORREF c, int x0, int y0, int x1, int y1, UINT fmt, const WCHAR *s)
{
    RECT r;
    r.left = x0; r.top = y0; r.right = x1; r.bottom = y1;
    SelectObject(dc, f);
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, fmt);
}

#define T_LEFT   (DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX)
#define T_CENTER (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX)

static BOOL pressed(int kind, int row, int zone)
{
    return g_pressing && !g_dragging && g_press.kind == kind && g_press.row == row && g_press.zone == zone;
}

static void button(HDC dc, int x0, int y0, int x1, int y1, COLORREF bg, BOOL enabled, BOOL down, const WCHAR *label)
{
    fill(dc, x0, y0, x1, y1, down ? C_PRESS : bg);
    frame(dc, x0, y0, x1, y1, enabled ? RGB(120, 120, 120) : RGB(50, 50, 50));
    text(dc, g_fn_row, enabled ? C_TEXT : C_DIM, x0, y0, x1, y1, T_CENTER, label);
}

static void checkbox(HDC dc, int x, int y, BOOL on, BOOL dep, BOOL locked)
{
    COLORREF edge = locked ? RGB(60, 60, 60) : RGB(170, 170, 170);
    if (on) {
        HPEN pen = CreatePen(PS_SOLID, 3, locked ? RGB(120, 120, 120) : RGB(255, 255, 255));
        POINT p[3];
        HGDIOBJ old;
        fill(dc, x, y, x + 30, y + 30, locked ? RGB(45, 45, 45) : dep ? C_DEPGRN : C_GREEN);
        p[0].x = x + 7;  p[0].y = y + 15;
        p[1].x = x + 13; p[1].y = y + 22;
        p[2].x = x + 24; p[2].y = y + 8;
        old = SelectObject(dc, pen);
        Polyline(dc, p, 3);
        SelectObject(dc, old);
        DeleteObject(pen);
    }
    frame(dc, x, y, x + 30, y + 30, edge);
}

static void draw_row(HDC dc, int r, int y)
{
    int ui = nth_visible(r);
    Unit *u = &g_units[ui];
    WCHAR s[128];
    int ch = row_change(ui);
    COLORREF fg = u->locked ? C_DIM : ch ? C_PEND : u->forced ? C_PICK : C_TEXT;
    static const WCHAR *const tag[] = { L"", L"install", L"remove", L"update", L"" };

    fill(dc, 0, y, SCREEN_W, y + ROW_H,
         pressed(HIT_ROW, r, ZONE_ROW) ? C_PRESS : r == g_sel ? C_SEL : r & 1 ? C_ROW1 : C_ROW0);
    if (u->group[0]) {
        int p = group_pick(ui), glen = (int)(variant_of(u->title) - u->title) - 2;
        char label[80];
        if (glen <= 0) glen = (int)strlen(u->title);
        copy_bounded(label, u->title, glen + 1 < (int)sizeof(label) ? glen + 1 : (int)sizeof(label));
        checkbox(dc, 16, y + 13, p >= 0 && g_units[p].enabled, FALSE, u->locked);
        _snwprintf(s, 127, L"%hs", label);
        s[127] = 0;
        text(dc, g_fn_row, fg, 60, y, PREV_X0 - 6, y + ROW_H, T_LEFT, s);
        button(dc, PREV_X0, y + 6, PREV_X1, y + ROW_H - 6, C_BTN, !u->locked, pressed(HIT_ROW, r, ZONE_PREV), L"<");
        button(dc, NEXT_X0, y + 6, NEXT_X1, y + ROW_H - 6, C_BTN, !u->locked, pressed(HIT_ROW, r, ZONE_NEXT), L">");
        _snwprintf(s, 127, ch == CH_UPDATE ? L"%hs (update)" : L"%hs", p >= 0 ? variant_of(g_units[p].title) : "No change");
        s[127] = 0;
        text(dc, g_fn_small, u->locked ? C_DIM : ch ? C_PEND : p >= 0 ? C_PICK : RGB(160, 160, 160),
             PREV_X1, y, NEXT_X0, y + ROW_H, T_CENTER, s);
    } else {
        checkbox(dc, 16, y + 13, u->enabled, u->by_dep, u->locked);
        _snwprintf(s, 127, u->by_dep ? L"%hs  (needed by another pick)" : L"%hs", u->title);
        s[127] = 0;
        text(dc, g_fn_row, fg, 60, y, SCREEN_W - (ch ? 110 : 12), y + ROW_H, T_LEFT, s);
        if (ch)
            text(dc, g_fn_small, C_PEND, SCREEN_W - 106, y, SCREEN_W - 12, y + ROW_H,
                 DT_RIGHT | DT_VCENTER | DT_SINGLELINE, tag[ch]);
    }
}

static void draw_list(HDC dc)
{
    int vn = visible_count(), i, ui;
    WCHAR s[200];

    fill(dc, 0, 0, SCREEN_W, TITLE_H, C_TITLE);
    text(dc, g_fn_title, C_TEXT, 16, 0, 560, TITLE_H, T_LEFT,
         g_update ? L"sync2hacks update: tap to choose" : L"sync2hacks: tap to choose");
    _snwprintf(s, 63, L"%d-%d of %d", vn ? g_top + 1 : 0,
               g_top + LIST_ROWS < vn ? g_top + LIST_ROWS : vn, vn);
    text(dc, g_fn_small, C_HINT, 560, 0, SCREEN_W - 16, TITLE_H, DT_RIGHT | DT_VCENTER | DT_SINGLELINE, s);

    for (i = 0; i < LIST_ROWS && g_top + i < vn; i++)
        draw_row(dc, g_top + i, LIST_Y + i * ROW_H);

    ui = g_sel >= 0 ? nth_visible(g_sel) : -1;
    if (ui >= 0) {
        const char *d = g_units[ui].desc;
        if (g_units[ui].group[0]) {
            int p = group_pick(ui);
            d = p >= 0 ? g_units[p].desc : "Left as it is on the car.";
        }
        if (g_units[ui].locked)
            d = "Locked while the uninstall is ticked.";
        _snwprintf(s, 199, g_units[ui].forced ? L"Ticked by this stick. %hs" : L"%hs", d);
    } else {
        wcscpy(s, L"Tap a row to tick or untick it.");
    }
    s[199] = 0;
    text(dc, g_fn_small, ui >= 0 ? C_TEXT : C_HINT, 16, DESC_Y, SCREEN_W - 16, BTN_Y - 2,
         DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX, s);

    button(dc, BTN_X(0), BTN_Y, BTN_X(0) + BTN_W, BTN_Y + BTN_H, C_BTN, g_top > 0, pressed(HIT_UP, -1, ZONE_ROW), L"Scroll up");
    button(dc, BTN_X(1), BTN_Y, BTN_X(1) + BTN_W, BTN_Y + BTN_H, C_BTN, g_top < max_top(),
           pressed(HIT_DOWN, -1, ZONE_ROW), L"Scroll down");
    button(dc, BTN_X(2), BTN_Y, BTN_X(2) + BTN_W, BTN_Y + BTN_H, C_CANCEL, TRUE, pressed(HIT_CANCEL, -1, ZONE_ROW), L"Cancel");
    button(dc, BTN_X(3), BTN_Y, BTN_X(3) + BTN_W, BTN_Y + BTN_H, C_GREEN, TRUE, pressed(HIT_INSTALL, -1, ZONE_ROW), L"Install");
}

static void draw_confirm(HDC dc)
{
    int ex, n = count_selected(&ex), rm = count_removed();
    WCHAR s[160];

    fill(dc, DLG_X0, DLG_Y0, DLG_X1, DLG_Y1, RGB(24, 24, 24));
    frame(dc, DLG_X0, DLG_Y0, DLG_X1, DLG_Y1, RGB(200, 200, 200));
    if (ex >= 0)
        _snwprintf(s, 159, L"%hs?", g_units[ex].title);
    else if (n && rm)
        _snwprintf(s, 159, L"%s %d item%s and remove %d?", g_update ? L"Update" : L"Install", n,
                   n == 1 ? L"" : L"s", rm);
    else if (n)
        _snwprintf(s, 159, L"%s %d selected item%s?", g_update ? L"Update" : L"Install", n, n == 1 ? L"" : L"s");
    else
        wcscpy(s, L"Nothing is ticked.");
    s[159] = 0;
    text(dc, g_fn_title, C_TEXT, DLG_X0 + 20, DLG_Y0 + 30, DLG_X1 - 20, DLG_Y0 + 100,
         DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX, s);
    if (n || ex >= 0) {
        text(dc, g_fn_small, C_HINT, DLG_X0 + 20, DLG_Y0 + 110, DLG_X1 - 20, DLG_BTN_Y0 - 10, T_CENTER,
             L"SYNC restarts when it's done.");
        button(dc, DLG_X0 + 30, DLG_BTN_Y0, 390, DLG_BTN_Y1, C_BTN, TRUE, pressed(HIT_BACK, -1, ZONE_ROW), L"Back");
        button(dc, 410, DLG_BTN_Y0, DLG_X1 - 30, DLG_BTN_Y1, ex >= 0 ? C_CANCEL : C_GREEN, TRUE,
               pressed(HIT_GO, -1, ZONE_ROW), ex >= 0 ? L"Uninstall" : g_update ? L"Update" : L"Install");
    } else {
        button(dc, 270, DLG_BTN_Y0, 530, DLG_BTN_Y1, C_BTN, TRUE, pressed(HIT_BACK, -1, ZONE_ROW), L"Back");
    }
}

#define BAR_X0 100
#define BAR_X1 700

static void draw_installing(HDC dc)
{
    static const WCHAR *dots[4] = { L"", L".", L"..", L"..." };
    int ex;
    LONG done = g_prog ? g_prog->done : 0, total = g_prog ? g_prog->total : 0;
    WCHAR s[128];
    count_selected(&ex);
    fill(dc, 0, 0, SCREEN_W, SCREEN_H, C_BG);
    _snwprintf(s, 63, L"%s%s", ex >= 0 ? L"Uninstalling" : g_update ? L"Updating" : L"Installing",
               dots[(GetTickCount() / 500) & 3]);
    s[63] = 0;
    text(dc, g_fn_big, C_TEXT, 0, 80, SCREEN_W, 150, T_CENTER, s);
    if (total > 0) {
        if (done > total) done = total;
        fill(dc, BAR_X0, 170, BAR_X1, 200, C_BTN);
        fill(dc, BAR_X0, 170, BAR_X0 + (BAR_X1 - BAR_X0) * done / total, 200, C_GREEN);
        _snwprintf(s, 127, L"%s  (%ld/%ld done)", (const WCHAR *)g_prog->what, done, total);
        s[127] = 0;
        text(dc, g_fn_row, C_TEXT, 0, 210, SCREEN_W, 250, T_CENTER, s);
    }
    text(dc, g_fn_row, C_PICK, 0, 290, SCREEN_W, 340, T_CENTER, L"Do not turn off the car or remove the USB stick.");
    text(dc, g_fn_small, C_HINT, 0, 350, SCREEN_W, 390, T_CENTER, L"SYNC restarts when it's done.");
}

static void paint(HDC dc)
{
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, SCREEN_W, SCREEN_H);
    HGDIOBJ old = SelectObject(mem, bmp);

    SetBkMode(mem, TRANSPARENT);
    fill(mem, 0, 0, SCREEN_W, SCREEN_H, C_BG);
    if (g_mode == MODE_INSTALLING) {
        draw_installing(mem);
    } else {
        draw_list(mem);
        if (g_mode == MODE_CONFIRM)
            draw_confirm(mem);
    }
    BitBlt(dc, 0, 0, SCREEN_W, SCREEN_H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

/* ---- window ----------------------------------------------------------- */

#define TIMER_GUARD 1
#define TIMER_DOTS  2

// Recover from popups (calls, nav) and handle the reverse screen,
// though I have no idea why someone would mod their fucking car while reversing
static void guard(void)
{
    HWND desk = FindWindowW(L"DESKTOP", NULL);
    if (s2h_rvc_active())
        return;
    if ((desk && IsWindowVisible(desk)) || GetForegroundWindow() != g_wnd) {
        ford_ui_hide();
        SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, SCREEN_W, SCREEN_H, SWP_SHOWWINDOW);
        s2h_front(g_wnd);
        redraw();
    }
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    PAINTSTRUCT ps;
    HDC dc;
    switch (m) {
    case WM_PAINT:
        dc = BeginPaint(w, &ps);
        paint(dc);
        EndPaint(w, &ps);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR:
        SetCursor(NULL);
        return TRUE;
    case WM_LBUTTONDOWN:
        SetCapture(w);
        on_down((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_MOUSEMOVE:
        if (wp & MK_LBUTTON)
            on_move((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_LBUTTONUP:
        ReleaseCapture();
        on_up((short)LOWORD(lp), (short)HIWORD(lp));
        return 0;
    case WM_TIMER:
        if (wp == TIMER_GUARD) {
            guard();
        } else if (GetTickCount() - g_install_t0 > INSTALL_CAP_MS) {
            logw(L"no comms from the shim in %d min; giving the screen back", INSTALL_CAP_MS / 60000);
            quit(0);
        } else {
            redraw();
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

static BOOL create_ui(HINSTANCE h)
{
    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.hInstance = h;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"Sync2HacksChooser";
    RegisterClassW(&wc);

    g_fn_title = make_font(26, FW_BOLD);
    g_fn_row = make_font(22, FW_NORMAL);
    g_fn_small = make_font(18, FW_NORMAL);
    g_fn_big = make_font(40, FW_BOLD);

    g_wnd = CreateWindowExW(WS_EX_TOPMOST, L"Sync2HacksChooser", L"chooser",
                            WS_POPUP | WS_VISIBLE, 0, 0, SCREEN_W, SCREEN_H,
                            NULL, NULL, h, NULL);
    if (!g_wnd) {
        logw(L"CreateWindow failed (%lu)", GetLastError());
        return FALSE;
    }
    ford_ui_hide();
    SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, SCREEN_W, SCREEN_H, SWP_SHOWWINDOW);
    s2h_front(g_wnd);
    UpdateWindow(g_wnd);
    SetTimer(g_wnd, TIMER_GUARD, 1000, NULL);
    return TRUE;
}

static int ui_loop(void)
{
    MSG m;
    for (;;) {
        DWORD r = g_quit_ev ? MsgWaitForMultipleObjects(1, &g_quit_ev, FALSE, INFINITE, QS_ALLINPUT)
                            : WAIT_OBJECT_0 + 1;
        if (g_quit_ev && r == WAIT_OBJECT_0) {
            logw(L"shim done; closing");
            return 0;
        }
        if (g_quit_ev) {
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT)
                    return g_rc;
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        } else {
            if (GetMessageW(&m, NULL, 0, 0) <= 0)
                return g_rc;
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        if (g_quit)
            return g_rc;
    }
}

int WINAPI WinMain(HINSTANCE h, HINSTANCE prev, LPWSTR cmd, int show)
{
    WCHAR stick[MAX_PATH];
    DWORD n;
    int rc;
    (void)prev; (void)show;

    if (cmd && cmd[0]) {
        wcsncpy(stick, cmd, MAX_PATH - 1);
        stick[MAX_PATH - 1] = 0;
        n = (DWORD)wcslen(stick);
    } else {
        n = GetModuleFileNameW(NULL, stick, MAX_PATH);
        while (n && stick[n - 1] != L'\\')
            n--;
    }
    while (n && (stick[n - 1] == L'\\' || stick[n - 1] == L' ' || stick[n - 1] == L'"'))
        n--;
    stick[n] = 0;
    _snwprintf(MANIFEST_TXT, MAX_PATH, L"%s\\manifest.txt", stick);
    _snwprintf(CHOICES_TXT, MAX_PATH, L"%s\\choices.txt", stick);
    _snwprintf(LOG_TXT, MAX_PATH, L"%s\\chooser.log", stick);

    g_log = CreateFileW(LOG_TXT, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    logw(L"chooser start");

    if (!parse_manifest()) {
        logw(L"no manifest; exiting");
        return 1;
    }
    load_installed();
    init_defaults();
    g_quit_ev = OpenEventW(EVENT_ALL_ACCESS, FALSE, QUIT_EVENT);

    rc = create_ui(h) ? ui_loop() : 1;
    if (g_wnd)
        DestroyWindow(g_wnd);
    ford_ui_show();
    logw(L"chooser exit %d", rc);

    if (g_log != INVALID_HANDLE_VALUE) CloseHandle(g_log);
    return rc;
}
