/*
 * FFmpeg translation layer to the i.MX51's VPU.
 *
 * AutoKit loads avcodec-56.dll, avutil-54.dll and avformat-56.dll by name
 * and runs FFmpeg's classic decoding example on every video message from the
 * dongle; when a picture comes out, AutoKit converts it to RGB and draws it itself.
 * Here the VPU decodes every picture straight into a display overlay, so AutoKit is never
 * given one and its own conversion and drawing never run.
 */
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include "ffapi.h"
#include "akt_files.h"
#include "akdiag.h"

int WINAPI CeGetThreadPriority(HANDLE);
BOOL WINAPI CeSetThreadPriority(HANDLE, int);

#include "overlay.c"
#include "vpu.c"

typedef struct {
    BYTE *buf;
    int len, cap;
} AkxBuf;

typedef struct {
    AkxBuf stash; /* SPS/PPS/SEI waiting for their picture */
    AkxBuf out;   /* stash + picture, handed to AutoKit */
} AkxParser;

#define AKX_STASH_MAX (64 * 1024)

static BOOL akx_append(AkxBuf *b, const BYTE *p, int n)
{
    if (b->len + n > b->cap) {
        int cap = (b->len + n) * 2;
        BYTE *nb = realloc(b->buf, cap);
        if (!nb)
            return FALSE;
        b->buf = nb;
        b->cap = cap;
    }
    memcpy(b->buf + b->len, p, n);
    b->len += n;
    return TRUE;
}

/* Length of the first access unit in b (all of it unless a second one starts
   inside), and whether it holds a picture (VCL NAL) / an IDR picture */
static int akx_first_au(const BYTE *b, int n, BOOL *vcl, BOOL *idr)
{
    int i;
    *vcl = *idr = FALSE;
    for (i = 0; i + 3 < n; i++) {
        int t, start;
        BOOL slice;
        if (b[i] || b[i + 1] || b[i + 2] != 1)
            continue;
        t = b[i + 3] & 0x1F;
        start = i > 0 && !b[i - 1] ? i - 1 : i;
        slice = t == 1 || t == 5;
        if (*vcl && (t == 9 || t == 7 || t == 8 || t == 6 || (t >= 14 && t <= 18) ||
                     (slice && i + 4 < n && (b[i + 4] & 0x80))))
            return start;
        if (t >= 1 && t <= 5)
            *vcl = TRUE;
        if (t == 5)
            *idr = TRUE;
        i += 3;
    }
    return n;
}

__declspec(dllexport) AVCodecParserContext *av_parser_init(int codec_id)
{
    AVCodecParserContext *s = calloc(1, sizeof(*s));
    (void)codec_id;
    if (s && !(s->priv_data = calloc(1, sizeof(AkxParser)))) {
        free(s);
        s = NULL;
    }
    return s;
}

__declspec(dllexport) int av_parser_parse2(AVCodecParserContext *s, AVCodecContext *avctx, uint8_t **poutbuf,
                                           int *poutbuf_size, const uint8_t *buf, int buf_size, int64_t pts,
                                           int64_t dts, int64_t pos)
{
    AkxParser *p = s ? s->priv_data : NULL;
    BOOL vcl, idr;
    int n;

    (void)avctx; (void)pts; (void)dts; (void)pos;
    *poutbuf = NULL;
    *poutbuf_size = 0;
    if (!p || !buf || buf_size <= 0)
        return 0;
    n = akx_first_au(buf, buf_size, &vcl, &idr);
    if (!vcl) {
        /* parameter sets on their own: for the picture that follows */
        if (p->stash.len + n > AKX_STASH_MAX || !akx_append(&p->stash, buf, n))
            p->stash.len = 0;
        return n;
    }
    *poutbuf = (uint8_t *)buf;
    *poutbuf_size = n;
    if (p->stash.len) {
        p->out.len = 0;
        if (akx_append(&p->out, p->stash.buf, p->stash.len) && akx_append(&p->out, buf, n)) {
            *poutbuf = p->out.buf;
            *poutbuf_size = p->out.len;
        }
        p->stash.len = 0;
    }
    s->key_frame = idr;
    return n;
}

