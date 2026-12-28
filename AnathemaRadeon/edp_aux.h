/* DisplayPort AUX transactions through the DCN 3.5 display engine's registers (Strix Point, DCN 3.5.0), and the eDP panel
 * backlight on top of them. No kernel dependencies: test_edp_aux.cpp runs it against a model of the AUX engine and a panel.
 *
 * Why: on the UM5606WA the firmware's _BCM only notifies the GPU's driver (ACPI ATIF AFN7), and the panel (an OLED,
 * SDC41AF) is dimmed by writing DPCD 0x720-0x723 over its AUX channel (edp_backlight.h has what to write). With no display
 * driver (DC is off in the amdgpu kext) the AUX engine is still the one the firmware's GOP left configured, so this is
 * the smallest thing that moves the panel: the amdgpu kext's MMIO and the IP discovery base of the DCN block, and nothing
 * else. Register numbers are from the kernel's dcn_3_5_0_offset.h / dcn_3_5_0_sh_mask.h, the sequence from dce_aux.c
 * (submit_channel_request / read_channel_reply); none of it has touched this hardware yet.
 *
 * Register access: dword offsets, `base` = the DCN segment-2 base from IP discovery (what amdgpu calls
 * adev->reg_offset[DCE_HWIP][0][2]), as every register here has BASE_IDX 2. */
#pragma once
#include <stdint.h>
#include <stddef.h>

struct AuxIo {
    void *ctx;
    uint32_t (*read)(void *ctx, uint32_t dword);
    void (*write)(void *ctx, uint32_t dword, uint32_t value);
    void (*delay_us)(void *ctx, unsigned us);
    uint32_t base;
};

enum : int { AUX_INSTANCES = 5 };           /* DP_AUX0..DP_AUX4 */
enum {
    AUX_STRIDE = 0x1c,
    AUX_REG_CONTROL = 0x1f50, AUX_REG_SW_CONTROL = 0x1f51, AUX_REG_ARB_CONTROL = 0x1f52, AUX_REG_INTERRUPT_CONTROL = 0x1f53,
    AUX_REG_SW_STATUS = 0x1f54, AUX_REG_SW_DATA = 0x1f56,
    AUX_CONTROL_EN = 1u << 0,
    AUX_SW_GO = 1u << 0,
    AUX_SW_START_DELAY_SHIFT = 4, AUX_SW_WR_BYTES_SHIFT = 16,
    AUX_ARB_USE_REQ = 1u << 16, AUX_ARB_DONE_USING = 1u << 17, AUX_ARB_STATUS_MASK = 0xc, AUX_ARB_STATUS_SW = 1u << 2,
    AUX_INT_SW_DONE_ACK = 1u << 1,
    AUX_STATUS_DONE = 1u << 0, AUX_STATUS_TIMEOUT = 0xf0 /* RX_TIMEOUT_STATE 7:4 and RX_TIMEOUT bit 7 */, AUX_STATUS_HPD_DISCON = 1u << 9,
    AUX_STATUS_INVALID = (1u << 14) | (1u << 20) | (1u << 22) | (1u << 23),  /* INVALID_STOP, RECV_NO_DET, RECV_INVALID_H/L */
    AUX_STATUS_REPLY_SHIFT = 24, AUX_STATUS_REPLY_MASK = 0x1f,
    AUX_DATA_RW = 1u << 0, AUX_DATA_SHIFT = 8, AUX_DATA_INDEX_SHIFT = 16, AUX_DATA_NO_AUTOINC = 1u << 31,
    AUX_ACTION_READ = 0x90, AUX_ACTION_WRITE = 0x80,        /* native AUX request, upper nibble of the first byte */
};

enum AuxResult { AUX_OK = 0, AUX_ERR_BUSY = -1, AUX_ERR_TIMEOUT = -2, AUX_ERR_HPD = -3, AUX_ERR_REPLY = -4, AUX_ERR_NACK = -5, AUX_ERR_ARG = -6 };

static inline uint32_t aux_reg(int inst, uint32_t reg0) { return reg0 + (uint32_t)inst * AUX_STRIDE; }
static inline uint32_t aux_rd(const AuxIo *io, int inst, uint32_t reg0) { return io->read(io->ctx, io->base + aux_reg(inst, reg0)); }
static inline void aux_wr(const AuxIo *io, int inst, uint32_t reg0, uint32_t v) { io->write(io->ctx, io->base + aux_reg(inst, reg0), v); }

