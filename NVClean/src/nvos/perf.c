/*
 * perf.c: what the card's speed depends on besides its load.
 *
 * nvc_power_watch: a laptop's card asks where the power comes from (nv_acpi_get_powersource) and has to be told when that
 * changes, or it goes on with a battery's limits (nv-acpi.c, nv_acpi_powersource_hotplug_event).
 *
 * nvc_perf_log: the card's performance level, power source and temperature in the log (nvc_perflog=S: every S seconds, a line
 * only when something changed). For cards that share a laptop's cooler and power limit, where a speed means little
 * without them. Reads only; ctrl2080perf.h and ctrl2080thermal.h, 620.70.06.
 *
 * SPDX-License-Identifier: MIT
 */
/* NVIDIA's nvos.h, named in full because ours has the same name (check.c) */
#include "../../../../../common/sdk/nvidia/inc/nvos.h"
#include "nvos.h"
#include "../accel.h"
#include "nv-kernel-rmapi-ops.h"
#include "class/cl0000.h"
#include "class/cl0080.h"
#include "class/cl2080.h"
#include "ctrl/ctrl0000/ctrl0000gpu.h"
#include "ctrl/ctrl2080/ctrl2080fb.h"
#include "ctrl/ctrl2080/ctrl2080perf.h"
#include "ctrl/ctrl2080/ctrl2080thermal.h"

#define H_DEV 0x4e430011u
#define H_SUB 0x4e430012u

static NvU32 alloc(NvHandle c, NvHandle parent, NvHandle h, NvU32 cls, void *p)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_ALLOC;
    o.params.alloc.hRoot = c;
    o.params.alloc.hObjectParent = parent;
    o.params.alloc.hObjectNew = h;
    o.params.alloc.hClass = cls;
    o.params.alloc.pAllocParms = NV_PTR_TO_NvP64(p);
    nvc_rmapi_op(&o);
    return o.params.alloc.status;
}

static NvU32 control(NvHandle c, NvHandle h, NvU32 cmd, void *p, NvU32 size)
{
    nvidia_kernel_rmapi_ops_t o;
    mk_memset(&o, 0, sizeof(o));
    o.op = NV04_CONTROL;
    o.params.control.hClient = c;
    o.params.control.hObject = h;
    o.params.control.cmd = cmd;
    o.params.control.params = NV_PTR_TO_NvP64(p);
    o.params.control.paramsSize = size;
    nvc_rmapi_op(&o);
    return o.params.control.status;
}

/* the state is a mask, NV2080_CTRL_PERF_PSTATES_P0 is bit 0: the level's number, or -1 */
static int level(NvU32 mask)
{
    int i;
    for (i = 0; i < 16; i++) if (mask == 1u << i) return i;
    return -1;
}

/* A client of ours with the card's device and subdevice. */
static NvU32 client(NvHandle *c)
{
    NV0000_CTRL_GPU_GET_ID_INFO_V2_PARAMS id;
    NV0080_ALLOC_PARAMETERS dev;
    NV2080_ALLOC_PARAMETERS sub;
    NvU32 st;
    if ((st = alloc(0, 0, 0, NV01_ROOT, c))) return st;
    mk_memset(&id, 0, sizeof(id));
    id.gpuId = nvc_the_dev->nv.gpu_id;
    if ((st = control(*c, *c, NV0000_CTRL_CMD_GPU_GET_ID_INFO_V2, &id, sizeof(id)))) return st;
    mk_memset(&dev, 0, sizeof(dev));
    dev.deviceId = id.deviceInstance;
    dev.hClientShare = *c;
    if ((st = alloc(*c, *c, H_DEV, NV01_DEVICE_0, &dev))) return st;
    mk_memset(&sub, 0, sizeof(sub));
    return alloc(*c, H_DEV, H_SUB, NV20_SUBDEVICE_0, &sub);
}

/* The temperature: GSP reads it, RM has no copy, so an answer shows that both ways between RM and GSP work. */
static NvU32 thermal(NvHandle c, NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_V2_PARAMS *t)
{
    mk_memset(t, 0, sizeof(*t));
    t->clientAPIVersion = THERMAL_SYSTEM_API_VER;
    t->clientAPIRevision = THERMAL_SYSTEM_API_REV;
    t->clientInstructionSizeOf = sizeof(NV2080_CTRL_THERMAL_SYSTEM_INSTRUCTION);
    t->instructionListSize = 1;
    t->instructionList[0].opcode = NV2080_CTRL_THERMAL_SYSTEM_GET_STATUS_SENSOR_READING_OPCODE;
    return control(c, H_SUB, NV2080_CTRL_CMD_THERMAL_SYSTEM_EXECUTE_V2, t, sizeof(*t));
}

