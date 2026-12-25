/* radeonbl=: the panel backlight over the display engine's AUX channel (../AnathemaPlatform/edp_aux.h,
 * docs/zenbook-edp-backlight.md). probe writes nothing to the panel; <0..1024> sets that slider position once; follow
 * keeps setting the platform's AnathemaBrightnessSlider. No kernel dependencies: tests/test_radeon_bl.cpp.
 * The backlight is never switched off from here: position 0 is the lowest lit level, so a wrong value cannot leave a
 * black screen. */
#pragma once
#include "../AnathemaPlatform/edp_aux.h"

enum { RBL_NONE = 0, RBL_PROBE, RBL_SET, RBL_FOLLOW, RBL_RANGE = 1024 };

typedef void (*RblLog)(const char *fmt, ...);

/* the boot argument's value; RBL_NONE if it is none of the three. *position only for RBL_SET */
static inline int rbl_parse(const char *s, uint32_t *position) {
    if (!__builtin_strcmp(s, "probe")) return RBL_PROBE;
    if (!__builtin_strcmp(s, "follow")) return RBL_FOLLOW;
    uint32_t v = 0;
    int digits = 0;
    for (; *s >= '0' && *s <= '9' && digits < 5; s++, digits++) v = v * 10 + (uint32_t)(*s - '0');
    if (!digits || *s || v > RBL_RANGE) return RBL_NONE;
    *position = v;
    return RBL_SET;
}

static inline void rbl_dump(const AuxIo *io, int inst, uint32_t address, RblLog log) {
    uint8_t b[16] = {0};
    int r = aux_dpcd_read(io, inst, address, b, sizeof(b));
    if (r != (int)sizeof(b)) { log("AnathemaRadeon: bl: DPCD %03x: error %d\n", address, r); return; }
    log("AnathemaRadeon: bl: DPCD %03x: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
        address, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

/* every channel's state and answer, then the panel and the registers that decide what to do; 0 if a panel answered */
static inline int rbl_probe(const AuxIo *io, EdpPanel *p, RblLog log) {
    log("AnathemaRadeon: bl: DCN base %x\n", io->base);
    for (int i = 0; i < AUX_INSTANCES; i++) {
        uint32_t ctl = aux_rd(io, i, AUX_REG_CONTROL), arb = aux_rd(io, i, AUX_REG_ARB_CONTROL);
        uint8_t rev = 0;
        int r = aux_dpcd_read(io, i, 0, &rev, 1);
        log("AnathemaRadeon: bl: aux%d: control %08x arbitration %08x, DPCD 000 read %d (%02x), status %08x\n",
            i, ctl, arb, r, rev, aux_rd(io, i, AUX_REG_SW_STATUS));
    }
    if (edp_find_panel(io, p) != AUX_OK) {
        log("AnathemaRadeon: bl: no channel answers as an eDP panel\n");
        return -1;
    }
    log("AnathemaRadeon: bl: panel on aux%d, DPCD %02x, eDP %02x, caps %02x %02x (AUX set %d, %d byte), control %02x "
        "mode %02x level %u\n", p->inst, p->dpcd_rev, p->edp_rev, p->edp_cap, p->adj_cap, p->caps.aux_set,
        p->caps.two_bytes ? 2 : 1, p->control, p->mode, p->level);
    rbl_dump(io, p->inst, 0x000, log);
    rbl_dump(io, p->inst, 0x010, log);  /* the link rates it takes */
    rbl_dump(io, p->inst, 0x060, log);  /* stream compression it can do */
    rbl_dump(io, p->inst, 0x100, log);  /* the link as the firmware set it: rate, lanes, variable refresh (107) */
    rbl_dump(io, p->inst, 0x110, log);
    rbl_dump(io, p->inst, 0x160, log);  /* stream compression in use */
    rbl_dump(io, p->inst, 0x320, log);
    rbl_dump(io, p->inst, 0x700, log);
    rbl_dump(io, p->inst, 0x710, log);
    rbl_dump(io, p->inst, 0x720, log);
    return 0;
}

/* a slider position onto the panel; returns the value written or a negative AuxResult */
static inline int rbl_set(const AuxIo *io, EdpPanel *p, uint32_t position) {
    const uint16_t floor = (uint16_t)(p->caps.max / 256 ? p->caps.max / 256 : 1);
    if (!position) position = 1;
    return edp_set_level(io, p, position > RBL_RANGE ? RBL_RANGE : position, RBL_RANGE, floor);
}
