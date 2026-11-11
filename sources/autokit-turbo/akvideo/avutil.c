/*
 * Stub. See avcodec.c
 */
#include <stdlib.h>
#include "ffapi.h"

__declspec(dllexport) void *av_malloc(size_t size)
{
    return malloc(size ? size : 1);
}

__declspec(dllexport) void av_free(void *p)
{
    free(p);
}

__declspec(dllexport) AVFrame *av_frame_alloc(void)
{
    AVFrame *f = calloc(1, sizeof(*f));
    if (f) {
        f->format = -1;
        f->pts = AV_NOPTS_VALUE;
    }
    return f;
}

__declspec(dllexport) void av_frame_free(AVFrame **f)
{
    if (f && *f) {
        free(*f);
        *f = NULL;
    }
}

BOOL WINAPI DllMain(HANDLE inst, DWORD reason, LPVOID reserved)
{
    (void)inst; (void)reason; (void)reserved;
    return TRUE;
}
