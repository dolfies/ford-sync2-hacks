/*
 * Shared on-car logic.
 */
#ifndef SHIM_CORE_H
#define SHIM_CORE_H

#include <windows.h>

void shim_set_stick(const WCHAR *dir);
BOOL shim_find_stick(HMODULE self);
void shim_run_once(void);
/* An uninstall left files that were in use: svc removes them at boot */
BOOL shim_uninstall_pending(void);
void shim_finish(void);
/* svc at boot: removes the stage-1 loader copy and imported wallpaper */
void shim_boot_tidy(void);
/* Rescue stick / uninstall / a copy that didn't load */
int shim_restore_services(const WCHAR *why);
/* Services pointed at a patched copy that's dead*/
int shim_dead_services(void);
void shim_reboot(void);

#endif
