/* eDP panel backlight over the DisplayPort AUX channel (VESA eDP 1.4, DPCD 0x700-0x723). No kernel dependencies:
 * test_edp_backlight.cpp.
 *
 * Why this exists: on the UM5606WA the firmware's _BCM does not move the panel. It ends in the ATIF method of the GPU
 * (AFN7): a "panel brightness changed" notification for the GPU's own driver, which is what sets the backlight. The
 * panel is an OLED (SDC41AF), which takes its brightness over AUX, not a PWM pin (to be confirmed by reading DPCD 0x702
 * on the machine). So whoever owns the display engine (the Radeon kext, one day) needs this: what to write, and what
 * value goes with a slider position. Until then the slider position is kept (AnathemaBrightness) and nothing moves
 * the panel. */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum {
    DPCD_EDP_CAP = 0x701,               /* eDP general capability 1 */
    DPCD_EDP_BL_ADJ_CAP = 0x702,        /* bit 0 BRIGHTNESS_PWM_PIN_CAP, 1 BRIGHTNESS_AUX_SET_CAP, 2 BRIGHTNESS_BYTE_COUNT */
    DPCD_EDP_DISPLAY_CONTROL = 0x720,   /* bit 0 BACKLIGHT_ENABLE */
    DPCD_EDP_BL_MODE_SET = 0x721,       /* bits 0-1 mode (0 PWM pin, 1 preset, 2 DPCD set, 3 product), bit 2 AUX enable */
    DPCD_EDP_BL_BRIGHTNESS_MSB = 0x722,
    DPCD_EDP_BL_BRIGHTNESS_LSB = 0x723,
};
enum {
    EDP_BL_ENABLE = 1u << 0,
    EDP_BL_MODE_DPCD = 2,
    EDP_BL_AUX_ENABLE = 1u << 2,
    EDP_BL_CAP_AUX_SET = 1u << 1,
    EDP_BL_CAP_2_BYTES = 1u << 2,
};

struct EdpBacklightCaps {
    int aux_set;            /* brightness is set over AUX (else a PWM pin: not handled here) */
    int two_bytes;          /* 16 bit brightness (MSB, LSB), else 8 */
    uint16_t max;           /* highest value the panel takes */
};

/* adj_cap: DPCD 0x702. max_from_sink: the highest value the sink reports (0: the width's own maximum). 1: usable. */
static inline int edp_caps(uint8_t adj_cap, uint16_t max_from_sink, EdpBacklightCaps *c) {
    c->aux_set = (adj_cap & EDP_BL_CAP_AUX_SET) != 0;
    c->two_bytes = (adj_cap & EDP_BL_CAP_2_BYTES) != 0;
    c->max = max_from_sink ? max_from_sink : (c->two_bytes ? 0xffff : 0xff);
    if (!c->two_bytes && c->max > 0xff) c->max = 0xff;
    return c->aux_set;
}

/* (i / 32) ^ 2.2 in 0..65535: perceived brightness goes about with the cube root of luminance (CIE L*), so a linear
 * slider crowds every visible step into its lowest tenth; the usual display gamma is close to L* and what people
 * expect of a slider. */
static const uint16_t edp_gamma_lut[33] = {0,32,147,359,676,1104,1648,2314,3104,4022,5072,6255,7574,9033,10632,12375,14263,16298,18482,20816,23303,25943,28739,31692,34802,38072,41503,45097,48853,52774,56860,61114,65535};

/* position 0..range to 0..65535 along that curve, linear between table points */
static inline uint32_t edp_curve(uint32_t position, uint32_t range) {
    if (!range) return 0;
    if (position >= range) return 65535;
    uint64_t x = (uint64_t)position * 32 * 65536 / range;       /* 0..32 in 16.16 */
    uint32_t i = (uint32_t)(x >> 16), f = (uint32_t)(x & 0xffff);
    uint32_t a = edp_gamma_lut[i], b = edp_gamma_lut[i + 1];
    return a + (uint32_t)(((uint64_t)(b - a) * f + 0x8000) >> 16);
}

/* Slider position (0..range, IODisplay's "brightness") to the value for DPCD 0x722/0x723. 0 is off for an OLED
 * (min_nonzero 0) and the lowest lit value `min_nonzero` for anything above 0 on a panel that must not go black. */
static inline uint16_t edp_level(const EdpBacklightCaps *c, uint32_t position, uint32_t range, uint16_t min_nonzero) {
    if (!position) return 0;
    uint32_t v = (uint32_t)(((uint64_t)edp_curve(position, range) * c->max + 32767) / 65535);
    if (v < min_nonzero) v = min_nonzero;
    return (uint16_t)(v > c->max ? c->max : v);
}

/* The AUX writes that turn the backlight on at `value`: (DPCD address, byte), in order; returns how many, up to 4. Mode
 * first, then the level, then enable: the panel never shows a stale level. */
struct EdpWrite { uint16_t address; uint8_t byte; };
static inline size_t edp_enable_plan(const EdpBacklightCaps *c, uint16_t value, EdpWrite out[4]) {
    size_t n = 0;
    out[n++] = EdpWrite{DPCD_EDP_BL_MODE_SET, (uint8_t)(EDP_BL_MODE_DPCD | EDP_BL_AUX_ENABLE)};
    if (c->two_bytes) out[n++] = EdpWrite{DPCD_EDP_BL_BRIGHTNESS_MSB, (uint8_t)(value >> 8)};
    out[n++] = EdpWrite{c->two_bytes ? (uint16_t)DPCD_EDP_BL_BRIGHTNESS_LSB : (uint16_t)DPCD_EDP_BL_BRIGHTNESS_MSB, (uint8_t)value};
    out[n++] = EdpWrite{DPCD_EDP_DISPLAY_CONTROL, EDP_BL_ENABLE};
    return n;
}
/* just a new level while it is on: MSB then LSB (the sink latches on the LSB) or the one byte */
static inline size_t edp_level_plan(const EdpBacklightCaps *c, uint16_t value, EdpWrite out[2]) {
    size_t n = 0;
    if (c->two_bytes) out[n++] = EdpWrite{DPCD_EDP_BL_BRIGHTNESS_MSB, (uint8_t)(value >> 8)};
    out[n++] = EdpWrite{c->two_bytes ? (uint16_t)DPCD_EDP_BL_BRIGHTNESS_LSB : (uint16_t)DPCD_EDP_BL_BRIGHTNESS_MSB, (uint8_t)value};
    return n;
}
/* off: the enable bit goes first */
static inline EdpWrite edp_off_plan() { return EdpWrite{DPCD_EDP_DISPLAY_CONTROL, 0}; }
