/*
 * accelcheck.c: src/nvos/accel.c on the build machine (build.sh), over the model of RM in rmmodel.h: CPU mappings, channel
 * privilege, and what is left over after each failure and after close. The mock card cannot show these paths: it runs
 * none of RM. clientcheck.cpp runs the whole user client over the same model.
 *
 * SPDX-License-Identifier: MIT
 */
#include <sys/mman.h>
#include "rmmodel.h"

void *calloc(__SIZE_TYPE__, __SIZE_TYPE__);
void free(void *);
static int fails;
static int asleep;                          /* the PC sleeps: nobody may be in RM or ring */
void model_enter(void) { if (asleep) { printf("accelcheck: FAILED a call into RM while the PC sleeps\n"); fails++; } }
void model_leave(void) {}
void model_failed(const char *what, int line) { printf("accelcheck: FAILED %s (line %d)\n", what, line); fails++; }
void *mk_alloc(size_t n) { return calloc(1, n); }
void mk_free(void *p, size_t n) { free(p); }
void mk_log(const char *fmt, ...) {}
void mk_trace_error(const char *fmt, ...) {}
void mk_trace_pin(const char *fmt, ...) {}
static uint64_t now_ns;
static void (*on_nap)(void);
uint64_t mk_now_ns(void) { return now_ns; }
void mk_sleep_ms(uint32_t ms) { now_ns += ms * 1000000ULL; if (on_nap) on_nap(); }
void mk_delay_us(uint64_t us) {}
uint64_t mk_boot_arg(const char *name, uint64_t def) { return def; }

/* The card may finish a submission before the push returns. Here it does so at the doorbell itself: the register is a page
 * that cannot be written, and the fault handler is a card that is done at once and a completion thread that looks at once. */
void (*signal(int, void (*)(int)))(int);
static nvc_accel_chan *ringing;
static NvU64 ringSeq, ringDone;
static void atDoorbell(int sig)
{
    ringSeq = ringing->seq;
    *(volatile NvU32 *)(ringing->cpu + CHAN_SEM) = 2;
    ringDone = nvc_accel_chan_completed(ringing);
    mprotect((void *)doorbell, 4096, PROT_READ | PROT_WRITE);
}

static void completion(nvc_accel_chan *ch)
{
    volatile NvU32 *sem = (volatile NvU32 *)(ch->cpu + CHAN_SEM), *real = doorbell;
    static const struct { NvU64 seq; NvU32 sem; NvU64 want; } t[] = {
        { 5, 3, 3 }, { 5, 5, 5 }, { 5, 6, 5 }, { 5, 0xffffffff, 5 }, { 5, 0x80000000, 5 }, { 5, 4, 5 },     /* too new, garbage, going back */
        { 0xffffffff, 0xfffffffe, 0xfffffffe }, { 0x100000002, 0xfffffffe, 0xfffffffe }, { 0x100000002, 0xffffffff, 0xffffffff },  /* the low half wraps */
        { 0x100000002, 0, 0x100000000 }, { 0x100000002, 2, 0x100000002 }, { 0x100000002, 3, 0x100000002 },
        { 0x200000001, 0xffffffff, 0x1ffffffff }, { 0x200000001, 1, 0x200000001 } };
    uint64_t s = 0;
    int i;
    doorbell = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(doorbell != MAP_FAILED && !ch->seq && !nvc_accel_chan_completed(ch));
    /* given up (card.c): the job is refused, nothing is written and no doorbell rings */
    { NvU64 was = ch->seq; NvU32 put = ch->put, pro = ch->prologueDone; model_card_gone = 1; doorbellReg = 0x5a5a5a5a;
      CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_ENODEV && ch->seq == was && ch->put == put && ch->prologueDone == (int)pro && doorbellReg == 0x5a5a5a5a);
      model_card_gone = 0; }
    CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_OK && s == 1);
    *sem = 1;
    CHECK(nvc_accel_chan_completed(ch) == 1);
    mprotect((void *)doorbell, 4096, PROT_NONE);
    ringing = ch;
    signal(11, atDoorbell);
    CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_OK && s == 2);
    signal(11, (void (*)(int))0);
    CHECK(ringSeq == 2);                        /* the number is there when the doorbell rings */
    CHECK(ringDone == 2);
    for (i = 0; i < (int)(sizeof t / sizeof t[0]); i++) {
        ch->seq = t[i].seq; *sem = t[i].sem;
        if (nvc_accel_chan_completed(ch) == t[i].want) continue;
        printf("accelcheck: pushed 0x%llx, the card says 0x%x: completed 0x%llx, want 0x%llx\n", (unsigned long long)t[i].seq, t[i].sem,
               (unsigned long long)nvc_accel_chan_completed(ch), (unsigned long long)t[i].want);
        fails++;
    }
    /* room in the ring over the wrap: SLOTS - 1 submissions fit, and all of it is back once the card says so */
    ch->seq = 0x2fffffff0; *sem = 0xfffffff0;
    for (i = 0; nvc_accel_chan_room(ch) && i < 2000; i++) CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_OK);
    CHECK(i == SLOTS - 1 && s == 0x2fffffff0 + SLOTS - 1 && nvc_accel_chan_completed(ch) == 0x2fffffff0);
    *sem = (NvU32)s;
    CHECK(nvc_accel_chan_completed(ch) == s && nvc_accel_chan_room(ch) == GPFIFO_ENTRIES - 1);
    munmap((void *)doorbell, 4096);
    doorbell = real;
}

