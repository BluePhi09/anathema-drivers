/* restkms.h: part of kms.c. The screens over a sleep that keeps RM (pm.c): NVKMS gives its channels back and takes them again; what is in video memory, the
 * surfaces and their addresses stay. After its resume no head is on (nvKmsSuspend shuts them down), and whoever lit them lights them again, as nvidia-drm does.
 * SPDX-License-Identifier: MIT */

/* 0: at rest */
int nvc_display_rest(void)
{
    struct head_state *hs;
    int bad = 0;
    if (!plug_lock) return 0;                       /* the display was never started */
    if (!plug_take()) {                             /* a call that hangs: NVKMS can't be stopped under it */
        DFAIL("sleep: a call into the display has not come back for %llu ms", (unsigned long long)ms_since(plug_since));
        return -1;
    }
    plug_asleep = 1;
    if (kdev) {
        if (!nvc_gate_shut(&kms_gate, 2000, nvc_gate_nap)) { DFAIL("sleep: a timer of the display's does not end"); bad = -1; }
        else {
            nvKmsKapiSuspendResume(NV_TRUE);
            mk_mutex_lock(kms_lock);
            nvKmsSuspend(nvc_the_dev->nv.gpu_id);
            mk_mutex_unlock(kms_lock);
        }
    }
    for (hs = heads; hs < heads + heads_n; hs++) {
        hs->flips_done = hs->flips_asked;           /* their reports went with the channels */
        hs->flip_held = 0;
        if (hs->mock_va) mock_head_of(hs)->pitch = 0;
    }
    plug_give();
    return bad;
}

/* Another monitor in the socket than before the sleep. One that gives no EDID counts as the old one: the look after the wake asks again */
static int other_monitor(struct head_state *hs)
{
    NvU32 sum = 0;
    if (hs->mock_va) {
        nvc_display *seen = mk_alloc(sizeof(*seen));
        if (seen && mock_screens >> (hs - heads) & 1) sum = mock_kind_edid(hs, seen);
        if (seen) mk_free(seen, sizeof(*seen));
    } else {
        struct NvKmsKapiDynamicDisplayParams *dyn = mk_alloc(sizeof(*dyn));
        if (dyn && ask_display(hs->kdisplay, dyn)) sum = edid_sum(dyn);
        if (dyn) mk_free(dyn, sizeof(*dyn));
    }
    if (!sum || !hs->lit_sum || sum == hs->lit_sum) return 0;
    mk_log("wake: screen %d has another monitor than before the sleep: looked at like a new one", (int)(hs - heads));
    return 1;
}

/* The mode a head had, on the surface that was last asked for. 0: lit */
static int head_again(struct head_state *hs, struct NvKmsKapiRequestedModeSetConfig *req, struct NvKmsKapiModeSetReplyConfig *reply)
{
    struct NvKmsKapiDisplayMode mode;
    if (other_monitor(hs)) return -1;
    if (hs->mock_va) {
        const int second = hs->shown2;
        if (nvc_mock_at("pm_head")) return -1;
        mock_head_on(hs, hs->surf_w, hs->surf_h, hs->surf_pitch, mock_head_of(hs)->mhz);
        mock_head_of(hs)->second = second;
        return 0;
    }
    mode = hs->flip_req->headRequestedConfig[hs->flip_head].modeSetConfig.mode;
    if (!set_mode(hs, req, reply, hs->khead, hs->kdisplay, &mode, hs->shown2 && hs->ksurf2 ? hs->ksurf2 : hs->ksurf, hs->surf_w, hs->surf_h, NV_TRUE)) return -1;
    arm_flips(hs, req, hs->khead);
    return 0;
}

