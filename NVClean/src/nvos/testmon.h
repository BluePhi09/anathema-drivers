/* testmon.h: a monitor that is not there, for tests on a card without one. ONLY in a build with NVC_TEST_MONITOR=1, whose binary
 * holds "TEST BUILD"; part of kms.c.
 *
 * nvc_testmon=S       our EDID is handed to NVKMS for one socket from S seconds after the display start on (0: at once); without it: nothing
 * nvc_testmon_off=S   and taken away again S seconds after it came, for 20 s
 * nvc_testmon_1440=1  a monitor of 2560x1440 instead of 1920x1080
 *
 * SPDX-License-Identifier: MIT
 */
static NvKmsKapiDisplay testmon;
static NvU64 testmon_t0;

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
    testmon_edid(dyn->edid.buffer, mk_boot_arg("nvc_testmon_1440", 0) != 0);
    dyn->edid.bufferSize = 256;
    dyn->overrideEdid = dyn->forceConnected = NV_TRUE;
}

/* A socket tells NVKMS when a monitor comes or goes; ours cannot, so the wait for that ends here instead. */
static void testmon_wait(uint64_t *us)
{
    static int last = -1;
    if (!testmon || mk_boot_arg("nvc_testmon", ~0ULL) == ~0ULL) return;
    for (;;) {
        const int now = testmon_there();
        if (now != last) {
            last = now;
            mk_mutex_lock(plug_lock);
            plug_events++;
            mk_mutex_unlock(plug_lock);
            return;
        }
        if (*us <= 200000) return;
        mk_sleep_ms(200);
        *us -= 200000;
    }
}
