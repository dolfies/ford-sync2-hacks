/*
 * Client side of akdiag.dll, akturbo's in-process diagnostics.
 */
#ifndef AKDIAG_H
#define AKDIAG_H

#include <windows.h>

/* One avcodec_decode_video2 call. stream: parameter summary when it changed, else NULL */
typedef void (*akd_decode_fn)(DWORD us, DWORD bytes, int got, int key, int ret, const char *stream);

/* One complete CarlinKit message. dir: 0 dongle->host, 1 host->dongle.
   payload holds the first avail (<= len) payload bytes */
typedef void (*akd_usb_fn)(int dir, DWORD type, DWORD len, const BYTE *payload, DWORD avail);

/* One libBoxUSB call returning an error / timing out, or init/close */
typedef void (*akd_usb_event_fn)(const char *what, int ret, DWORD us);

static __inline FARPROC akd_get(const WCHAR *name)
{
    HMODULE m = GetModuleHandleW(L"akdiag.dll");
    return m ? GetProcAddressW(m, name) : NULL;
}

#endif
