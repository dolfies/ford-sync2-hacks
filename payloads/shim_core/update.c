#include "shim_int.h"

#define MAX_PLAN 80
typedef struct {
    char name[32], group[32], ver[9]; /* ver: the build's CRC of what the unit installs */
    char deps[128];
    WCHAR title[80];
    BOOL has_rev; /* a revert= block: undone when an update unticks it */
    BOOL dirty;   /* applying, and it or a unit it builds on differs from the car's */
    BOOL skip;    /* already on the car as this build would put it */
} PlanUnit;
static PlanUnit g_plan[MAX_PLAN];
static int g_nplan;
static char g_prev[MAX_PLAN][32], g_prev_ver[MAX_PLAN][9], g_prev_offered[2048];
static int g_nprev;
static char g_excl[32];
static LONG g_started;
S2HProgress *g_prog;

void pick_exclusive(const char *buf, DWORD size)
{
    char *t = malloc(size + 1), *line, *next, unit[32] = {0};
    if (!t)
        return;
    memcpy(t, buf, size);
    t[size] = 0;
    for (line = t; line && *line; line = next) {
        if ((next = strchr(line, '\n')) != NULL)
            *next++ = 0;
        trim(line);
        if (starts_with(line, "unit=")) {
            strncpy(unit, line + 5, 31);
            unit[31] = 0;
        } else if (!strcmp(line, "exclusive=yes") && !g_excl[0] && is_enabled(unit)) {
            strcpy(g_excl, unit);
        }
    }
    free(t);
    if (g_excl[0])
        sc_logw(L"%hs is exclusive: applying it alone", g_excl);
}

static BOOL was_applied(const char *name)
{
    int i;
    for (i = 0; i < g_nprev; i++)
        if (!strcmp(g_prev[i], name)) return TRUE;
    return FALSE;
}

static PlanUnit *plan_unit(const char *name)
{
    int i;
    for (i = 0; i < g_nplan; i++)
        if (!strcmp(g_plan[i].name, name)) return &g_plan[i];
    return NULL;
}

static void load_prev(void)
{
    char *buf, *line, *next;
    DWORD size;
    g_nprev = 0;
    g_prev_offered[0] = 0;
    if (!read_file_text(INSTALLED_TXT, &buf, &size))
        return;
    for (line = buf; line < buf + size; line = next ? next + 1 : buf + size) {
        next = strchr(line, '\n');
        if (next) *next = 0;
        trim(line);
        if (starts_with(line, "offered=")) {
            strncpy(g_prev_offered, line + 8, sizeof(g_prev_offered) - 1);
        } else if (*line && line[0] != '#' && g_nprev < MAX_PLAN) {
            /* "<unit> <version>" */
            char *sp = strchr(line, ' ');
            g_prev_ver[g_nprev][0] = 0;
            if (sp) {
                *sp = 0;
                strncpy(g_prev_ver[g_nprev], sp + 1, 8);
                g_prev_ver[g_nprev][8] = 0;
            }
            strncpy(g_prev[g_nprev++], line, 31);
        }
    }
    free(buf);
    sc_logw(L"previous install: %d units", g_nprev);
}

static void plan_units(const char *buf, DWORD size)
{
    const char *line = buf, *end;
    char l[200];
    PlanUnit *u = NULL;
    g_nplan = 0;
    while (line < buf + size) {
        end = memchr(line, '\n', buf + size - line);
        if (!end) end = buf + size;
        _snprintf(l, sizeof(l), "%.*s", (int)(end - line < 199 ? end - line : 199), line);
        l[199] = 0;
        trim(l);
        if (starts_with(l, "unit=") && g_nplan < MAX_PLAN) {
            u = &g_plan[g_nplan++];
            memset(u, 0, sizeof(*u));
            strncpy(u->name, l + 5, 31);
        } else if (u && starts_with(l, "title=")) {
            a2w(l + 6, u->title, 80);
        } else if (u && starts_with(l, "group=")) {
            strncpy(u->group, l + 6, 31);
        } else if (u && starts_with(l, "version=")) {
            strncpy(u->ver, l + 8, 8);
        } else if (u && starts_with(l, "depends=")) {
            strncpy(u->deps, l + 8, sizeof(u->deps) - 1);
        } else if (u && !strcmp(l, "revert=1")) {
            u->has_rev = TRUE;
        }
        line = end + 1;
    }
}

BOOL applying(const char *name)
{
    return is_enabled(name) && (!g_excl[0] || !strcmp(name, g_excl));
}

/* Applied before, offered again, unticked now, so undone */
BOOL reverting(const char *name)
{
    PlanUnit *u = plan_unit(name);
    return !g_excl[0] && u && u->has_rev && was_applied(name) && !is_enabled(name);
}

static const char *prev_version(const char *name)
{
    int i;
    for (i = 0; i < g_nprev; i++)
        if (!strcmp(g_prev[i], name)) return g_prev_ver[i];
    return NULL;
}

/* A unit already on the car at this build's version isn't applied again, unless
   a unit it builds on is  or this run reverts something (shared files and values). */
