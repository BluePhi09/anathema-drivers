/* DesignWare I2C (Intel LPSS and AMD FCH) and HID-over-I2C framing. No kernel dependencies: test.cpp. */
#pragma once
#include <stdint.h>
#include <stddef.h>

enum {
    DW_CON = 0x00, DW_TAR = 0x04, DW_DATA_CMD = 0x10, DW_SS_HCNT = 0x14, DW_SS_LCNT = 0x18, DW_FS_HCNT = 0x1c,
    DW_FS_LCNT = 0x20, DW_INTR_MASK = 0x30, DW_CLR_INTR = 0x40, DW_ENABLE = 0x6c, DW_STATUS = 0x70, DW_TXFLR = 0x74,
    DW_RXFLR = 0x78, DW_SDA_HOLD = 0x7c, DW_TX_ABRT_SOURCE = 0x80, DW_ENABLE_STATUS = 0x9c, DW_COMP_PARAM = 0xf4, DW_COMP_TYPE = 0xfc,
};
#define DW_MAGIC 0x44570140u
enum { DW_CMD_READ = 0x100, DW_CMD_STOP = 0x200, DW_CMD_RESTART = 0x400 };

/* the bus timing the firmware gives (SSCN, FMCN) and the speed its devices want; 0: keep what is there */
struct DWTiming {
    uint16_t ss_hcnt, ss_lcnt, fs_hcnt, fs_lcnt;
    uint32_t sda_hold;
    int standard;                       /* a device on the bus is no faster than 100 kHz */
};

/* the controller's registers: the kext maps them, the test fakes them */
struct DWBus {
    uint32_t (*read)(void *, uint32_t);
    void (*write)(void *, uint32_t, uint32_t);
    void (*delay)(void *, uint32_t us);
    void *ctx;
    const DWTiming *timing;             /* none: fast mode with the firmware's counts */
    bool patient;                       /* nobody waits for this read: sleep while the bus works, too */
    bool stuck;                         /* out: the last transfer ran out of time, it was not refused */
};

static inline uint32_t dw_r(DWBus *b, uint32_t r) { return b->read(b->ctx, r); }
static inline void dw_w(DWBus *b, uint32_t r, uint32_t v) { b->write(b->ctx, r, v); }

/* One wait for the bus. A transfer moves a byte every 25 to 90 us, so the first waits are short and `delay` spins; a bus
 * where nothing has moved for 2 ms is stuck more often than not, and spinning out its time limit would keep a processor
 * busy for 100 ms at every read. From DW_NAP_US on `delay` is to sleep. Returns the time waited so far. */
enum { DW_SPIN_US = 25, DW_SPIN_FOR_US = 2000, DW_NAP_US = 1000, DW_ENABLE_LIMIT_US = 12500, DW_TRANSFER_LIMIT_US = 100000,
       DW_BYTE_LIMIT_US = 200 };      /* on top for each byte: a bus that crawls is as bad as one that stands still */
static inline uint32_t dw_wait(DWBus *b, uint32_t waited) {
    uint32_t us = b->patient || waited >= DW_SPIN_FOR_US ? DW_NAP_US : DW_SPIN_US;
    b->delay(b->ctx, us);
    return waited + us;
}

/* a controller in the middle of a transfer that does not end can't be switched off either */
static inline int dw_enable(DWBus *b, int on) {
    for (uint32_t waited = 0; waited < DW_ENABLE_LIMIT_US; waited = dw_wait(b, waited)) {
        dw_w(b, DW_ENABLE, (uint32_t)on);
        if ((int)(dw_r(b, DW_ENABLE_STATUS) & 1) == on) return 1;
    }
    b->stuck = true;
    return 0;
}

/* master, 7 bit, fast mode unless a device needs standard. Counts from the firmware's SSCN and FMCN (as OpenBSD's
 * dwiic_acpi takes them), else what the registers hold, else made up for a 100 to 133 MHz clock. */
