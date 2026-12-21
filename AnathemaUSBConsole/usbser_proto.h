/* The control requests that set up a USB serial adapter for the console: 8 data bits, no parity, 1 stop bit, no flow
 * control, DTR and RTS on. No kernel dependencies, so test.cpp checks the sequences on the host.
 *
 * CP210x (Silicon Labs): the request codes, values and the SET_FLOW block are those of OpenBSD's uslcom(4)
 * (sys/dev/usb/uslcom.c 1.45, ISC, Copyright (c) 2006 Jonathan Gray), which follows Silicon Labs AN571 ("CP210x
 * Virtual COM Port Interface"). uslcom_open() enables the UART, uslcom_param() sets the baud rate, the line control
 * and the flow control, uslcom_set() DTR and RTS; the order and the values below are the same, the code is ours.
 * Every request goes to the interface (bmRequestType 0x41) with wIndex = the interface number.
 *
 * FTDI: the vendor requests and their values are FTDI's (OpenBSD's uftdireg.h restates them, BSD-2-Clause, NetBSD
 * Foundation). The baud rate divisor follows FTDI's application note AN232B-05, "Configuring FT232R, FT2232 and
 * FT232B Baud Rates": a 14-bit integer divisor of a 3 MHz clock (12 MHz on the hi-speed chips, with bit 17 set) plus
 * a 3-bit fraction in eighths, coded 0, 0.5, 0.25, 0.125, 0.375, 0.625, 0.75, 0.875 for codes 0..7. Codes 0..3 go
 * into wValue bits 14..15, code bit 2 into the divisor's bit 16. Single-port chips take bits 16.. in wIndex as they
 * are; multi-port chips take them in wIndex's high byte, the port (1 = A) in its low byte. Divisors 0 and 1 mean
 * 3 and 2 Mbaud on the 3 MHz chips. */
#pragma once
#include <stdint.h>

enum UsbSerChip {
    USBSER_NONE = 0,
    USBSER_CP210X,
    USBSER_FTDI,        /* FT232BM/R and FT-X: single port, 3 MHz divisor clock */
    USBSER_FTDI_MULTI,  /* FT2232C/D: several ports, 3 MHz clock */
    USBSER_FTDI_H,      /* FT2232H, FT4232H, FT232H: 12 MHz clock */
};

struct UsbSerReq {
    uint8_t bmRequestType;
    uint8_t bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
    uint8_t data[16];
};

enum {
    USBSER_MAX_REQS = 8,
    USBSER_DEFAULT_BAUD = 115200,

    /* CP210x, interface requests */
    CP210X_OUT = 0x41,
    CP210X_IFC_ENABLE = 0x00,
    CP210X_SET_LINE_CTL = 0x03,
    CP210X_SET_MHS = 0x07,
    CP210X_SET_FLOW = 0x13,
    CP210X_SET_BAUDRATE = 0x1e,
    CP210X_UART_ENABLE = 0x0001,
    CP210X_LINE_8N1 = 0x0800,           /* word length 8 in bits 8..15, no parity (bits 4..7), 1 stop bit (0..3) */
    CP210X_MHS_DTR_RTS_ON = 0x0303,     /* DTR and RTS on (bits 0, 1), with their write-enable bits 8, 9 */
    CP210X_FLOW_DTR_ON = 0x00000001,    /* ulControlHandshake: DTR statically active, no CTS/DSR handshake */
    CP210X_FLOW_RTS_ON = 0x00000040,    /* ulFlowReplace: RTS statically active, no RTS handshake, no XON/XOFF */

    /* FTDI, device requests */
    FTDI_OUT = 0x40,
    FTDI_SIO_RESET = 0,
    FTDI_SIO_MODEM_CTRL = 1,
    FTDI_SIO_SET_FLOW_CTRL = 2,
    FTDI_SIO_SET_BAUD_RATE = 3,
    FTDI_SIO_SET_DATA = 4,
    FTDI_RESET_SIO = 0,
    FTDI_DATA_8N1 = 0x0008,             /* 8 data bits (0..7), parity none (8..10), 1 stop bit (11..13) */
    FTDI_FLOW_NONE = 0,                 /* wIndex high byte */
    FTDI_DTR_HIGH = 0x0101,             /* FTDI sets DTR and RTS one request each */
    FTDI_RTS_HIGH = 0x0202,
};

/* Which divisor scheme a FTDI chip uses, from its bcdDevice (the chip generation; FTDI's own numbering). */
static inline UsbSerChip usbser_ftdi_kind(uint16_t bcdDevice) {
    switch (bcdDevice) {
    case 0x0500: return USBSER_FTDI_MULTI;       /* FT2232C/D */
    case 0x0700: case 0x0800: case 0x0900:       /* FT2232H, FT4232H, FT232H */
        return USBSER_FTDI_H;
    default: return bcdDevice < 0x0200 ? USBSER_NONE : USBSER_FTDI;   /* < 2.00: the old FT8U100AX, not handled */
    }
}

