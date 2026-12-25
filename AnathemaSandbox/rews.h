/* AnathemaSandbox: the memory a question's regexes run in. Any process may load a profile, so what one question holds must
 * be small whatever the profile says: a buffer made when the first regex runs, as large as that regex needs (rounded up),
 * used again by the question's next ones. A regex that needs more than ANX_WS_KEEP (no profile of the system does) runs in
 * one of ANX_WS_BIG buffers that all questions share, one at a time each, for as long as that one match takes (the
 * question's steps bound it). So N questions at once hold at most N * ANX_WS_KEEP + ANX_WS_BIG * ANX_RE_WS_MAX words.
 * The includer defines anx_ws_alloc(words) (contents do not matter, may be NULL), anx_ws_free(p, words),
 * anx_ws_lock(i) and anx_ws_unlock(i): tests/limits_test.c runs it on the host. */
#ifndef ANX_REWS_H
#define ANX_REWS_H
#include "sbeval.h"
#define ANX_WS_KEEP 0x2000u /* 32 KB */
#define ANX_WS_BIG 2
static struct { uint32_t *p, n; } anx_ws_big[ANX_WS_BIG]; /* under anx_ws_lock(i); kept once made */
static uint32_t anx_ws_turn;

static uint32_t *anx_ws_get(struct anx_rews *w, uint32_t need) {
    uint32_t n = 256;
    while (n < need) n *= 2;
    w->big = 0;
    if (need <= ANX_WS_KEEP) {
        if (w->n >= need) return w->p;
        if (w->p) anx_ws_free(w->p, w->n);
        w->p = anx_ws_alloc(n);
        w->n = w->p ? n : 0;
        return w->p;
    }
    if (need > ANX_RE_WS_MAX) return 0; /* refused at load */
    uint32_t i = __atomic_fetch_add(&anx_ws_turn, 1, __ATOMIC_RELAXED) % ANX_WS_BIG;
    anx_ws_lock(i);
    if (anx_ws_big[i].n < need) {
        uint32_t *p = anx_ws_alloc(n);
        if (!p) {
            anx_ws_unlock(i);
            return 0;
        }
        if (anx_ws_big[i].p) anx_ws_free(anx_ws_big[i].p, anx_ws_big[i].n);
        anx_ws_big[i].p = p, anx_ws_big[i].n = n;
    }
    w->big = i + 1;
    return anx_ws_big[i].p;
}
/* after each match: a shared buffer goes to the next question */
static void anx_ws_put(struct anx_rews *w) {
    if (w->big) anx_ws_unlock(w->big - 1);
    w->big = 0;
}
/* after the question */
static void anx_ws_end(struct anx_rews *w) {
    if (w->p) anx_ws_free(w->p, w->n);
    w->p = 0, w->n = 0;
}
#endif