static inline int dw_init(DWBus *b, uint8_t address) {
    const DWTiming *t = b->timing;
    int standard = t && t->standard;
    b->stuck = false;
    if (dw_r(b, DW_COMP_TYPE) != DW_MAGIC) return 0;
    if (!dw_enable(b, 0)) return 0;
    dw_w(b, DW_CON, standard ? 0x63 : 0x65);     /* master, standard or fast, restart, slave off */
    dw_w(b, DW_TAR, address);
    dw_w(b, DW_INTR_MASK, 0);
    if (t && t->ss_hcnt && t->ss_lcnt) { dw_w(b, DW_SS_HCNT, t->ss_hcnt); dw_w(b, DW_SS_LCNT, t->ss_lcnt); }
    else if (standard && !dw_r(b, DW_SS_HCNT)) { dw_w(b, DW_SS_HCNT, 0x214); dw_w(b, DW_SS_LCNT, 0x271); }
    if (t && t->fs_hcnt && t->fs_lcnt) { dw_w(b, DW_FS_HCNT, t->fs_hcnt); dw_w(b, DW_FS_LCNT, t->fs_lcnt); }
    else if (!dw_r(b, DW_FS_HCNT)) { dw_w(b, DW_FS_HCNT, 0x87); dw_w(b, DW_FS_LCNT, 0xf8); }
    if (t && t->sda_hold) dw_w(b, DW_SDA_HOLD, t->sda_hold);
    return dw_enable(b, 1);
}

/* writes wn bytes, then (after a repeated start) reads rn; either may be 0. 1 on success */
static inline int dw_transfer(DWBus *b, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) {
    size_t total = wn + rn, sent = 0, got = 0;
    uint32_t param = dw_r(b, DW_COMP_PARAM);
    uint32_t tx_depth = ((param >> 16) & 0xff) + 1, rx_depth = ((param >> 8) & 0xff) + 1;
    b->stuck = false;
    if (!total) return 0;
    (void)dw_r(b, DW_CLR_INTR);
    const uint64_t most = DW_TRANSFER_LIMIT_US + (uint64_t)total * DW_BYTE_LIMIT_US;
    uint64_t all = 0;
    for (uint32_t waited = 0; waited < DW_TRANSFER_LIMIT_US && all < most;) {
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
        const uint32_t before = moved ? 0 : waited;
        waited = moved ? 0 : dw_wait(b, waited);
        all += moved ? (uint32_t)DW_SPIN_US : waited - before;
    }
    b->stuck = true;
    return 0;
}

/* What to do about a device that does not answer: a few tries at the usual pace (a dozing touchpad may refuse the first
 * access and wakes up on it), then pauses that double. A refusal costs next to nothing and the pad may only be asleep, so
 * those end at 64 ms; a bus that ran out of time blocks everything on it for 100 ms, so there at 2 s. The first answer
 * brings the usual pace back. Only the first silences are logged, the counts go on. */
enum BusAnswer { kBusAnswers, kBusRefuses, kBusNonsense, kBusStuck };
enum { kPauseTries = 3, kPauseFirstMs = 16, kPauseMs = 64, kPauseStuckMs = 2048, kPauseLong = 16, kPauseSays = 4 };
enum { kPauseSay = 1,       /* it fell silent, or it is back: worth a line */
       kPauseSetUp = 2 };   /* it may have lost its state: power it up and reset it again */

struct BusPause {
    uint32_t run;           /* failed reads in a row */
    uint32_t ms;            /* the pause before the next one, 0: the usual pace */
    uint32_t failed, stuck, silences;   /* reads that failed, those of them that ran out of time, times it fell silent */
    bool lost;              /* this silence was more than refusals */
};

static inline int pause_read(BusPause *p, BusAnswer answer) {
    int say = p->silences <= kPauseSays ? kPauseSay : 0;
    if (answer == kBusAnswers) {
        int what = (p->run >= kPauseTries ? say : 0) | (p->lost && p->run >= kPauseLong ? kPauseSetUp : 0);
        p->run = p->ms = 0;
        p->lost = false;
        return what;
    }
    uint32_t most = answer == kBusStuck ? kPauseStuckMs : kPauseMs;
    p->failed++;
    p->stuck += answer == kBusStuck;
    p->lost |= answer != kBusRefuses;
    if (++p->run < kPauseTries) return 0;
    p->ms = p->ms ? p->ms * 2 : (uint32_t)kPauseFirstMs;
    if (p->ms > most) p->ms = most;
    if (p->run == kPauseTries) return ++p->silences <= kPauseSays ? kPauseSay : 0;
    /* 0xffff for a length: nobody is listening there. Refusals and a stuck bus would not take the commands */
    return answer == kBusNonsense && (p->run == kPauseLong || p->run % 64 == 0) ? kPauseSetUp : 0;
}

