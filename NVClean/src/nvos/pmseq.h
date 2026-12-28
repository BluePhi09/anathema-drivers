/* pmseq.h: the order of a sleep that keeps the resource manager and its clients (nvc_sleep=2), after NVIDIA's own for Linux (kernel-open/nvidia/nv.c,
 * nv_set_system_power_state and nv_power_management). The order only: pm.c has the steps, tools/pmcheck.c runs it with steps that fail.
 *
 * macOS asks nobody at this point: the machine goes to sleep whatever we say. So a step that fails on the way down undoes nothing; the card is then
 * as good as lost and the wake says so (every client is told "device lost", the screens go the way of a card that did not come back).
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_PMSEQ_H
#define NVCLEAN_PMSEQ_H

/* 0: done */
struct nvc_pm_steps {
    int (*shut)(void);              /* nobody of ours is in a call any more, and nobody gets in */
    void (*drain)(void);            /* the jobs that run may end, for a while; one that doesn't is not waited for */
    int (*jobs_off)(void);          /* RM takes every client channel off the card, a stuck one by its own time limit */
    int (*screens_off)(void);       /* the modesetting core gives its channels back; surfaces and addresses stay */
    int (*save)(void);              /* RM: STANDBY, the used video memory goes to the computer's */
    void (*quiet)(void);            /* no interrupt, no timer, no work item: always, whatever failed before */
    void (*listen)(void);           /* the opposite of quiet */
    int (*restore)(void);           /* RM: RESUME, and the card's own processor answers a question */
    int (*screens_on)(void);        /* the modesetting core and a mode set for every screen that was lit */
    int (*jobs_on)(void);
    void (*open)(void);
    void (*lose)(const char *step); /* the gate says "no" to everybody from now on; said once */
};

struct nvc_pm { int saved; const char *failed; };

static inline int nvc_pm_seq_down(struct nvc_pm *p, const struct nvc_pm_steps *s)
{
    p->saved = 0;
    p->failed = 0;
    if (s->shut()) p->failed = "a call into the driver did not end";
    else {
        s->drain();
        if (s->jobs_off()) p->failed = "the jobs could not be taken off the card";
        else if (s->screens_off()) p->failed = "the screens could not be switched off";
        else if (s->save()) p->failed = "the card's memory could not be saved";
        else p->saved = 1;
    }
    s->quiet();
    return p->saved ? 0 : -1;
}

/* After the card has answered at its address: nothing here is tried twice, for none of NVIDIA's steps undoes itself. */
static inline int nvc_pm_seq_up(struct nvc_pm *p, const struct nvc_pm_steps *s)
{
    if (p->saved) {
        p->saved = 0;
        s->listen();
        if (s->restore()) p->failed = "the card did not start again";
        else if (s->screens_on()) p->failed = "the modesetting core did not start again";
        else if (s->jobs_on()) p->failed = "the jobs could not be put back on the card";
        else { s->open(); return 0; }
        s->quiet();
    }
    s->lose(p->failed ? p->failed : "it was never saved");
    return -1;
}

#endif