__declspec(dllexport) void av_parser_close(AVCodecParserContext *s)
{
    AkxParser *p = s ? s->priv_data : NULL;
    if (p) {
        free(p->stash.buf);
        free(p->out.buf);
        free(p);
    }
    free(s);
}

static const AVCodec akx_h264 = { "h264", "H.264 (i.MX51 VPU)", AVMEDIA_TYPE_VIDEO, AV_CODEC_ID_H264, 0, { 0 } };

__declspec(dllexport) void avcodec_register_all(void)
{
}

__declspec(dllexport) AVCodec *avcodec_find_decoder(int id)
{
    return id == AV_CODEC_ID_H264 ? (AVCodec *)&akx_h264 : NULL;
}

__declspec(dllexport) AVCodecContext *avcodec_alloc_context3(const AVCodec *codec)
{
    AVCodecContext *c = calloc(1, sizeof(*c));
    if (c) {
        c->codec_type = AVMEDIA_TYPE_VIDEO;
        c->codec = codec;
        c->codec_id = codec ? codec->id : AV_CODEC_ID_H264;
        c->pix_fmt = -1;
    }
    return c;
}

__declspec(dllexport) int avcodec_open2(AVCodecContext *c, const AVCodec *codec, void **options)
{
    (void)options;
    if (c && codec) {
        c->codec = codec;
        c->codec_id = codec->id;
    }
    return 0;
}

__declspec(dllexport) int avcodec_close(AVCodecContext *c)
{
    (void)c;
    return 0;
}

__declspec(dllexport) void av_init_packet(AVPacket *pkt)
{
    pkt->buf = NULL;
    pkt->pts = pkt->dts = AV_NOPTS_VALUE;
    pkt->stream_index = 0;
    pkt->flags = 0;
    pkt->side_data = NULL;
    pkt->side_data_elems = 0;
    pkt->duration = 0;
    pkt->destruct = NULL;
    pkt->priv = NULL;
    pkt->pos = -1;
    pkt->convergence_duration = 0;
}

/* AutoKit's packets point into its own (or the parser's) buffers */
__declspec(dllexport) void av_free_packet(AVPacket *pkt)
{
    if (!pkt)
        return;
    pkt->data = NULL;
    pkt->size = 0;
    pkt->buf = NULL;
    pkt->side_data = NULL;
    pkt->side_data_elems = 0;
}

static akd_decode_fn akx_diag;

/* Never gives AutoKit a picture: the VPU has put it on screen already */
__declspec(dllexport) int avcodec_decode_video2(AVCodecContext *avctx, AVFrame *picture, int *got_picture_ptr,
                                                const AVPacket *avpkt)
{
    static BOOL was_paused, wait_idr;
    static int diag_tries;
    int n = avpkt ? avpkt->size : 0, took;
    BOOL sps, pps, idr;
    DWORD us = 0;

    (void)avctx; (void)picture;
    *got_picture_ptr = 0;
    if (!avpkt || !avpkt->data || n <= 0)
        return 0;
    if (!akx_diag && diag_tries < 50) {
        diag_tries++;
        akx_diag = (akd_decode_fn)(void *)akd_get(L"akd_decode");
    }
    /* Reverse camera / power-down: drop everything and afterwards wait for a keyframe */
    if (akv_paused()) {
        if (!was_paused) {
            akv_init_once();
            was_paused = TRUE;
        }
        return n;
    }
    if (was_paused) {
        was_paused = FALSE;
        wait_idr = TRUE;
        akp_request_keyframe();
        akv_log("video resumed; waiting for a keyframe");
    }
    akp_nals(avpkt->data, n, &sps, &pps, &idr);
    if (wait_idr) {
        if (!idr)
            return n;
        wait_idr = FALSE;
    }
    took = akp_decode(avpkt, &us);
    if (akx_diag)
        akx_diag(us, n, took, idr, took ? n : -1, sps ? "VPU (hardware) H.264" : NULL);
    return n;
}