/* Intel's LPSS functions can come out of the firmware asleep (D3hot), where every register reads as ones; an HP laptop
 * with Raptor Lake does (found by Knaphixis). IOPCIDevice::enablePCIPowerManagement only says how the device is to sleep
 * and never writes the power state, so this does. Leaving D3 may reset the header (No_Soft_Reset clear), so the BARs and
 * the command register are saved and put back. pm: the power management capability. 1 if it slept. */
static inline int lpss_wake(uint32_t (*rd)(void *, int), void (*wr)(void *, int, uint32_t), void (*wait)(void *, uint32_t us),
                            void *ctx, int pm) {
    uint32_t csr, head[16];
    if (!pm || (csr = rd(ctx, pm + 4)) == 0xffffffff || !(csr & 3)) return 0;
    for (int i = 1; i < 16; i++) head[i] = rd(ctx, i * 4);
    wr(ctx, pm + 4, csr & 0x00001e00);          /* D0, without PME_En and the write-1-to-clear PME status */
    wait(ctx, 20000);
    for (int i = 15; i > 1; i--) if (i != 2 && rd(ctx, i * 4) != head[i]) wr(ctx, i * 4, head[i]);
    wr(ctx, 4, head[1] & 0xffff);               /* the command last, once the BARs are back; the status half stays */
    return 1;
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

/* an input read: 2 bytes of length (counting themselves), then the report. 0 when nothing is pending, -1 for a length
 * that can't be (0xffff from a device that isn't listening) */
static inline int hid_input(const uint8_t *buf, size_t max) {
    if (max < 3) return -1;
    size_t n = le16(buf);
    return n > max ? -1 : n > 2 ? (int)n - 2 : 0;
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
        if (tag == 0x8e && size >= 6 && crs[i + 5] == 1) {
            // ACPI I2cSerialBus: dw_init only supports 7-bit addressing.
            // Never mask a 10-bit address into a different device on this bus.
            if (size < 18 || (crs[i + 7] & 1)) return 0;
            size_t data = le16(crs + i + 10);
            if (data < 6 || data > size - 12) return 0;
            uint16_t address = le16(crs + i + 16);
            return address <= 0x7f ? (uint8_t)address : 0;
        }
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

/* the connection speed of the first I2cSerialBus descriptor in Hz, 0 if there is none */
static inline uint32_t crs_i2c_speed(const uint8_t *crs, size_t len) {
    for (size_t i = 0; i < len;) {
        uint8_t tag = crs[i];
        size_t size = tag & 0x80 ? (i + 3 > len ? len : 3 + (size_t)le16(crs + i + 1)) : 1 + (size_t)(tag & 7);
        if (i + size > len || (tag >> 3) == 0x0f) break;
        if (tag == 0x8e && size >= 18 && crs[i + 5] == 1)
            return (uint32_t)le16(crs + i + 12) | (uint32_t)le16(crs + i + 14) << 16;
        i += size;
    }
    return 0;
}

/* The report ids of the mice in a report descriptor (0: its reports have none), at most `most` of them. Not of one that
 * says where it is instead of how far it went: a report of zeros would send its pointer into the corner. */
static inline unsigned hid_mice(const uint8_t *d, size_t n, uint8_t *ids, unsigned most) {
    unsigned page = 0, usage = 0, bits = 0, depth = 0, found = 0;
    uint8_t id = 0;
    bool mouse = false, fresh = false, in = false;  /* in a mouse, its report not seen yet, or taken */
    for (size_t i = 0; i < n;) {
        const uint8_t b = d[i];
        const size_t size = b == 0xfe ? (i + 1 < n ? d[i + 1] + 2 : 0) : ((b & 3) == 3 ? 4 : (b & 3));
        if (i + 1 + size > n) break;
        unsigned v = 0;
        for (size_t k = 0; k < size && k < 4; k++) v |= (unsigned)d[i + 1 + k] << (8 * k);
        if ((b & 0xfc) == 0x04) page = v;
        else if ((b & 0xfc) == 0x08) usage = v;
        else if ((b & 0xfc) == 0x84) { id = (uint8_t)v; fresh = mouse; }
        else if ((b & 0xfc) == 0xa0 && !depth++) fresh = mouse = page == 1 && usage == 2;
        else if ((b & 0xfc) == 0xc0 && depth && !--depth) mouse = false;
        else if ((b & 0xfc) == 0x74) bits = v;
        else if ((b & 0xfc) == 0x80 && mouse) {
            const bool place = !(v & 5) && bits > 1 && page < 0xff00;       /* neither constant nor relative, and no button */
            if (fresh) {
                fresh = false;
                in = !place && found < most;
                if (in) ids[found++] = id;
            } else if (in && place) { found--; in = false; }
        }
        i += 1 + size;
    }
    return found;
}

/* A precision touchpad stays in its mouse mode, but its descriptor also declares the touchpad
 * (digitizer) collections; macOS then expects digitizer reports and logs a line for every mouse
 * report, hundreds a second. Leave those collections out when the device has a mouse collection.
 * Returns the new length (the descriptor is filtered in place). */
static inline size_t hid_mouse_only(uint8_t *d, size_t n) {
    struct Part { size_t from, to; bool mouse, pad; } part[16];
    unsigned parts = 0, depth = 0, page = 0, usage = 0;
    size_t from = 0;
    bool mouse = false, pad = false;
    for (size_t i = 0; i < n;) {
        const uint8_t b = d[i];
        const size_t size = b == 0xfe ? (i + 1 < n ? d[i + 1] + 2 : 0) : ((b & 3) == 3 ? 4 : (b & 3));
        if (i + 1 + size > n) return n;
        unsigned v = 0;
        for (size_t k = 0; k < size && k < 4; k++) v |= (unsigned)d[i + 1 + k] << (8 * k);
        if ((b & 0xfc) == 0x04) page = v;                   // usage page
        else if ((b & 0xfc) == 0x08) usage = v;             // usage
        else if ((b & 0xfc) == 0xa0) {                      // collection
            if (!depth++) { mouse = page == 1 && usage == 2; pad = page == 0x0d && (usage == 0x05 || usage == 0x0e); }
        } else if ((b & 0xfc) == 0xc0) {                    // end collection
            if (!depth) return n;
            if (!--depth) {
                if (parts == 16) return n;
                part[parts++] = {from, i + 1 + size, mouse, pad};
                from = i + 1 + size;
            }
        }
        i += 1 + size;
    }
    bool haveMouse = false;
    for (unsigned p = 0; p < parts; p++) haveMouse |= part[p].mouse;
    if (!haveMouse || depth || from != n) return n;
    size_t out = 0;
    for (unsigned p = 0; p < parts; p++) {
        for (size_t i = part[p].from; i < part[p].to;) {
            const uint8_t b = d[i];
            const size_t size = b == 0xfe ? (size_t)d[i + 1] + 2 : ((b & 3) == 3 ? 4 : (b & 3));
            /* global items carry over into the collections that follow, so a dropped one keeps those (not its report id) */
            const bool keep = !part[p].pad || ((b & 0x0c) == 0x04 && (b & 0xfc) != 0x84 && b != 0xfe);
            for (size_t k = 0; k <= size; k++, i++)
                if (keep) d[out++] = d[i];
        }
    }
    return out;
}

/* GpioInt flags, as the descriptor has them: bit 0 edge (else level), bits 2:1 active high, low, both */
enum { GPIO_INT_EDGE = 1, GPIO_INT_POLARITY = 3 << 1, GPIO_INT_ACTIVE_LOW = 1 << 1, GPIO_INT_ACTIVE_BOTH = 2 << 1 };

/* the first GpioInt (a GPIO connection of interrupt type) of a _CRS buffer: its first pin, its flags and the path of
 * its controller, NUL-terminated in path[max]. 1 if there is one */
static inline int crs_gpio_int(const uint8_t *crs, size_t len, uint16_t *pin, uint16_t *flags, char *path,
                               size_t max) {
    for (size_t i = 0; i < len;) {
        uint8_t tag = crs[i];
        size_t size = tag & 0x80 ? (i + 3 > len ? len : 3 + (size_t)le16(crs + i + 1)) : 1 + (size_t)(tag & 7);
        if (i + size > len || (tag >> 3) == 0x0f) break;
        if (tag == 0x8c && size >= 23 && crs[i + 4] == 0) {
            const uint8_t *d = crs + i;
            size_t pins = le16(d + 14), name = le16(d + 17), vendor = le16(d + 19), end = vendor ? vendor : size;
            if (pins < 23 || pins + 2 > name || name >= end || end > size || !max) return 0;
            size_t n = 0;
            while (name + n < end && d[name + n] && n + 1 < max) { path[n] = (char)d[name + n]; n++; }
            if (!n || name + n >= end || d[name + n]) return 0;      /* empty, unterminated or too long */
            path[n] = 0;
            *pin = le16(d + pins);
            *flags = le16(d + 7);
            return 1;
        }
        i += size;
    }
    return 0;
}