/* 64-bit releases (Turing, Ampere) lie where the program's own work can write them, too: only what was pushed counts, and it never goes back */
static void completion64(nvc_accel_chan *ch)
{
    static const struct { NvU64 seq, sem, want; } t[] = {
        { 0x500000005, 0x500000003, 0x500000003 }, { 0x500000005, 0x500000006, 0x500000003 }, { 0x500000005, ~0ull, 0x500000003 },
        { 0x500000005, 0, 0x500000003 }, { 0x500000005, 5, 0x500000003 }, { 0x500000005, 0x500000002, 0x500000003 },
        { 0x500000005, 0x500000005, 0x500000005 }, { 0x500000006, 0x500000007, 0x500000005 } };
    const nvc_regs *was = nvc_r;
    nvc_regs r = *nvc_r;
    const NvU64 seq = ch->seq, done = ch->done;
    volatile NvU64 *sem = (volatile NvU64 *)(ch->cpu + CHAN_SEM);
    const NvU64 word = *sem;
    r.sem64 = 1;
    nvc_r = &r;
    ch->done = 0;
    for (int i = 0; i < (int)(sizeof t / sizeof t[0]); i++) {
        ch->seq = t[i].seq; *sem = t[i].sem;
        const NvU64 got = nvc_accel_chan_completed(ch);
        if (got == t[i].want && nvc_accel_chan_room(ch)) continue;
        printf("accelcheck: 64 bit: pushed 0x%llx, the card says 0x%llx: completed 0x%llx, want 0x%llx, room %u\n", (unsigned long long)t[i].seq,
               (unsigned long long)t[i].sem, (unsigned long long)got, (unsigned long long)t[i].want, nvc_accel_chan_room(ch));
        fails++;
    }
    ch->seq = seq; ch->done = done; *sem = word;
    nvc_r = was;
}

