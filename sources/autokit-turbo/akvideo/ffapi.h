/*
 * The part of FFmpeg ABI that AutoKit uses.
 * Only the fields AutoKit or we touch are named; the rest is padding, so the
 * sizes and offsets match the real 2.6.3 structs built with this toolchain.
 */
#ifndef AKV_FFAPI_H
#define AKV_FFAPI_H
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

#define AV_CODEC_ID_H264 28
#define AVMEDIA_TYPE_VIDEO 0
#define AV_NOPTS_VALUE ((int64_t)UINT64_C(0x8000000000000000))

typedef struct AVCodec {
    const char *name;          /* 0 */
    const char *long_name;     /* 4 */
    int type;                  /* 8 */
    int id;                    /* 12 */
    int capabilities;          /* 16: AutoKit sets CODEC_FLAG_TRUNCATED if CODEC_CAP_TRUNCATED (8) */
    BYTE pad[100 - 20];
} AVCodec;

typedef struct AVCodecContext {
    const void *av_class;      /* 0 */
    int log_level_offset;      /* 4 */
    int codec_type;            /* 8 */
    const AVCodec *codec;      /* 12 */
    char codec_name[32];       /* 16 */
    int codec_id;              /* 48 */
    BYTE pad1[88 - 52];
    int flags;                 /* 88: written by AutoKit */
    BYTE pad2[120 - 92];
    int width, height;         /* 120, 124: read by AutoKit when a picture comes out (never) */
    BYTE pad3[140 - 128];
    int pix_fmt;               /* 140 */
    BYTE pad4[984 - 144];
} AVCodecContext;

typedef struct AVPacket {
    void *buf;                 /* 0 */
    int pad0;
    int64_t pts;               /* 8 */
    int64_t dts;               /* 16 */
    uint8_t *data;             /* 24 */
    int size;                  /* 28 */
    int stream_index;          /* 32 */
    int flags;                 /* 36 */
    void *side_data;           /* 40 */
    int side_data_elems;       /* 44 */
    int duration;              /* 48 */
    void *destruct;            /* 52 */
    void *priv;                /* 56 */
    int pad1;
    int64_t pos;               /* 64 */
    int64_t convergence_duration; /* 72 */
} AVPacket;                    /* 80 (AutoKit allocates it with av_malloc(80)) */

typedef struct AVCodecParserContext {
    void *priv_data;           /* 0 */
    void *parser;              /* 4 */
    BYTE pad1[224 - 8];
    int key_frame;             /* 224 */
    BYTE pad2[344 - 228];
} AVCodecParserContext;

typedef struct AVFrame {
    uint8_t *data[8];          /* 0 */
    int linesize[8];           /* 32 */
    BYTE pad1[68 - 64];
    int width, height;         /* 68, 72 */
    BYTE pad2[80 - 76];
    int format;                /* 80 */
    int key_frame;             /* 84 */
    BYTE pad3[136 - 88];
    int64_t pts;               /* 136 */
    BYTE pad4[480 - 144];
} AVFrame;

_Static_assert(sizeof(AVCodec) == 100 && offsetof(AVCodec, capabilities) == 16, "AVCodec");
_Static_assert(sizeof(AVCodecContext) == 984 && offsetof(AVCodecContext, codec_id) == 48 &&
                   offsetof(AVCodecContext, flags) == 88 && offsetof(AVCodecContext, width) == 120 &&
                   offsetof(AVCodecContext, pix_fmt) == 140,
               "AVCodecContext");
_Static_assert(sizeof(AVPacket) == 80 && offsetof(AVPacket, pts) == 8 && offsetof(AVPacket, data) == 24 &&
                   offsetof(AVPacket, size) == 28 && offsetof(AVPacket, flags) == 36 &&
                   offsetof(AVPacket, duration) == 48 && offsetof(AVPacket, pos) == 64 &&
                   offsetof(AVPacket, convergence_duration) == 72,
               "AVPacket");
_Static_assert(sizeof(AVCodecParserContext) == 344 && offsetof(AVCodecParserContext, key_frame) == 224,
               "AVCodecParserContext");
_Static_assert(sizeof(AVFrame) == 480 && offsetof(AVFrame, linesize) == 32 && offsetof(AVFrame, width) == 68 &&
                   offsetof(AVFrame, format) == 80 && offsetof(AVFrame, pts) == 136,
               "AVFrame");

#endif