/* One at a time: card.c's thread, or the wake while that one waits at the gate. Only RM's words for a card that doesn't answer count; another refusal is an answer. */
NvU32 nvc_gsp_ask(void)
{
    static NvHandle c;
    NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_V2_PARAMS *t = mk_alloc(sizeof(*t));
    NvU32 st = 0;
    if (!t) return 0;
    if (!c && (st = client(&c))) c = 0;
    if (!st) st = thermal(c, t);
    mk_free(t, sizeof(*t));
    if (st == NV_ERR_GPU_IS_LOST || st == NV_ERR_TIMEOUT || st == NV_ERR_RESET_REQUIRED || st == NV_ERR_GPU_IN_FULLCHIP_RESET) return st;
    if (st) mk_log("card: RM refused the call to its processor (0x%x)", st);
    return 0;
}

NvU32 nvc_gsp_answers(void)
{
    NvU32 st;
    if (!nvc_card_enter()) return NV_ERR_GPU_IS_LOST;
    st = nvc_gsp_ask();
    nvc_card_leave();
    return st;
}

/* The video memory RM would have to save. 0: *bytes says it */
int nvc_vram_used(NvU64 *bytes)
{
    static NvHandle c;
    NV2080_CTRL_FB_GET_INFO_V2_PARAMS *p = mk_alloc(sizeof(*p));
    NvU32 st;
    if (!p) return -1;
    if (!nvc_card_enter()) { mk_free(p, sizeof(*p)); return -1; }
    st = c ? 0 : client(&c);
    if (st) c = 0;
    else {
        p->fbInfoListSize = 2;
        p->fbInfoList[0].index = NV2080_CTRL_FB_INFO_INDEX_HEAP_SIZE;       /* both in KiB */
        p->fbInfoList[1].index = NV2080_CTRL_FB_INFO_INDEX_HEAP_FREE;
        st = control(c, H_SUB, NV2080_CTRL_CMD_FB_GET_INFO_V2, p, sizeof(*p));
    }
    nvc_card_leave();
    if (!st) *bytes = p->fbInfoList[0].data > p->fbInfoList[1].data ? (NvU64)(p->fbInfoList[0].data - p->fbInfoList[1].data) << 10 : 0;
    mk_free(p, sizeof(*p));
    return st ? -1 : 0;
}

static void perf_thread(void *arg)
{
    const NvU32 every = (NvU32)(NvUPtr)arg;
    NvHandle c = 0;
    NV2080_CTRL_THERMAL_SYSTEM_EXECUTE_V2_PARAMS *t = mk_alloc(sizeof(*t));
    NvU32 st = 1;
    int lastP = -2, lastT = -1000, lastS = -1;

    if (!t || !nvc_the_dev || !nvc_card_enter()) goto fail;
    st = client(&c);
    nvc_card_leave();
    if (st) goto fail;
    while (nvc_accel_ready()) {
        NV2080_CTRL_PERF_GET_CURRENT_PSTATE_PARAMS p = { 0 };
        NV2080_CTRL_PERF_GET_POWERSTATE_PARAMS s;
        NvU32 sp, ss, stt;
        int temp;
        mk_memset(&s, 0, sizeof(s));
        if (!nvc_card_enter()) break;
        sp = control(c, H_SUB, NV2080_CTRL_CMD_PERF_GET_CURRENT_PSTATE, &p, sizeof(p));
        ss = control(c, H_SUB, NV2080_CTRL_CMD_PERF_GET_POWERSTATE, &s, sizeof(s));
        stt = thermal(c, t);
        nvc_card_leave();
        temp = stt || t->instructionList[0].result ? -999 : t->instructionList[0].operands.getStatusSensorReading.value;
        if (level(p.currPstate) != lastP || temp > lastT + 3 || temp < lastT - 3 || (int)s.powerStateInfo.powerState != lastS) {
            lastP = level(p.currPstate); lastT = temp; lastS = (int)s.powerStateInfo.powerState;
            mk_log("perf: P%d (0x%x), power source %s (0x%x), %d C (0x%x)", lastP, sp,
                   lastS == NV2080_CTRL_PERF_POWER_SOURCE_AC ? "mains" : "battery", ss, temp, stt);
        }
        mk_sleep_ms(every * 1000);
    }
    st = 0;
fail:
    if (st) mk_log("perf: RM refused (0x%x): no performance log", st);
    if (t) mk_free(t, sizeof(*t));
}

void nvc_perf_log(void)
{
    NvU32 s = (NvU32)mk_boot_arg("nvc_perflog", 0);
    if (s && s < 3600) mk_thread_start(perf_thread, (void *)(NvUPtr)s);
}

static volatile int power_wanted, power_told;

NvU32 nvc_power_asked(void)
{
    power_told = mk_on_mains();
    power_wanted = 1;
    mk_trace_pin("a laptop's card: told that the power source is %s", power_told ? "mains" : "battery");
    return power_told;
}

static void power_thread(void *unused)
{
    while (nvc_accel_ready()) {
        int now = mk_on_mains();
        if (now != power_told) {
            power_told = now;
            mk_log("the power source is now %s", now ? "mains" : "battery");
            if (!nvc_card_enter()) break;
            rm_power_source_change_event(NULL, !now);
            nvc_card_leave();
        }
        mk_sleep_ms(3000);
    }
}

void nvc_power_watch(void)
{
    if (power_wanted && nvc_accel_ready()) mk_thread_start(power_thread, NULL);
}