/* The engine is shared with the display firmware (DMCU): ask for the registers, and only go on if they are ours. */
static inline int aux_acquire(const AuxIo *io, int inst) {
    aux_wr(io, inst, AUX_REG_ARB_CONTROL, aux_rd(io, inst, AUX_REG_ARB_CONTROL) | AUX_ARB_USE_REQ);
    for (int i = 0; i < 100; i++) {
        if ((aux_rd(io, inst, AUX_REG_ARB_CONTROL) & AUX_ARB_STATUS_MASK) == AUX_ARB_STATUS_SW) return AUX_OK;
        io->delay_us(io->ctx, 10);
    }
    aux_wr(io, inst, AUX_REG_ARB_CONTROL, (aux_rd(io, inst, AUX_REG_ARB_CONTROL) & ~AUX_ARB_USE_REQ) | AUX_ARB_DONE_USING);
    return AUX_ERR_BUSY;
}
static inline void aux_release(const AuxIo *io, int inst) {
    aux_wr(io, inst, AUX_REG_ARB_CONTROL, (aux_rd(io, inst, AUX_REG_ARB_CONTROL) & ~AUX_ARB_USE_REQ) | AUX_ARB_DONE_USING);
}

static inline uint32_t aux_data_load(uint32_t index, uint32_t rw, uint32_t no_autoinc, uint32_t byte) {
    return (no_autoinc ? (uint32_t)AUX_DATA_NO_AUTOINC : 0u) | (index << AUX_DATA_INDEX_SHIFT) | (byte << AUX_DATA_SHIFT) | rw;
}

/* One native AUX transaction of 1..16 bytes at DPCD `address` on channel `inst`. Returns the byte count (a write's
 * `len`) or a negative AuxResult. */
static inline int aux_transfer(const AuxIo *io, int inst, int write, uint32_t address, uint8_t *data, size_t len) {
    if (inst < 0 || inst >= AUX_INSTANCES || len < 1 || len > 16 || address > 0xfffff) return AUX_ERR_ARG;
    int r = aux_acquire(io, inst);
    if (r) return r;
    aux_wr(io, inst, AUX_REG_INTERRUPT_CONTROL, AUX_INT_SW_DONE_ACK);
    for (int i = 0; i < 100 && (aux_rd(io, inst, AUX_REG_SW_STATUS) & AUX_STATUS_DONE); i++) io->delay_us(io->ctx, 10);
    uint32_t wr = 4 + (write ? (uint32_t)len : 0);         /* command+address 3 bytes, length byte, payload */
    aux_wr(io, inst, AUX_REG_SW_CONTROL, (wr << AUX_SW_WR_BYTES_SHIFT) | (0u << AUX_SW_START_DELAY_SHIFT));
    uint32_t action = write ? AUX_ACTION_WRITE : AUX_ACTION_READ;
    // first write loads index 0 (auto-increment off for this write), the ones after it append
    aux_wr(io, inst, AUX_REG_SW_DATA, aux_data_load(0, 0, 1, action | ((address & 0xf0000) >> 16)));
    aux_wr(io, inst, AUX_REG_SW_DATA, aux_data_load(0, 0, 0, (address & 0xff00) >> 8));
    aux_wr(io, inst, AUX_REG_SW_DATA, aux_data_load(0, 0, 0, address & 0xff));
    aux_wr(io, inst, AUX_REG_SW_DATA, aux_data_load(0, 0, 0, (uint32_t)len - 1));
    if (write) for (size_t i = 0; i < len; i++) aux_wr(io, inst, AUX_REG_SW_DATA, aux_data_load(0, 0, 0, data[i]));
    aux_wr(io, inst, AUX_REG_SW_CONTROL, aux_rd(io, inst, AUX_REG_SW_CONTROL) | AUX_SW_GO);
    uint32_t st = 0;
    int done = 0;
    for (int i = 0; i < 2000 && !done; i++) {               /* up to about 20 ms: a DPCD reply takes well under 1 ms */
        st = aux_rd(io, inst, AUX_REG_SW_STATUS);
        done = (st & AUX_STATUS_DONE) != 0;
        if (!done) io->delay_us(io->ctx, 10);
    }
    int res;
    if (!done) res = AUX_ERR_TIMEOUT;
    else if (st & AUX_STATUS_HPD_DISCON) res = AUX_ERR_HPD;
    else if (st & AUX_STATUS_TIMEOUT) res = AUX_ERR_TIMEOUT;
    else if (st & AUX_STATUS_INVALID) res = AUX_ERR_REPLY;
    else {
        uint32_t n = (st >> AUX_STATUS_REPLY_SHIFT) & AUX_STATUS_REPLY_MASK;      /* with the reply command byte */
        if (!n) res = AUX_ERR_REPLY;
        else {
            // read the reply from index 0: load the index with auto-increment off and the read flag, then every read of the register moves on
            aux_wr(io, inst, AUX_REG_SW_DATA, aux_data_load(0, 1, 1, 0));
            uint32_t reply = (aux_rd(io, inst, AUX_REG_SW_DATA) >> AUX_DATA_SHIFT) & 0xff;
            if ((reply >> 4) != 0) res = AUX_ERR_NACK;                              /* NACK or DEFER */
            else if (write) res = (int)len;
            else {
                size_t got = n - 1 < len ? n - 1 : len;
                for (size_t i = 0; i < got; i++) data[i] = (uint8_t)((aux_rd(io, inst, AUX_REG_SW_DATA) >> AUX_DATA_SHIFT) & 0xff);
                res = (int)got;
            }
        }
    }
    aux_release(io, inst);
    return res;
}

