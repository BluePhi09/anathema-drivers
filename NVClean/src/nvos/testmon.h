/* testmon.h: a monitor that is not there, for tests on a card without one. ONLY in a build with NVC_TEST_MONITOR=1, whose binary
 * holds "TEST BUILD"; part of kms.c.
 *
 * nvc_testmon=S       our EDID is handed to NVKMS for one socket from S seconds after the display start on (0: at once); without it: nothing
 * nvc_testmon_off=S   and taken away again S seconds after it came, for 20 s
 * nvc_testmon_1440=1  a monitor of 2560x1440 instead of 1920x1080
 * nvc_testmon_swap=1  what comes back after nvc_testmon_off is the other one of the two
 * nvc_testmon_again=S pulled and plugged in again within a moment, S seconds after it came: RM is told to send its hot-plug notification
 *                     (NVIDIA's own NV0073_CTRL_CMD_DP_GENERATE_FAKE_INTERRUPT), and NVKMS makes its report of it. nvc_testmon_off does the same.
 * nvc_testmon_storm=S from then on fifty such notifications a second for 10 s
 * No cable moves: what the socket's hardware does then (interrupt, link training) is not tested by any of it. A monitor that comes has no
 * notification, NVKMS would find nobody there; the driver finds it by looking.
 *
 * SPDX-License-Identifier: MIT
 */
static NvKmsKapiDisplay testmon;
static NvU64 testmon_t0;
static volatile NvHandle testmon_client, testmon_common;        /* NVKMS's own, seen in its calls */
static volatile int testmon_run;

static NvU32 testmon_seconds(void) { return (NvU32)((mk_now_ns() - testmon_t0) / 1000000000); }

static void testmon_saw(void *ops)
{
    const nvidia_kernel_rmapi_ops_t *o = ops;
    if (o->op == NV04_CONTROL && o->params.control.cmd >> 16 == 0x73) { testmon_client = o->params.control.hClient; testmon_common = o->params.control.hObject; }
}

static int testmon_notify(void)
{
    NV0073_CTRL_CMD_DP_GENERATE_FAKE_INTERRUPT_PARAMS p;
    nvidia_kernel_rmapi_ops_t *o = mk_alloc(sizeof(*o));
    int st;
    if (!o) return -1;
    mk_memset(&p, 0, sizeof(p));
    p.displayId = testmon;
    p.interruptType = NV0073_CTRL_CMD_DP_GENERATE_FAKE_INTERRUPT_UNPLUG;
    o->op = NV04_CONTROL;
    o->params.control.hClient = testmon_client;
    o->params.control.hObject = testmon_common;
    o->params.control.cmd = NV0073_CTRL_CMD_DP_GENERATE_FAKE_INTERRUPT;
    o->params.control.params = NV_PTR_TO_NvP64(&p);
    o->params.control.paramsSize = sizeof(p);
    nvc_rmapi_op(o);
    st = (int)o->params.control.status;
    mk_free(o, sizeof(*o));
    return st;
}

/* one thread for the whole time; it does nothing while no display is started */
static void testmon_thread(void *arg)
{
    const NvU32 on = (NvU32)mk_boot_arg("nvc_testmon", 0), off = (NvU32)mk_boot_arg("nvc_testmon_off", 0), again = (NvU32)mk_boot_arg("nvc_testmon_again", 0),
                storm = (NvU32)mk_boot_arg("nvc_testmon_storm", 0);
    NvU32 last = 0, sent = 0;
    while (testmon_run && !plug_over) {
        const NvU32 s = testmon_seconds();
        if (testmon && testmon_client && s != last && ((off && s == on + off) || (again && s == on + again)))
            mk_log("TEST BUILD: a hot-plug notification at %u s: status 0x%x", s, testmon_notify());
        if (testmon && testmon_client && storm && s >= on + storm && s < on + storm + 10) { testmon_notify(); sent++; }
        if (storm && s != last && s == on + storm + 10) mk_log("TEST BUILD: %u notifications sent in 10 s", sent);
        last = s;
        mk_sleep_ms(20);
    }
    testmon_run = 0;
}

