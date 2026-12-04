#ifndef RXFILTER_H
#define RXFILTER_H

typedef struct {
    unsigned char hdr[16];
    unsigned hn;        /* header bytes of the current message seen */
    int hold;           /* its header is held back until complete */
    int drop;           /* it is being dropped */
    unsigned long left; /* its payload bytes still to come */
    unsigned char q[16];
    unsigned qn;        /* output that didn't fit the last read */
} rxf_t;

void rxf_reset(rxf_t *f);
unsigned rxf_drain(rxf_t *f, unsigned char *out, unsigned cap);
unsigned rxf_run(rxf_t *f, const unsigned char *in, unsigned n, unsigned char *out, unsigned cap, int want,
                 unsigned long drop_type);

#endif
