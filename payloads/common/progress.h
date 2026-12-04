/*
 * Install progress.
 */
#ifndef S2H_PROGRESS_H
#define S2H_PROGRESS_H

#include <windows.h>

#define S2H_PROGRESS_MAP L"Sync2Hacks/Progress"

typedef struct {
    volatile LONG done, total; /* units */
    WCHAR what[96];            /* the unit being applied or removed */
} S2HProgress;

static __inline S2HProgress *s2h_progress_map(void)
{
    HANDLE m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(S2HProgress),
                                  S2H_PROGRESS_MAP);
    return m ? (S2HProgress *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(S2HProgress)) : NULL;
}

#endif