/* The FTDI divisor for `baud` as wValue | (bits 16.. << 16), or -1 if the chip cannot get within 3 %. */
static inline int32_t usbser_ftdi_divisor(UsbSerChip kind, uint32_t baud) {
    static const uint8_t code[8] = {0, 3, 2, 4, 1, 5, 6, 7};   /* eighths -> AN232B-05's fraction code */
    if (baud == 0) return -1;
    const bool hi = kind == USBSER_FTDI_H;
    const uint64_t clk8 = (hi ? 12000000ull : 3000000ull) * 8;
    uint64_t n8 = (clk8 + baud / 2) / baud;     /* the divisor in eighths, rounded */
    uint32_t v;
    if (!hi && n8 < 16) {
        /* below a divisor of 2 the 3 MHz chips have only the two special rates */
        if (baud > 3000000 * 103ull / 100 || baud < 2000000 * 97ull / 100) return -1;
        v = baud > 2500000 ? 0 : 1;
        uint32_t real = v == 0 ? 3000000 : 2000000;
        uint32_t diff = real > baud ? real - baud : baud - real;
        return (uint64_t)diff * 100 > (uint64_t)baud * 3 ? -1 : (int32_t)v;
    }
    if (n8 < 8 || (n8 >> 3) > 0x3fff) return -1;
    uint32_t c = code[n8 & 7];
    v = (uint32_t)(n8 >> 3) | ((c & 3) << 14) | ((c >> 2) << 16);
    if (hi) v |= 1u << 17;      /* use the 12 MHz clock */
    uint64_t real = clk8 / n8;
    uint64_t diff = real > baud ? real - baud : baud - real;
    if (diff * 100 > (uint64_t)baud * 3) return -1;
    return (int32_t)v;
}

/* Fills `out` (USBSER_MAX_REQS entries) with the requests that set up interface `ifnum` of the adapter at `baud`.
 * Returns how many, or -1 if the baud rate cannot be set. */
static inline int usbser_setup(UsbSerChip kind, uint8_t ifnum, uint32_t baud, UsbSerReq *out) {
    int n = 0;
    auto add = [&](uint8_t type, uint8_t req, uint16_t value, uint16_t index) -> UsbSerReq & {
        UsbSerReq &r = out[n++];
        r = UsbSerReq();
        r.bmRequestType = type;
        r.bRequest = req;
        r.wValue = value;
        r.wIndex = index;
        return r;
    };
    if (kind == USBSER_CP210X) {
        if (baud == 0 || baud > 3000000) return -1;
        add(CP210X_OUT, CP210X_IFC_ENABLE, CP210X_UART_ENABLE, ifnum);
        UsbSerReq &b = add(CP210X_OUT, CP210X_SET_BAUDRATE, 0, ifnum);
        b.wLength = 4;
        for (int i = 0; i < 4; i++) b.data[i] = (uint8_t)(baud >> (8 * i));
        add(CP210X_OUT, CP210X_SET_LINE_CTL, CP210X_LINE_8N1, ifnum);
        UsbSerReq &f = add(CP210X_OUT, CP210X_SET_FLOW, 0, ifnum);
        f.wLength = 16;
        const uint32_t flow[4] = {CP210X_FLOW_DTR_ON, CP210X_FLOW_RTS_ON, 0, 0};
        for (int w = 0; w < 4; w++)
            for (int i = 0; i < 4; i++) f.data[4 * w + i] = (uint8_t)(flow[w] >> (8 * i));
        add(CP210X_OUT, CP210X_SET_MHS, CP210X_MHS_DTR_RTS_ON, ifnum);
        return n;
    }
    if (kind != USBSER_FTDI && kind != USBSER_FTDI_MULTI && kind != USBSER_FTDI_H) return -1;
    int32_t div = usbser_ftdi_divisor(kind, baud);
    if (div < 0) return -1;
    /* single-port chips: port 0 (the default port); multi-port: 1 + the interface */
    const bool multi = kind != USBSER_FTDI;
    const uint16_t port = multi ? (uint16_t)(1 + ifnum) : 0;
    const uint16_t hiBits = (uint16_t)((uint32_t)div >> 16);
    add(FTDI_OUT, FTDI_SIO_RESET, FTDI_RESET_SIO, port);
    add(FTDI_OUT, FTDI_SIO_SET_BAUD_RATE, (uint16_t)div, multi ? (uint16_t)(hiBits << 8 | port) : hiBits);
    add(FTDI_OUT, FTDI_SIO_SET_DATA, FTDI_DATA_8N1, port);
    add(FTDI_OUT, FTDI_SIO_SET_FLOW_CTRL, 0, (uint16_t)(FTDI_FLOW_NONE << 8 | port));
    add(FTDI_OUT, FTDI_SIO_MODEM_CTRL, FTDI_DTR_HIGH, port);
    add(FTDI_OUT, FTDI_SIO_MODEM_CTRL, FTDI_RTS_HIGH, port);
    return n;
}
