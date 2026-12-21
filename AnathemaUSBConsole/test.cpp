// host test for usbser_proto.h and logtail.h: c++ -std=c++17 -Wall -o t test.cpp && ./t
#include "usbser_proto.h"
#include "logtail.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <string>

static void checkReq(const UsbSerReq &r, uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len,
                     const uint8_t *data = nullptr) {
    assert(r.bmRequestType == type && r.bRequest == req && r.wValue == value && r.wIndex == index && r.wLength == len);
    if (len) assert(memcmp(r.data, data, len) == 0);
}

// CP210x: uslcom's open + param + DTR/RTS, AN571's codes
static void checkCp210x() {
    UsbSerReq q[USBSER_MAX_REQS];
    assert(usbser_setup(USBSER_CP210X, 0, 115200, q) == 5);
    const uint8_t baud[4] = {0x00, 0xc2, 0x01, 0x00};   // 115200 little-endian
    const uint8_t flow[16] = {1, 0, 0, 0, 0x40, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    checkReq(q[0], 0x41, 0x00, 0x0001, 0, 0);            // IFC_ENABLE: UART on
    checkReq(q[1], 0x41, 0x1e, 0, 0, 4, baud);           // SET_BAUDRATE
    checkReq(q[2], 0x41, 0x03, 0x0800, 0, 0);            // SET_LINE_CTL: 8 bits, no parity, 1 stop
    checkReq(q[3], 0x41, 0x13, 0, 0, 16, flow);          // SET_FLOW: DTR active, RTS active, no handshake
    checkReq(q[4], 0x41, 0x07, 0x0303, 0, 0);            // SET_MHS: DTR and RTS on
    // the second interface of a CP2105 is addressed by its number
    assert(usbser_setup(USBSER_CP210X, 1, 921600, q) == 5);
    const uint8_t baud2[4] = {0x00, 0x10, 0x0e, 0x00};
    checkReq(q[1], 0x41, 0x1e, 0, 1, 4, baud2);
    for (int i = 0; i < 5; i++) assert(q[i].wIndex == 1);
    assert(usbser_setup(USBSER_CP210X, 0, 0, q) == -1);
}

// what a FTDI chip makes of wValue/wIndex, per AN232B-05 (fraction codes 0..7 = 0, 1/2, 1/4, 1/8, 3/8, 5/8, 3/4, 7/8)
static double ftdiRate(UsbSerChip kind, int32_t div) {
    static const int eighths[8] = {0, 4, 2, 1, 3, 5, 6, 7};
    uint32_t v = (uint32_t)div;
    int code = (v >> 14 & 3) | (v >> 16 & 1) << 2;
    uint32_t n = v & 0x3fff;
    if (kind == USBSER_FTDI_H) {
        assert(v & (1u << 17));
        return 12000000.0 * 8 / (8.0 * n + eighths[code]);
    }
    if (n == 0 && code == 0) return 3000000;
    if (n == 1 && code == 0) return 2000000;
    return 3000000.0 * 8 / (8.0 * n + eighths[code]);
}

static void checkFtdiDivisors() {
    // values printed in FTDI's tables for the 3 MHz chips
    assert(usbser_ftdi_divisor(USBSER_FTDI, 300) == 0x2710);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 9600) == 0x4138);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 115200) == 0x001a);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 230400) == 0x000d);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 460800) == 0x4006);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 921600) == 0x8003);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 2000000) == 1);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 3000000) == 0);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 2500000) == -1);   // between the two special rates: neither within 3 %
    assert(usbser_ftdi_divisor(USBSER_FTDI, 0) == -1);
    assert(usbser_ftdi_divisor(USBSER_FTDI, 100) == -1);       // divisor over 14 bits
    // a fraction with code bit 2: 3 MHz / 3.375 eighths... 24e6 / 27 = 888888
    assert(usbser_ftdi_divisor(USBSER_FTDI, 888888) == (3 | 1 << 16));
    // the hi-speed chips: 12 MHz with bit 17
    assert(usbser_ftdi_divisor(USBSER_FTDI_H, 115200) == (0xc068 | 1 << 17));
    assert(usbser_ftdi_divisor(USBSER_FTDI_H, 12000000) == (1 | 1 << 17));
    // every common rate lands within 3 % (the chips' tolerance) on every kind
    const uint32_t rates[] = {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 250000, 460800, 500000,
                              921600, 1000000, 1500000};
    for (UsbSerChip k : {USBSER_FTDI, USBSER_FTDI_MULTI, USBSER_FTDI_H})
        for (uint32_t b : rates) {
            int32_t d = usbser_ftdi_divisor(k, b);
            assert(d >= 0);
            double got = ftdiRate(k, d);
            assert(got > b * 0.97 && got < b * 1.03);
        }
}

