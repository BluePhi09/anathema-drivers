/* DesignWare I2C (Intel LPSS and AMD FCH) and HID-over-I2C framing. No kernel dependencies: test.cpp. */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum {
    DW_CON = 0x00, DW_TAR = 0x04, DW_DATA_CMD = 0x10, DW_FS_HCNT = 0x1c, DW_FS_LCNT = 0x20, DW_INTR_MASK = 0x30,
    DW_CLR_INTR = 0x40, DW_ENABLE = 0x6c, DW_STATUS = 0x70, DW_TXFLR = 0x74, DW_RXFLR = 0x78,
    DW_TX_ABRT_SOURCE = 0x80, DW_ENABLE_STATUS = 0x9c, DW_COMP_PARAM = 0xf4, DW_COMP_TYPE = 0xfc,
};
#define DW_MAGIC 0x44570140u
enum { DW_CMD_READ = 0x100, DW_CMD_STOP = 0x200, DW_CMD_RESTART = 0x400 };

/* the controller's registers: the kext maps them, the test fakes them */
struct DWBus {
    uint32_t (*read)(void *, uint32_t);
    void (*write)(void *, uint32_t, uint32_t);
    void (*delay)(void *, uint32_t us);
    void *ctx;
};

static inline uint32_t dw_r(DWBus *b, uint32_t r) { return b->read(b->ctx, r); }
static inline void dw_w(DWBus *b, uint32_t r, uint32_t v) { b->write(b->ctx, r, v); }

static inline int dw_enable(DWBus *b, int on) {
    for (int i = 0; i < 500; i++) {
        dw_w(b, DW_ENABLE, (uint32_t)on);
        if ((int)(dw_r(b, DW_ENABLE_STATUS) & 1) == on) return 1;
        b->delay(b->ctx, 25);
    }
    return 0;
}

/* master, fast mode, 7 bit. The firmware's bus timing is kept when it set one. */
static inline int dw_init(DWBus *b, uint8_t address) {
    if (dw_r(b, DW_COMP_TYPE) != DW_MAGIC) return 0;
    if (!dw_enable(b, 0)) return 0;
    dw_w(b, DW_CON, 0x65);                       /* master, fast, restart, slave off */
    dw_w(b, DW_TAR, address);
    dw_w(b, DW_INTR_MASK, 0);
    if (!dw_r(b, DW_FS_HCNT)) { dw_w(b, DW_FS_HCNT, 0x87); dw_w(b, DW_FS_LCNT, 0xf8); }
    return dw_enable(b, 1);
}

/* writes wn bytes, then (after a repeated start) reads rn; either may be 0. 1 on success */
static inline int dw_transfer(DWBus *b, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) {
    size_t total = wn + rn, sent = 0, got = 0;
    uint32_t param = dw_r(b, DW_COMP_PARAM);
    uint32_t tx_depth = ((param >> 16) & 0xff) + 1, rx_depth = ((param >> 8) & 0xff) + 1;
    if (!total) return 0;
    (void)dw_r(b, DW_CLR_INTR);
    for (int idle = 0; idle < 4000;) {
        int moved = 0;
        while (sent < total && dw_r(b, DW_TXFLR) < tx_depth) {
            uint32_t cmd;
            if (sent < wn) {
                cmd = w[sent];
            } else {
                if (sent - wn - got >= rx_depth) break;    /* the receive fifo must not overflow */
                cmd = DW_CMD_READ | (sent == wn && wn ? DW_CMD_RESTART : 0);
            }
            if (sent + 1 == total) cmd |= DW_CMD_STOP;
            dw_w(b, DW_DATA_CMD, cmd);
            sent++;
            moved = 1;
        }
        while (got < rn && dw_r(b, DW_RXFLR)) { r[got++] = (uint8_t)dw_r(b, DW_DATA_CMD); moved = 1; }
        if (dw_r(b, DW_TX_ABRT_SOURCE)) { (void)dw_r(b, DW_CLR_INTR); return 0; }    /* no acknowledge etc */
        if (sent == total && got == rn && !(dw_r(b, DW_STATUS) & 1)) return 1;
        if (moved) idle = 0;
        else { idle++; b->delay(b->ctx, 25); }
    }
    return 0;
}

struct I2CHIDDescriptor {
    uint16_t report_desc_length, report_desc_register, input_register, max_input_length;
    uint16_t output_register, command_register, data_register, vendor, product, version;
};

static inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

static inline int hid_descriptor(const uint8_t d[30], I2CHIDDescriptor *h) {
    if (le16(d) != 30 || le16(d + 2) != 0x0100) return 0;
    h->report_desc_length = le16(d + 4);
    h->report_desc_register = le16(d + 6);
    h->input_register = le16(d + 8);
    h->max_input_length = le16(d + 10);
    h->output_register = le16(d + 12);
    h->command_register = le16(d + 16);
    h->data_register = le16(d + 18);
    h->vendor = le16(d + 20);
    h->product = le16(d + 22);
    h->version = le16(d + 24);
    return h->report_desc_length && h->max_input_length > 2;
}

/* an input read: 2 bytes of length (counting themselves), then the report. 0 when nothing is pending */
static inline size_t hid_input(const uint8_t *buf, size_t max) {
    if (max < 3) return 0;
    size_t n = le16(buf);
    return n > 2 && n <= max ? n - 2 : 0;
}

/* the 7 bit address in an I2cSerialBus descriptor of a _CRS buffer, 0 if there is none */
static inline uint8_t crs_i2c_address(const uint8_t *crs, size_t len) {
    for (size_t i = 0; i < len;) {
        uint8_t tag = crs[i];
        size_t size;
        if (tag & 0x80) {
            if (i + 3 > len) break;
            size = 3 + (size_t)le16(crs + i + 1);
        } else {
            size = 1 + (size_t)(tag & 7);
        }
        if (i + size > len || (tag >> 3) == 0x0f) break;
        if (tag == 0x8e && size >= 18 && crs[i + 5] == 1) return (uint8_t)(le16(crs + i + 16) & 0x7f);
        i += size;
    }
    return 0;
}

/* the base address of a Memory32Fixed descriptor (AMD's controllers), 0 if there is none */
static inline uint32_t crs_memory32(const uint8_t *crs, size_t len) {
    for (size_t i = 0; i < len;) {
        uint8_t tag = crs[i];
        size_t size = tag & 0x80 ? (i + 3 > len ? len : 3 + (size_t)le16(crs + i + 1)) : 1 + (size_t)(tag & 7);
        if (i + size > len || (tag >> 3) == 0x0f) break;
        if (tag == 0x86 && size >= 12) return (uint32_t)le16(crs + i + 4) | (uint32_t)le16(crs + i + 6) << 16;
        i += size;
    }
    return 0;
}
