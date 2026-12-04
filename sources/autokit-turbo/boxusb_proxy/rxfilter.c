/*
 * Dongle -> AutoKit stream filter: removes whole messages of one type (the
 * dongle's log upload) from what AutoKit reads, leaving every other byte and
 * read boundary as it was.
 */
#include "rxfilter.h"
#include <string.h>

#define RXF_MAGIC 0x55AA55AAu
#define RXF_MAXLEN 0x1000000u

static unsigned long rd32(const unsigned char *p)
{
    return p[0] | p[1] << 8 | (unsigned long)p[2] << 16 | (unsigned long)p[3] << 24;
}

static void emit(rxf_t *f, const unsigned char *b, unsigned k, unsigned char *out, unsigned cap, unsigned *o)
{
    unsigned c = cap - *o < k ? cap - *o : k;
    memmove(out + *o, b, c);
    *o += c;
    memcpy(f->q + f->qn, b + c, k - c);
    f->qn += k - c;
}

void rxf_reset(rxf_t *f)
{
    memset(f, 0, sizeof(*f));
}

unsigned rxf_drain(rxf_t *f, unsigned char *out, unsigned cap)
{
    unsigned k = f->qn < cap ? f->qn : cap;
    memcpy(out, f->q, k);
    memmove(f->q, f->q + k, f->qn - k);
    f->qn -= k;
    return k;
}

/* in and out may not overlap; call only with q empty and n <= cap */
unsigned rxf_run(rxf_t *f, const unsigned char *in, unsigned n, unsigned char *out, unsigned cap, int want,
                 unsigned long drop_type)
{
    unsigned i = 0, o = 0;
    while (i < n) {
        if (f->hn == 16) {
            unsigned k = f->left < n - i ? (unsigned)f->left : n - i;
            if (!f->drop)
                emit(f, in + i, k, out, cap, &o);
            i += k;
            if (!(f->left -= k))
                f->hn = f->drop = 0;
            continue;
        }
        if (f->hn == 0)
            f->hold = want;
        f->hdr[f->hn++] = in[i++];
        if (!f->hold)
            emit(f, in + i - 1, 1, out, cap, &o);
        if (f->hn < 16)
            continue;
        f->left = rd32(f->hdr + 4);
        if (rd32(f->hdr) != RXF_MAGIC || f->left > RXF_MAXLEN) {
            /* out of sync: let the first byte go and look again */
            if (f->hold)
                emit(f, f->hdr, 1, out, cap, &o);
            memmove(f->hdr, f->hdr + 1, 15);
            f->hn = 15;
            continue;
        }
        if (f->hold && rd32(f->hdr + 8) == drop_type)
            f->drop = 1;
        else if (f->hold)
            emit(f, f->hdr, 16, out, cap, &o);
        if (!f->left)
            f->hn = f->drop = 0;
    }
    return o;
}