/* 0: NVKMS runs again. A screen that can't be lit (its monitor was pulled meanwhile) is no failure: it is dark and looked for as after any unplugging. */
int nvc_display_wake(void)
{
    struct NvKmsKapiRequestedModeSetConfig *req;
    struct NvKmsKapiModeSetReplyConfig *reply;
    struct head_state *hs;
    if (!plug_lock || !plug_asleep) return 0;
    req = mk_alloc(sizeof(*req));
    reply = mk_alloc(sizeof(*reply));
    if (!req || !reply) {
        if (req) mk_free(req, sizeof(*req));
        if (reply) mk_free(reply, sizeof(*reply));
        return -1;
    }
    while (!mk_mutex_trylock(plug_lock)) mk_sleep_ms(1);    /* whoever has it gives it back at once: plug_take */
    plug_since = mk_now_ns();
    if (kdev) {
        mk_mutex_lock(kms_lock);
        nvKmsResume(nvc_the_dev->nv.gpu_id);
        mk_mutex_unlock(kms_lock);
        nvKmsKapiSuspendResume(NV_FALSE);
        nvc_gate_set(&kms_gate, NVC_GATE_OPEN);
    }
    if (mock_word >> 30 & 1) {                      /* the simulated card: monitors changed while the machine slept */
        mock_word &= 0xbfffffffu;
        mock_screens = mock_word;
        for (hs = heads; hs < heads + NVC_HEADS; hs++) hs->mock_no = hs->mock_asked = 0;
    }
    plug_own = ~0ULL;
    for (hs = heads; hs < heads + heads_n; hs++) {
        const int h = (int)(hs - heads);
        if (hs->dark || (!hs->mock_va && !(hs->flip_req && hs->flip_req->headsMask))) continue;
        if (!head_again(hs, req, reply)) { DLOG("wake: screen %d: %ux%u, lit again on the %s surface", h, hs->surf_w, hs->surf_h, hs->shown2 ? "second" : "first"); continue; }
        DFAIL("wake: screen %d can't be lit again: dark until its monitor is found", h);
        hs->dark = 1;
        hs->dark_flip_at = mk_now_ns();
        plug_init(&hs->plug, -1);
    }
    plug_own = mk_now_ns() + PLUG_OWN_NS;
    plug_asleep = 0;
    plug_give();
    mk_free(req, sizeof(*req));
    mk_free(reply, sizeof(*reply));
    nvc_display_ask();                              /* other monitors may be there than before */
    return 0;
}

void nvc_display_lost(void)
{
    plug_lost = 1;
    plug_asleep = 0;
    nvc_gate_set(&kms_gate, NVC_GATE_LOST);
}

/* ---- the simulated card: its screens' pictures are what RM would save; a sleep then takes them away, as the loss of power does ---- */
#define MOCK_STEP 0x10000u
NvU64 nvc_mock_used(void)
{
    struct head_state *hs;
    NvU64 n = 0;
    for (hs = heads; hs < heads + heads_n; hs++) if (hs->mock_va) n += hs->surf_cap + hs->mock_second;
    return n;
}

static void *mock_file;
static NvU32 mock_sum;
static NvU32 mock_sum_now(void)
{
    struct head_state *hs;
    NvU32 sum = 0x811c9dc5u;
    NvU64 at;
    for (hs = heads; hs < heads + heads_n; hs++)
        for (at = 0; hs->mock_va && at < hs->surf_cap + hs->mock_second; at += 256) sum = olut_hash(sum, *(volatile NvU32 *)((NvU8 *)hs->mock_va + at));
    return sum;
}

static int mock_move(int save)
{
    NvU8 *buf = mk_alloc(MOCK_STEP);
    struct head_state *hs;
    NvU64 at, pos = 0;
    int bad = !buf;
    for (hs = heads; !bad && hs < heads + heads_n; hs++)
        for (at = 0; !bad && hs->mock_va && at < hs->surf_cap + hs->mock_second; at += MOCK_STEP, pos += MOCK_STEP) {
            NvU8 *va = (NvU8 *)hs->mock_va + at;
            if (save) { mk_memcpy(buf, va, MOCK_STEP); bad = os_write_file(mock_file, buf, MOCK_STEP, pos) != NV_OK; if (!bad) mk_memset(va, 0xa5, MOCK_STEP); }
            else { bad = os_read_file(mock_file, buf, MOCK_STEP, pos) != NV_OK; if (!bad) mk_memcpy(va, buf, MOCK_STEP); }
        }
    if (buf) mk_free(buf, MOCK_STEP);
    return bad;
}

int nvc_mock_save(void)
{
    if (os_allocate_temporary_file(&mock_file, nvc_mock_used()) != NV_OK) return -1;
    mock_sum = mock_sum_now();
    if (mock_move(1)) { os_close_file(mock_file); return -1; }
    mk_log("sleep: mock: %llu MB of pictures saved (0x%08x) and overwritten", (unsigned long long)(nvc_mock_used() >> 20), mock_sum);
    return 0;
}

int nvc_mock_restore(void)
{
    const NvU32 lost = mock_sum_now();
    const int bad = mock_move(0);
    os_close_file(mock_file);
    mk_log("wake: mock: the pictures' sum was 0x%08x before the restore and is 0x%08x now, 0x%08x before the sleep", lost, mock_sum_now(), mock_sum);
    return bad || mock_sum_now() != mock_sum;
}