static void checkFtdiSetup() {
    UsbSerReq q[USBSER_MAX_REQS];
    assert(usbser_ftdi_kind(0x0400) == USBSER_FTDI);       // FT232BM (QEMU's usb-serial)
    assert(usbser_ftdi_kind(0x0600) == USBSER_FTDI);       // FT232R
    assert(usbser_ftdi_kind(0x1000) == USBSER_FTDI);       // FT-X
    assert(usbser_ftdi_kind(0x0500) == USBSER_FTDI_MULTI); // FT2232C/D
    assert(usbser_ftdi_kind(0x0700) == USBSER_FTDI_H);
    assert(usbser_ftdi_kind(0x0100) == USBSER_NONE);
    assert(usbser_setup(USBSER_FTDI, 0, 115200, q) == 6);
    checkReq(q[0], 0x40, 0, 0, 0, 0);               // reset
    checkReq(q[1], 0x40, 3, 0x001a, 0, 0);          // 115200
    checkReq(q[2], 0x40, 4, 0x0008, 0, 0);          // 8N1
    checkReq(q[3], 0x40, 2, 0, 0, 0);               // no flow control
    checkReq(q[4], 0x40, 1, 0x0101, 0, 0);          // DTR
    checkReq(q[5], 0x40, 1, 0x0202, 0, 0);          // RTS
    assert(usbser_setup(USBSER_FTDI, 0, 888888, q) == 6);
    checkReq(q[1], 0x40, 3, 0x0003, 0x0001, 0);     // bit 16 in wIndex
    // port B of a FT2232H: the port in wIndex's low byte, the divisor's high bits in its high byte
    assert(usbser_setup(USBSER_FTDI_H, 1, 115200, q) == 6);
    checkReq(q[0], 0x40, 0, 0, 2, 0);
    checkReq(q[1], 0x40, 3, 0xc068, 0x0202, 0);
    checkReq(q[3], 0x40, 2, 0, 0x0002, 0);
    assert(usbser_setup(USBSER_FTDI, 0, 2500000, q) == -1);
    assert(usbser_setup(USBSER_NONE, 0, 115200, q) == -1);
}

// a stand-in for the kernel's log: same ring rules as log_putc_locked()
struct FakeLog {
    char data[64];
    XnuMsgBuf mb;
    FakeLog() {
        memset(data, 0, sizeof(data));
        mb = {XNU_MSG_MAGIC, (int)sizeof(data), 0, 0, data};
    }
    void put(const char *s) {
        for (; *s; s++) {
            data[mb.msg_bufx++] = *s;
            if (mb.msg_bufx >= mb.msg_size) mb.msg_bufx = 0;
        }
    }
};

struct Ring {
    char buf[4096];
    LogRing r;
    explicit Ring(uint32_t cap = 4096) { r = {buf, cap, 0, 0, 0, 0}; }
    std::string drain() {
        char out[4096];
        uint32_t n = logring_take(&r, out, sizeof(out));
        return std::string(out, n);
    }
};

