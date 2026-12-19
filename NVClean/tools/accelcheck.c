/*
 * accelcheck.c: src/nvos/accel.c on the build machine (build.sh), over the model of RM in rmmodel.h: CPU mappings, channel
 * privilege, and what is left over after each failure and after close. The mock card cannot show these paths: it runs
 * none of RM. clientcheck.cpp runs the whole user client over the same model.
 *
 * SPDX-License-Identifier: MIT
 */
#include "rmmodel.h"

void *calloc(__SIZE_TYPE__, __SIZE_TYPE__);
void free(void *);
static int fails;
void model_enter(void) {}
void model_leave(void) {}
void model_failed(const char *what, int line) { printf("accelcheck: FAILED %s (line %d)\n", what, line); fails++; }
void *mk_alloc(size_t n) { return calloc(1, n); }
void mk_free(void *p, size_t n) { free(p); }
void mk_log(const char *fmt, ...) {}
void mk_trace_error(const char *fmt, ...) {}
void mk_trace_pin(const char *fmt, ...) {}
uint64_t mk_now_ns(void) { return 0; }
void mk_delay_us(uint64_t us) {}
uint64_t mk_boot_arg(const char *name, uint64_t def) { return def; }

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
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, &ch) == AGPU_OK && ch);
    CHECK(channelPriv == 0 && mapped() == 2);
    if (ch) {
        CHECK(!nvc_accel_chan_error(ch));
        *(volatile NvU16 *)(ch->err + 14) = 0xffff;
        CHECK(nvc_accel_chan_error(ch));
        nvc_accel_chan_free(c, ch);
    }
    CHECK(!mapped());
    /* refusals of its CPU mappings reach the caller and leave nothing behind */
    idle = count(0);
    failMap = NV_ERR_NO_MEMORY;
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, &ch) != AGPU_OK && !ch && !mapped() && !memories() && count(0) == idle);
    failMap = 0; failDup = NV_ERR_INVALID_ARGUMENT;
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, &ch) != AGPU_OK && !ch && !mapped() && !memories() && count(0) == idle);
    failDup = 0;

    /* close with a buffer and a channel alive: everything goes but the completion event's client (device, subdevice, event) */
    CHECK(nvc_accel_bo_vram(c, 1 << 20, 4096, 0, &b) == AGPU_OK);
    CHECK(nvc_accel_chan_alloc(c, AGPU_ENGINE_RUNLIST_GR, cls, sub, 1, &ch) == AGPU_OK && mapped() == 2);
    nvc_accel_close(c);
    CHECK(!mapped() && !memories() && count(0) == 4 && count(NV01_EVENT_KERNEL_CALLBACK_EX) == 1);
    if (fails) return 1;
    printf("accelcheck: ok\n");
    return 0;
}