static void testmon_choose(const NvKmsKapiDisplay *d, NvU32 n)
{
    NvU32 i, k;
    testmon_t0 = mk_now_ns();
    testmon = 0;
    /* HDMI first: DisplayPort trains its link with the monitor */
    for (k = 0; k < 2 && !testmon; k++) for (i = 0; i < n && !testmon; i++) {
        struct NvKmsKapiStaticDisplayInfo st;
        struct NvKmsKapiConnectorInfo c;
        mk_memset(&st, 0, sizeof(st));
        mk_memset(&c, 0, sizeof(c));
        if (kapi.getStaticDisplayInfo(kdev, d[i], &st) && kapi.getConnectorInfo(kdev, st.connectorHandle, &c) &&
            (k || c.type == NVKMS_CONNECTOR_TYPE_HDMI)) testmon = d[i];
        if (!k) mk_log("TEST BUILD: socket %u: display 0x%x, connector %s, heads 0x%x", i, d[i], NvKmsConnectorTypeString(c.type), st.headMask);
    }
    if (!testmon_run && mk_boot_arg("nvc_testmon", ~0ULL) != ~0ULL) { testmon_run = 1; if (mk_thread_start(testmon_thread, NULL)) testmon_run = 0; }
    mk_console("nvclean: TEST BUILD: the monitor in socket 0x%x is not real, its EDID is handed in", testmon);
}

static int testmon_there(void)
{
    const NvU64 on = mk_boot_arg("nvc_testmon", ~0ULL), off = mk_boot_arg("nvc_testmon_off", 0), s = (mk_now_ns() - testmon_t0) / 1000000000;
    if (on == ~0ULL || s < on) return 0;
    return !off || s < on + off || s >= on + off + 20;
}

static void testmon_edid(NvU8 *e, int big)
{
    /* detailed timings: 148.5 MHz 1920x1080 (CTA 16), 241.5 MHz 2560x1440 (CVT reduced) */
    static const NvU8 full[18] = { 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0x56, 0x50, 0x21, 0x00, 0x00, 0x1e };
    static const NvU8 wide[18] = { 0x56, 0x5e, 0x00, 0xa0, 0xa0, 0xa0, 0x29, 0x50, 0x30, 0x20, 0x35, 0x00, 0x56, 0x50, 0x21, 0x00, 0x00, 0x1e };
    static const NvU8 head[54] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0, 0x05, 0xd4 /* ANT */, 1, 0, 1, 0, 0, 0, 1, 36, 1, 3,
        0x80, 60, 34, 120, 0x0a, 0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54, 0, 0, 0,
        1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
    static const NvU8 name[18] = { 0, 0, 0, 0xfc, 0, 'T', 'e', 's', 't', ' ', 'm', 'o', 'n', 'i', 't', 'o', 'r', '\n' };
    static const NvU8 range[18] = { 0, 0, 0, 0xfd, 0, 50, 75, 30, 90, 30, 0, '\n', ' ', ' ', ' ', ' ', ' ', ' ' };
    /* CTA-861: 1080p60, HDMI 1.4 with 300 MHz */
    static const NvU8 cta[] = { 2, 3, 14, 0x00, 0x41, 0x90, 0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x00, 60 };
    NvU32 i, k;
    mk_memset(e, 0, 256);
    mk_memcpy(e, head, 54);
    mk_memcpy(e + 54, big ? wide : full, 18);
    mk_memcpy(e + 72, name, 18);
    mk_memcpy(e + 90, range, 18);
    e[111] = 0x10;                                      /* fourth descriptor: unused */
    e[126] = 1;
    mk_memcpy(e + 128, cta, sizeof(cta));
    for (k = 0; k < 256; k += 128) { NvU8 sum = 0; for (i = 0; i < 127; i++) sum += e[k + i]; e[k + 127] = (NvU8)-sum; }
}

static void testmon_params(NvKmsKapiDisplay display, struct NvKmsKapiDynamicDisplayParams *dyn)
{
    if (!testmon || display != testmon || !testmon_there()) return;
    {
        const NvU32 off = (NvU32)mk_boot_arg("nvc_testmon_off", 0);
        const int swapped = off && mk_boot_arg("nvc_testmon_swap", 0) && testmon_seconds() >= (NvU32)mk_boot_arg("nvc_testmon", 0) + off + 20;
        testmon_edid(dyn->edid.buffer, (mk_boot_arg("nvc_testmon_1440", 0) != 0) != swapped);
    }
    dyn->edid.bufferSize = 256;
    dyn->overrideEdid = dyn->forceConnected = NV_TRUE;
}
