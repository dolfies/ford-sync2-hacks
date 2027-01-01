#ifndef SHIM_INT_H
#define SHIM_INT_H

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include "shim_core.h"
#include "../common/progress.h"

extern WCHAR g_stick[MAX_PATH], g_chooser[MAX_PATH], g_manifest[MAX_PATH], g_choices[MAX_PATH],
    g_install_log[MAX_PATH], g_finish_log[MAX_PATH];
#define STICK_ROOT     g_stick
#define CHOOSER_STICK  g_chooser
#define MANIFEST_TXT   g_manifest
#define CHOICES_TXT    g_choices
#define INSTALL_LOG    g_install_log
#define FINISH_LOG     g_finish_log

#define CAR_ROOT       L"\\Sync2Hacks"
#define BACKUP_ROOT    CAR_ROOT L"\\backup"
#define CHOOSER_CAR    CAR_ROOT L"\\chooser.exe"
#define SVC_EXE_CAR    CAR_ROOT L"\\sync2hacks_svc.exe"
#define SENTINEL       CAR_ROOT L"\\.installed"
#define TILES_XML      CAR_ROOT L"\\tiles.xml"
/* What the last install applied and offered */
#define INSTALLED_TXT  CAR_ROOT L"\\installed.txt"
/* Reverted files still in use (DLLs Desktop or services.exe loaded): svc deletes them at boot */
#define DELETE_LATER   CAR_ROOT L"\\delete.txt"
#define AKDIR          CAR_ROOT L"\\AutoKit"
#define SEP_ROOT       L"\\SyncExtendedPack"
#define SEP_AKDIR      SEP_ROOT L"\\Apps\\Media\\AutoKit"

extern const BYTE SVC_DEPEND[2];
extern const WCHAR *const k_svc[];

#define MAX_PATCH_CRCS   8
#define MAX_RESTORE_MODS 16
#define MAX_LEFT         64

/* One PatchSwf action */
typedef struct {
    char file[260], src[260];
    DWORD stock[MAX_PATCH_CRCS], prev[MAX_PATCH_CRCS];
    int nstock, nprev;
} PatchAct;

typedef struct {
    char file[260], src[260];
    DWORD mod[MAX_RESTORE_MODS], stock[MAX_PATCH_CRCS];
    int nmod, nstock;
} RestoreAct;

enum { SC_APPLY, SC_REVERT };
typedef enum { SC_RUN_OK, SC_RUN_FAILED, SC_RUN_BACKUP_FAILED } ScRunResult;

extern HANDLE g_log;
extern BOOL g_reverting, g_uninstalled;
/* Deletes that failed this run (in use) */
extern WCHAR g_left[MAX_LEFT][MAX_PATH];
extern int g_nleft;
extern S2HProgress *g_prog;

void sc_logw(const WCHAR *fmt, ...);
void sc_open_log(void);
void a2w(const char *a, WCHAR *w, int cap);
int starts_with(const char *s, const char *pfx);
void trim(char *s);
const WCHAR *wcsistr(const WCHAR *h, const WCHAR *n);
BOOL wexists(const WCHAR *p);
BOOL gone(void);
BOOL read_file_text(const WCHAR *path, char **out, DWORD *out_size);
void append_file(const WCHAR *path, const char *s, DWORD n);
void path_a2w(const char *s, WCHAR *out, int cap);
void ensure_dir(const WCHAR *path);
BOOL copy_file(const WCHAR *src, const WCHAR *dst);
BOOL install_file(const WCHAR *src, const WCHAR *dst);
BOOL copy_tree(const WCHAR *src_dir, const WCHAR *dst_dir);
DWORD crc32_read(HANDLE h, DWORD len);
DWORD file_crc32(const WCHAR *path);
void in_use(const WCHAR *path);
int kill_by_name(const WCHAR *const *names);

BOOL is_enabled(const char *name);

BOOL sc_apply(int mode);

BOOL patch_line(PatchAct *p, const char *line);
BOOL do_patch(const PatchAct *p);
BOOL do_restore(const RestoreAct *r);

BOOL do_reg(const char *key_a, const char *name_a, const char *type_a, const char *val_a);
void do_reg_del(const char *spec);
void do_reg_repl(const char *spec);
BOOL do_reg_brand(const char *spec);
void do_init_sweep(const char *keep_a);

BOOL do_svc_dll(const char *spec);
int restore_services(const WCHAR *only, const WCHAR *why);

void stop_autokit(void);
BOOL backup_autokit(void);
void ak_hold_prelaunch(void);
void ak_release_prelaunch(void);

void release_locks(void);
void nuke_updateservice(void);
void uninstall_finish(void);
void tidy_loaders(void);

void pick_exclusive(const char *buf, DWORD size);
BOOL applying(const char *name);
BOOL reverting(const char *name);
BOOL skipping(const char *name);
void progress_unit(const char *name, BOOL removing);
ScRunResult sc_run(void);

#endif