static inline int aux_dpcd_read(const AuxIo *io, int inst, uint32_t address, uint8_t *out, size_t len) {
    size_t done = 0;
    while (done < len) {
        size_t n = len - done > 16 ? 16 : len - done;
        int r = aux_transfer(io, inst, 0, address + (uint32_t)done, out + done, n);
        if (r < 0) return r;
        if (r == 0) return AUX_ERR_REPLY;
        done += (size_t)r;
    }
    return (int)done;
}
static inline int aux_dpcd_write(const AuxIo *io, int inst, uint32_t address, const uint8_t *in, size_t len) {
    uint8_t buf[16];
    size_t done = 0;
    while (done < len) {
        size_t n = len - done > 16 ? 16 : len - done;
        for (size_t i = 0; i < n; i++) buf[i] = in[done + i];
        int r = aux_transfer(io, inst, 1, address + (uint32_t)done, buf, n);
        if (r < 0) return r;
        done += n;
    }
    return (int)done;
}

/* ---- the eDP panel: which channel answers, what it can do, and the level ----
 * edp_backlight.h has the DPCD addresses, the curve and the write plan; this runs them. */
#include "edp_backlight.h"

struct EdpPanel {
    int inst;                   /* the AUX channel, -1: none answered as an eDP sink */
    uint8_t dpcd_rev;           /* DPCD 0x000 */
    uint8_t edp_rev;            /* DPCD 0x700: 0 1.1, 1 1.2, 2 1.3, 3 1.4, 4 1.4a, 5 1.4b */
    uint8_t edp_cap, adj_cap;   /* DPCD 0x701, 0x702 */
    EdpBacklightCaps caps;
    uint8_t control, mode;      /* DPCD 0x720, 0x721 when found */
    uint16_t level;             /* DPCD 0x722/0x723 when found */
};

/* The first channel whose sink answers like an eDP panel (DPCD rev 1.x at 0x000 and an eDP revision at 0x700). The eDP
 * connector's channel is in the VBIOS, but asking each of the five is cheaper than reading it. */
static inline int edp_find_panel(const AuxIo *io, EdpPanel *p) {
    p->inst = -1;
    for (int inst = 0; inst < AUX_INSTANCES; inst++) {
        uint8_t id[1] = {0}, e[3] = {0};
        if (aux_dpcd_read(io, inst, 0x000, id, 1) != 1 || (id[0] >> 4) != 1) continue;
        if (aux_dpcd_read(io, inst, DPCD_EDP_CAP - 1, e, 3) != 3 || e[0] > 5) continue;
        p->inst = inst; p->dpcd_rev = id[0]; p->edp_rev = e[0]; p->edp_cap = e[1]; p->adj_cap = e[2];
        edp_caps(e[2], 0, &p->caps);
        uint8_t c[4] = {0};
        if (aux_dpcd_read(io, inst, DPCD_EDP_DISPLAY_CONTROL, c, 4) == 4) {
            p->control = c[0]; p->mode = c[1]; p->level = (uint16_t)(p->caps.two_bytes ? (c[2] << 8 | c[3]) : c[2]);
        }
        return AUX_OK;
    }
    return AUX_ERR_REPLY;
}

/* slider position 0..range onto the panel; the first time (panel off or not in DPCD mode) the whole enable plan. 0: the
 * backlight is switched off. min_nonzero: the lowest lit value. Returns the value written, or a negative AuxResult. */
static inline int edp_set_level(const AuxIo *io, EdpPanel *p, uint32_t position, uint32_t range, uint16_t min_nonzero) {
    if (p->inst < 0 || !p->caps.aux_set) return AUX_ERR_ARG;
    if (!position) {
        EdpWrite off = edp_off_plan();
        uint8_t b = off.byte;
        int r = aux_dpcd_write(io, p->inst, off.address, &b, 1);
        if (r >= 0) p->control = b;
        return r < 0 ? r : 0;
    }
    uint16_t value = edp_level(&p->caps, position, range, min_nonzero);
    EdpWrite w[4];
    int lit = (p->control & EDP_BL_ENABLE) && (p->mode & 3) == EDP_BL_MODE_DPCD;
    size_t n = lit ? edp_level_plan(&p->caps, value, w) : edp_enable_plan(&p->caps, value, w);
    for (size_t i = 0; i < n; i++) {
        uint8_t b = w[i].byte;
        int r = aux_dpcd_write(io, p->inst, w[i].address, &b, 1);
        if (r < 0) return r;
    }
    if (!lit) { p->control = EDP_BL_ENABLE; p->mode = (uint8_t)(EDP_BL_MODE_DPCD | EDP_BL_AUX_ENABLE); }
    p->level = value;
    return value;
}