static void plan_skips(int nrev)
{
    int i, more = 1;
    BOOL debug_revert = reverting("debug_logging");
    char tok[32], *p, *c;
    PlanUnit *u, *d;
    for (i = 0; i < g_nplan; i++) {
        const char *pv;
        u = &g_plan[i];
        pv = prev_version(u->name);
        u->dirty = applying(u->name) && (!pv || strcmp(pv, u->ver));
    }
    while (more) {
        more = 0;
        for (i = 0; i < g_nplan; i++) {
            u = &g_plan[i];
            if (u->dirty || !applying(u->name))
                continue;
            for (p = u->deps; *p; p = c ? c + 1 : p + strlen(p)) {
                c = strchr(p, ',');
                _snprintf(tok, sizeof(tok), "%.*s", (int)(c ? c - p : (int)strlen(p)), p);
                tok[31] = 0;
                if ((d = plan_unit(tok)) != NULL && d->dirty) {
                    u->dirty = more = 1;
                    break;
                }
            }
        }
    }
    for (i = 0; i < g_nplan; i++) {
        BOOL replay = nrev != 0;
        u = &g_plan[i];
        /* Only the debug overlay's revert removes files that Car Auto needs
           to put back. Unrelated reverts shouldn't rewrite the AutoKit folder. */
        if (!strcmp(u->name, "autokit"))
            replay = debug_revert;
        else if (!strcmp(u->name, "debug_logging"))
            replay = FALSE;
        u->skip = !replay && applying(u->name) && !u->dirty && (u->has_rev || u->group[0]);
        if (u->skip)
            sc_logw(L"unchanged since the last install: %hs", u->name);
    }
}

BOOL skipping(const char *name)
{
    PlanUnit *u = plan_unit(name);
    return u && u->skip;
}

static void progress_total(void)
{
    int i;
    LONG n = 0;
    for (i = 0; i < g_nplan; i++)
        n += (applying(g_plan[i].name) && !g_plan[i].skip) + reverting(g_plan[i].name);
    g_started = 0;
    if (g_prog) {
        g_prog->done = 0;
        g_prog->total = n;
        g_prog->what[0] = 0;
    }
}

void progress_unit(const char *name, BOOL removing)
{
    PlanUnit *u = plan_unit(name);
    if (!g_prog) return;
    g_prog->done = g_started++;
    _snwprintf((WCHAR *)g_prog->what, 95, removing ? L"Removing: %s" : L"%s", u && u->title[0] ? u->title : L"");
    g_prog->what[95] = 0;
}

static BOOL group_applied_now(const char *group)
{
    int i;
    for (i = 0; i < g_nplan; i++)
        if (!strcmp(g_plan[i].group, group) && applying(g_plan[i].name)) return TRUE;
    return FALSE;
}

static void write_installed(void)
{
    HANDLE f;
    DWORD got;
    char *out = malloc(8192);
    int n = 0, i;
    PlanUnit *u;
    if (!out) return;
    n += _snprintf(out + n, 8192 - n, "# ford-sync2-hacks: the last install; an update's chooser starts from it\noffered=");
    for (i = 0; i < g_nplan; i++)
        n += _snprintf(out + n, 8192 - n, "%s%s", i ? "," : "", g_plan[i].name);
    {
        /* offered before, not by this stick */
        char tok[32], *p = g_prev_offered, *c;
        while (*p) {
            c = strchr(p, ',');
            _snprintf(tok, sizeof(tok), "%.*s", (int)(c ? c - p : (int)strlen(p)), p);
            tok[31] = 0;
            if (*tok && !plan_unit(tok))
                n += _snprintf(out + n, 8192 - n, ",%s", tok);
            p = c ? c + 1 : p + strlen(p);
        }
    }
    n += _snprintf(out + n, 8192 - n, "\n");
    for (i = 0; i < g_nplan; i++)
        if (applying(g_plan[i].name))
            n += _snprintf(out + n, 8192 - n, "%s %s\n", g_plan[i].name, g_plan[i].ver);
    for (i = 0; i < g_nprev; i++) {
        u = plan_unit(g_prev[i]);
        if (!u || (u->group[0] && !group_applied_now(u->group)))
            n += _snprintf(out + n, 8192 - n, "%s %s\n", g_prev[i], g_prev_ver[i]);
    }
    f = CreateFileW(INSTALLED_TXT, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f != INVALID_HANDLE_VALUE) {
        WriteFile(f, out, n, &got, NULL);
        CloseHandle(f);
    }
    free(out);
}

/* Reverts first, so a file or value a reverted unit shares with a kept one is put back by the apply */
ScRunResult sc_run(void)
{
    char *buf;
    DWORD size;
    int i, nrev = 0;
    load_prev();
    if (!read_file_text(MANIFEST_TXT, &buf, &size)) {
        sc_logw(L"update: cannot read manifest.txt");
        return SC_RUN_FAILED;
    }
    pick_exclusive(buf, size);
    plan_units(buf, size);
    free(buf);
    for (i = 0; i < g_nplan; i++)
        nrev += reverting(g_plan[i].name);
    plan_skips(nrev);
    progress_total();
    for (i = 0; i < g_nplan; i++) {
        PlanUnit *u = &g_plan[i];
        if (strcmp(u->name, "autokit") && strcmp(u->name, "debug_logging"))
            continue;
        if (applying(u->name) && !u->skip) {
            if (!backup_autokit()) {
                sc_logw(L"update cancelled: AutoKit backup failed");
                return SC_RUN_BACKUP_FAILED;
            }
            break;
        }
    }
    if (nrev) {
        sc_logw(L"update: %d unticked unit(s) to revert", nrev);
        stop_autokit();
        release_locks();
        sc_apply(SC_REVERT);
    }
    sc_apply(SC_APPLY);
    if (!g_uninstalled)
        write_installed();
    if (g_prog) {
        g_prog->done = g_prog->total;
        wcscpy((WCHAR *)g_prog->what, L"Finishing");
    }
    return SC_RUN_OK;
}