static void checkTail() {
    {   // not wrapped yet: the replay is everything so far, NULs skipped, LF as CR LF
        FakeLog k;
        k.put("one\ntwo\n");
        Ring q;
        MsgTail t;
        msgtail_start(&t, &k.mb, &q.r, true, 1 << 20);
        assert(t.on && q.drain() == "one\r\ntwo\r\n");
        assert(msgtail_poll(&t, &k.mb, &q.r) == 0);
        k.put("three\n");
        assert(msgtail_poll(&t, &k.mb, &q.r) == 6 && q.drain() == "three\r\n");
    }
    {   // wrapped: oldest first, and a live write across the end of the ring
        FakeLog k;
        for (int i = 0; i < 10; i++) k.put("0123456789\n");     // 110 bytes into 64
        Ring q;
        MsgTail t;
        msgtail_start(&t, &k.mb, &q.r, true, 1 << 20);
        std::string s = q.drain();
        // the ring holds the last 64 bytes the kernel wrote
        std::string all;
        for (int i = 0; i < 10; i++) all += "0123456789\n";
        std::string last = all.substr(all.size() - 64), want;
        for (char c : last) { if (c == '\n') want += '\r'; want += c; }
        assert(s == want);
        k.put("abcdefghijklmnopqrstuvwxyz\n");   // wraps (bufx was 46)
        assert(msgtail_poll(&t, &k.mb, &q.r) == 27 && q.drain() == "abcdefghijklmnopqrstuvwxyz\r\n");
        // the replay limit keeps only the newest bytes
        Ring q2;
        MsgTail t2;
        msgtail_start(&t2, &k.mb, &q2.r, true, 10);
        assert(q2.drain() == "rstuvwxyz\r\n");     // the newest 10 bytes: 9 letters and the LF
        // no replay: only what comes after
        Ring q3;
        MsgTail t3;
        msgtail_start(&t3, &k.mb, &q3.r, false, 0);
        assert(q3.drain().empty());
        k.put("x\n");
        msgtail_poll(&t3, &k.mb, &q3.r);
        assert(q3.drain() == "x\r\n");
    }
    {   // a ring too small: the newest text is dropped and counted, and a marker on a line of its own says so once
        // there is room again
        FakeLog k;
        Ring q(400);
        MsgTail t;
        msgtail_start(&t, &k.mb, &q.r, true, 1 << 20);
        for (int i = 0; i < 8; i++) {
            k.put("0123456789012345678901234567890123456789012345678\n");   // 50 bytes, 51 sent
            msgtail_poll(&t, &k.mb, &q.r);
        }
        // 7 lines (357 bytes) fit, then 43 bytes of the 8th; its last 7 bytes are dropped
        assert(q.r.len == 400 && q.r.dropped == 7);
        assert(q.drain().size() == 400);
        k.put("after\n");
        msgtail_poll(&t, &k.mb, &q.r);
        std::string s = q.drain();
        assert(s.rfind("\r\n[anusbcon] 7 bytes of the kernel log dropped", 0) == 0);
        assert(s.size() >= 7 && s.substr(s.size() - 7) == "after\r\n");
        assert(q.r.droppedTotal == 7 && q.r.dropped == 0);
        // while the marker does not fit, everything after the first drop is dropped too
        Ring small(200);
        LogRing *r = &small.r;
        std::string fill(199, 'x');
        logring_put(r, fill.data(), (uint32_t)fill.size());
        logring_put(r, "ab", 2);
        assert(r->len == 200 && r->dropped == 1);
        small.drain();
        logring_put(r, "c", 1);                 // 200 free < marker + 256: still dropping
        assert(r->len == 0 && r->dropped == 2);
    }
    {   // a resized log: carry on from the new buffer's end, say so
        FakeLog k, k2;
        k.put("a\n");
        Ring q;
        MsgTail t;
        msgtail_start(&t, &k.mb, &q.r, true, 1 << 20);
        q.drain();
        k2.put("old text\n");
        k.mb.msg_bufc = k2.data;
        k.mb.msg_bufx = k2.mb.msg_bufx;
        msgtail_poll(&t, &k.mb, &q.r);
        assert(q.drain().find("resized") != std::string::npos);
        k2.put("new\n");
        k.mb.msg_bufx = k2.mb.msg_bufx;
        msgtail_poll(&t, &k.mb, &q.r);
        assert(q.drain() == "new\r\n");
    }
    {   // anything that is not a message buffer is left alone
        XnuMsgBuf bad = {0x1234, 64, 0, 0, nullptr};
        Ring q;
        MsgTail t;
        msgtail_start(&t, &bad, &q.r, true, 100);
        assert(!t.on && q.r.len == 0 && msgtail_poll(&t, &bad, &q.r) == 0);
        char d[8];
        XnuMsgBuf odd = {XNU_MSG_MAGIC, 8, 9, 0, d};    // write position outside the buffer
        assert(!msgtail_valid(&odd));
    }
}

int main() {
    checkCp210x();
    checkFtdiDivisors();
    checkFtdiSetup();
    checkTail();
    puts("ok");
    return 0;
}
