/* tmpfile.h: RM's "temporary file" for the video memory over a sleep, in the computer's memory: pieces reserved while the machine still runs, for at the
 * moment of the sleep nothing pages any more and an allocation could wait for ever. No kernel and no NVIDIA headers: tools/pmcheck.c runs it.
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_TMPFILE_H
#define NVCLEAN_TMPFILE_H

#define NVC_FILE_PIECE (1ull << 20)
struct nvc_file { unsigned char **piece; unsigned long long n, room; int open; };

static inline unsigned long long nvc_file_size(const struct nvc_file *f) { return f->n * NVC_FILE_PIECE; }

static inline void nvc_file_drop(struct nvc_file *f, void (*release)(void *, unsigned long long))
{
    while (f->n) release(f->piece[--f->n], NVC_FILE_PIECE);
    if (f->piece) release(f->piece, f->room * sizeof(*f->piece));
    f->piece = 0;
    f->room = 0;
    f->open = 0;
}

/* 0: bytes are there. -1: not all of them, and none is kept; stop() says that it takes too long. */
static inline int nvc_file_make(struct nvc_file *f, unsigned long long bytes, void *(*get)(unsigned long long), void (*release)(void *, unsigned long long),
                                int (*stop)(void))
{
    const unsigned long long want = (bytes + NVC_FILE_PIECE - 1) / NVC_FILE_PIECE;
    nvc_file_drop(f, release);
    if (!want) return 0;
    if (!(f->piece = get(want * sizeof(*f->piece)))) return -1;
    f->room = want;
    while (f->n < want) {
        if (stop() || !(f->piece[f->n] = get(NVC_FILE_PIECE))) { nvc_file_drop(f, release); return -1; }
        f->n++;
    }
    return 0;
}

/* 0: done. -1: it does not fit, nothing is copied. */
static inline int nvc_file_copy(struct nvc_file *f, void *buf, unsigned long long size, unsigned long long at, int write)
{
    unsigned char *b = buf;
    if (!f->open || at > nvc_file_size(f) || size > nvc_file_size(f) - at) return -1;
    while (size) {
        const unsigned long long in = at % NVC_FILE_PIECE, left = NVC_FILE_PIECE - in, k = size < left ? size : left;
        unsigned char *p = f->piece[at / NVC_FILE_PIECE] + in;
        if (write) __builtin_memcpy(p, b, k); else __builtin_memcpy(b, p, k);
        b += k; at += k; size -= k;
    }
    return 0;
}

#endif
