/*
 * Paired phones as the dongle reports them.
 */
#ifndef AKT_DEVICES_H
#define AKT_DEVICES_H

#include <windows.h>

#define AKD_MAX_DEV 16

typedef struct {
    char mac[18];   /* "AA:BB:CC:DD:EE:FF" */
    char name[96];  /* UTF-8, cut at a character boundary for display */
    char type[16];  /* "CarPlay", "Android Auto", ... or "" if never seen connecting */
    char last[20];  /* local "YYYY-MM-DD HH:MM" of its last session here, or "" */
    BOOL connected;
} AkDev;

typedef int (*t_akb_dev_list)(AkDev *out, int max, DWORD *seq, BOOL *link);
typedef BOOL (*t_akb_dev_forget)(const char *mac);

#endif
