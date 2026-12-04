/*
 * SYNC's echo canceller. A playback line with it on is the
 * echo reference; a record line with it on gets the cancelled mic.
 */
#ifndef AKT_AEC_H
#define AKT_AEC_H

#include <windows.h>

#define AKT_AEC_RATE 8000
#define AKT_AEC_IN 0
#define AKT_AEC_OUT 1

/* Driver result: 0x0 on, 0x20 not 8 kHz mono, 0x5 nothing open on that line. */
static __inline MMRESULT akt_aec(UINT line, DWORD dir, BOOL on)
{
    typedef MMRESULT (*t_setprop)(UINT, const GUID *, ULONG, LPVOID, ULONG, LPVOID, ULONG);
    static const GUID set = { 0xb8ed20d3, 0x954f, 0x48d8, { 0x8a, 0x71, 0xd1, 0x36, 0xae, 0xb0, 0x8d, 0xb4 } };
    t_setprop fn = (t_setprop)(void *)GetProcAddressW(GetModuleHandleW(L"coredll.dll"), L"waveOutSetProperty");
    DWORD d[2];
    d[0] = line;
    d[1] = dir;
    return fn ? fn(0, &set, on ? 2 : 3, NULL, 0, d, sizeof(d)) : MMSYSERR_NOTSUPPORTED;
}

#endif