/* the sleep that keeps RM (pm.c): what of it lies here */
static nvc_accel_chan *working;
static int naps, wake_to;
static void ends_soon(void) { if (++naps == 5) *(volatile NvU32 *)(working->cpu + CHAN_SEM) = (NvU32)working->seq; }
static void wakes_soon(void) { if (++naps == 5) { asleep = 0; nvc_gate_set(&nvc_card_gate, wake_to); } }
static void falls_asleep(int back) { CHECK(nvc_gate_shut(&nvc_card_gate, 0, nvc_gate_nap)); asleep = 1; naps = 0; wake_to = back; on_nap = wakes_soon; doorbellReg = 0x5a5a5a5a; }
static void sleeps(nvc_accel_conn *c, nvc_accel_chan *ch)
{
    nvc_accel_chan *ch2 = NULL;
    static const uint32_t cls[1] = { 0xce97 }, sub[1] = { 0 };
    volatile NvU32 *sem = (volatile NvU32 *)(ch->cpu + CHAN_SEM);
    uint64_t s = 0, t;
    nvc_accel_bo *b = NULL;
    ch->seq = 7; ch->done = 0; *sem = 7;
    CHECK(nvc_accel_chan_completed(ch) == 7 && !nvc_accel_drain(1000) && !now_ns);          /* nothing to wait for: no wait */
    CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_OK && s == 8);
    working = ch; on_nap = ends_soon; naps = 0;
    CHECK(!nvc_accel_drain(1000) && naps == 5);                                             /* a job that ends */
    CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_OK && s == 9);
    on_nap = 0; t = now_ns;
    CHECK(nvc_accel_drain(1000) == 1 && now_ns - t == 1000 * 1000000ULL);                  /* one that doesn't: its time and no more */
    CHECK(!nvc_accel_chan_run(ch, 0)); t = now_ns;
    CHECK(!nvc_accel_drain(1000) && now_ns == t);                                           /* one that was taken off the card is not waited for */
    CHECK(!nvc_accel_chan_run(ch, 1));
    /* asleep: who comes waits, and goes on where he was */
    falls_asleep(NVC_GATE_OPEN);
    CHECK(!nvc_accel_chan_error(ch) && asleep);                                              /* asleep is not gone, and to ask waits for nothing */
    CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_OK && s == 10 && naps == 5 && doorbellReg != 0x5a5a5a5a);
    falls_asleep(NVC_GATE_OPEN);
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, &b) == AGPU_OK && naps == 5);
    falls_asleep(NVC_GATE_OPEN);
    nvc_accel_bo_free(c, b);
    CHECK(naps == 5);
    /* a second channel, gone again: the list knows only those there are */
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch2) == AGPU_OK && ch2);
    if (ch2) { nvc_accel_chan_free(c, ch2); }
    { int n = 0; for (int i = 0; i < CHANS_KNOWN; i++) n += chan_list[i] != NULL; CHECK(n == 1); }
    *sem = 10;
    /* the card did not come back: everybody is told, nobody waits, nobody calls */
    falls_asleep(NVC_GATE_LOST);
    CHECK(nvc_accel_chan_push(ch, NULL, 0, &s) == AGPU_ENODEV && naps == 5 && doorbellReg == 0x5a5a5a5a && ch->seq == 10);
    asleep = 1; naps = 0; b = NULL;
    CHECK(nvc_accel_chan_error(ch) && nvc_accel_keep_pages());
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, &b) != AGPU_OK && !b);
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch2) != AGPU_OK && !ch2);
    CHECK(!naps);
    asleep = 0; on_nap = 0; nvc_gate_set(&nvc_card_gate, NVC_GATE_OPEN);
    CHECK(!nvc_accel_keep_pages());
}

int main(void)
{
    static const uint32_t cls[1] = { 0xce97 }, sub[1] = { 0 };
    nvc_accel_conn *c = NULL;
    nvc_accel_bo *b = NULL;
    nvc_accel_chan *ch = NULL;
    uint64_t v = 1;
    int idle;
    model_init();
    CHECK(nvc_accel_open(&c) == AGPU_OK && c);
    if (!c) return 1;
    CHECK(nvc_accel_vm_init(c, 1ull << 39, 1ull << 39) == AGPU_OK);
    idle = count(0);

    /* a video memory buffer: never mapped for the CPU, and gone when freed. The card says so too */
    CHECK(!(nvc_accel_features() & AGPU_FEATURE_VRAM_MAP) && nvc_accel_getparam(c, AGPU_PARAM_VRAM_BAR_SIZE, &v) == AGPU_OK && !v);
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, &b) == AGPU_OK && !mapped() && memories() == 1);
    nvc_accel_bo_free(c, b);
    CHECK(!mapped() && !memories() && count(0) == idle);

    /* a channel: its block and error notifier mapped for the kernel, itself still a user's (not privileged) */
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch) == AGPU_OK && ch);
    CHECK(channelPriv == 0 && mapped() == 2);
    if (ch) {
        CHECK(!nvc_accel_chan_error(ch));
        *(volatile NvU16 *)(ch->err + 14) = 0xffff;
        CHECK(nvc_accel_chan_error(ch));
        nvc_accel_chan_free(c, ch);
    }
    CHECK(!mapped());
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch) == AGPU_OK && ch);
    if (ch) { completion(ch); completion64(ch); sleeps(c, ch); nvc_accel_chan_free(c, ch); }
    /* refusals of its CPU mappings reach the caller and leave nothing behind */
    idle = count(0);
    failMap = NV_ERR_NO_MEMORY;
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch) != AGPU_OK && !ch && !mapped() && !memories() && count(0) == idle);
    failMap = 0; failDup = NV_ERR_INVALID_ARGUMENT;
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch) != AGPU_OK && !ch && !mapped() && !memories() && count(0) == idle);
    failDup = 0;

    /* close with a buffer and a channel alive: everything goes but the completion event's client (device, subdevice, event) */
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, &b) == AGPU_OK);
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, 0, &ch) == AGPU_OK && mapped() == 2);
    nvc_accel_close(c);
    CHECK(!mapped() && !memories() && count(0) == 4 && count(NV01_EVENT_KERNEL_CALLBACK_EX) == 1);
    if (fails) return 1;
    printf("accelcheck: ok\n");
    return 0;
}
