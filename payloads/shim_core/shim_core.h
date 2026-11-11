/*
 * Shared on-car logic. Included by both
 *   payloads/boot_shim/boot_shim.c
 *   payloads/sync2hacks_svc/svc.c
 */
#ifndef SHIM_CORE_H
#define SHIM_CORE_H

#include <windows.h>

void shim_run_once(void);

#endif
