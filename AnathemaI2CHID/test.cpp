// host test for i2chid.h against a fake DesignWare controller: clang++ -std=gnu++17 -o /tmp/t test.cpp && /tmp/t
#include "i2chid.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <deque>
#include <vector>

struct Fake {
    uint32_t reg[64] = {};
    std::vector<uint32_t> commands;
    std::deque<uint8_t> rx;
    uint8_t next = 0;
    int nak = 0;
};
static uint32_t rd(void *c, uint32_t r) {
    Fake *f = (Fake *)c;
    switch (r) {
    case DW_COMP_TYPE: return DW_MAGIC;
    case DW_COMP_PARAM: return 7u << 16 | 7u << 8;          // 8 deep fifos
    case DW_ENABLE_STATUS: return f->reg[DW_ENABLE / 4];
    case DW_RXFLR: return (uint32_t)f->rx.size();
    case DW_TXFLR: case DW_STATUS: return 0;
    case DW_DATA_CMD: { assert(!f->rx.empty()); uint8_t v = f->rx.front(); f->rx.pop_front(); return v; }
    case DW_TX_ABRT_SOURCE: return (uint32_t)f->nak;
    default: return f->reg[r / 4];
    }
}
static void wr(void *c, uint32_t r, uint32_t v) {
    Fake *f = (Fake *)c;
    if (r != DW_DATA_CMD) { f->reg[r / 4] = v; return; }
    f->commands.push_back(v);
    if (v & DW_CMD_READ) { assert(f->rx.size() < 8); f->rx.push_back(f->next++); }
}
static void dl(void *, uint32_t) {}

/* a PCI function's configuration space: in D3 at first, and with its header lost on the way out if `forgets` */
struct FakePCI { uint32_t cfg[64] = {}; bool forgets = false; int writes = 0; };
static void checkWake() {
    auto rd = [](void *c, int r) { return ((FakePCI *)c)->cfg[r / 4]; };
    auto wr = [](void *c, int r, uint32_t v) {
        FakePCI *f = (FakePCI *)c;
        f->writes++;
        if (r == 0x84 && (f->cfg[r / 4] & 3) && !(v & 3) && f->forgets) f->cfg[1] = f->cfg[4] = f->cfg[5] = 0;
        f->cfg[r / 4] = v;
    };
    auto wait = [](void *, uint32_t) {};
    for (bool forgets : {false, true}) {
        FakePCI f;
        f.forgets = forgets;
        f.cfg[1] = 0x00100006; f.cfg[4] = 0x1114d004; f.cfg[5] = 0x60; f.cfg[0x84 / 4] = 0x8103;
        assert(lpss_wake(rd, wr, wait, &f, 0x80) == 1);
        assert(!(f.cfg[0x84 / 4] & 0x8103));                       // awake, no PME, its status not cleared by accident
        assert((f.cfg[1] & 0xffff) == 6 && f.cfg[4] == 0x1114d004 && f.cfg[5] == 0x60);
        f.writes = 0;
        assert(lpss_wake(rd, wr, wait, &f, 0x80) == 0 && !f.writes);   // awake already: left alone
    }
    FakePCI none;
    assert(lpss_wake(rd, wr, wait, &none, 0) == 0 && !none.writes);
}

int main() {
    checkWake();
    Fake f;
    DWBus b = {rd, wr, dl, &f};
    assert(dw_init(&b, 0x2c) && f.reg[DW_TAR / 4] == 0x2c && f.reg[DW_ENABLE / 4] == 1 && f.reg[DW_FS_HCNT / 4]);

    const uint8_t w[2] = {0x20, 0x00};
    uint8_t r[30];
    assert(dw_transfer(&b, w, 2, r, 30));                    // more than the fifo holds
    assert(f.commands.size() == 32 && f.commands[0] == 0x20 && f.commands[2] == (DW_CMD_READ | DW_CMD_RESTART));
    assert(f.commands[31] == (DW_CMD_READ | DW_CMD_STOP) && r[0] == 0 && r[29] == 29);
    f.commands.clear();
    assert(dw_transfer(&b, w, 2, nullptr, 0) && f.commands[1] == DW_CMD_STOP);
    f.nak = 1;
    assert(!dw_transfer(&b, w, 2, r, 4));

    uint8_t d[30] = {30, 0, 0, 1, 0x40, 0x01, 2, 0, 3, 0, 20, 0, 4, 0, 0, 0, 5, 0, 6, 0, 0x6d, 0x04, 1, 0, 2, 0};
    I2CHIDDescriptor h;
    assert(hid_descriptor(d, &h) && h.report_desc_length == 0x140 && h.input_register == 3 && h.command_register == 5);
    assert(h.vendor == 0x046d && h.max_input_length == 20);
    d[0] = 29;
    assert(!hid_descriptor(d, &h));

    const uint8_t in[8] = {6, 0, 1, 2, 3, 4};
    assert(hid_input(in, 8) == 4);
    const uint8_t none[8] = {0, 0}, bad[8] = {0xff, 0xff};
    assert(!hid_input(none, 8) && !hid_input(bad, 8));

    // GpioInt (Level, ActiveLow, ExclusiveAndWake, PullUp, 0, "\\_SB.GPIO") {8}, as an AMD laptop's touchpad has it
    const uint8_t gpio[] = {0x8c, 32, 0, 1, 0, 1, 0, 0x12, 0, 1, 0, 0, 0, 0, 23, 0, 0, 25, 0, 35, 0, 0, 0,
                            8, 0, '\\', '_', 'S', 'B', '.', 'G', 'P', 'I', 'O', 0, 0x79, 0};
    uint16_t pin = 0, flags = 0;
    char path[16];
    assert(crs_gpio_int(gpio, sizeof(gpio), &pin, &flags, path, sizeof(path)));
    assert(pin == 8 && (flags & GPIO_INT_POLARITY) == GPIO_INT_ACTIVE_LOW && !(flags & GPIO_INT_EDGE));
    assert(!strcmp(path, "\\_SB.GPIO"));
    assert(!crs_gpio_int(gpio, sizeof(gpio), &pin, &flags, path, 9));      // the path does not fit
    assert(!crs_gpio_int(gpio, 30, &pin, &flags, path, sizeof(path)));     // cut short
    uint8_t io[sizeof(gpio)];
    memcpy(io, gpio, sizeof(io));
    io[4] = 1;                                                           // GpioIo: not an interrupt
    assert(!crs_gpio_int(io, sizeof(io), &pin, &flags, path, sizeof(path)));

    // the bus speed of an I2cSerialBus (100 kHz here)
    const uint8_t bus100k[] = {0x8e, 15, 0, 2, 0, 1, 0, 0, 0, 1, 6, 0, 0xa0, 0x86, 0x01, 0, 0x15, 0, 0x79, 0};
    assert(crs_i2c_speed(bus100k, sizeof(bus100k)) == 100000 && !crs_i2c_speed(bus100k, 12));

    // the firmware's timing and standard mode
    DWTiming t = {0x1b0, 0x1fb, 0x48, 0xa0, 9, 1};
    Fake g;
    DWBus tb = {rd, wr, dl, &g, &t};
    assert(dw_init(&tb, 0x2c) && g.reg[DW_CON / 4] == 0x63 && g.reg[DW_SS_HCNT / 4] == 0x1b0);
    assert(g.reg[DW_FS_LCNT / 4] == 0xa0 && g.reg[DW_SDA_HOLD / 4] == 9);
    t = {};
    Fake h2;
    DWBus fb = {rd, wr, dl, &h2, &t};
    assert(dw_init(&fb, 0x15) && h2.reg[DW_CON / 4] == 0x65 && h2.reg[DW_FS_HCNT / 4] == 0x87 && !h2.reg[DW_SS_HCNT / 4]);

    // I2cSerialBus(0x2C, ControllerInitiated, 400000, AddressingMode7Bit, "\_SB.PCI0.I2C0") and a Memory32Fixed
    uint8_t crs[] = {0x86, 9, 0, 1, 0x00, 0x20, 0xdc, 0xfe, 0, 0x10, 0, 0,
                     0x8e, 15, 0, 2, 0, 1, 0, 0, 0, 1, 6, 0, 0x80, 0x1a, 0x06, 0, 0x2c, 0, 0x79, 0};
    // the slave address sits 16 bytes into the descriptor
    assert(crs_i2c_address(crs, sizeof(crs)) == 0x2c);
    assert(crs_memory32(crs, sizeof(crs)) == 0xfedc2000);
    assert(!crs_i2c_address(crs, 12));

    // The controller is 7-bit only. A 10-bit device must not alias a
    // different device at the low seven bits of its firmware address.
    uint8_t *bus = crs + 12;
    for (size_t len = 0; len < 18; ++len) assert(!crs_i2c_address(bus, len));
    bus[7] = 1;
    assert(!crs_i2c_address(bus, 18)); // 10-bit mode even at address 0x02c
    bus[17] = 1;
    assert(!crs_i2c_address(bus, 18)); // 0x12c is not 0x2c
    bus[7] = 0;
    assert(!crs_i2c_address(bus, 18)); // high byte in 7-bit mode
    bus[17] = 0;
    bus[16] = 0xac;
    assert(!crs_i2c_address(bus, 18)); // bit 7 in 7-bit mode
    bus[16] = 0x2c;
    bus[10] = 5;
    assert(!crs_i2c_address(bus, 18)); // address straddles the type data
    bus[10] = 7;
    assert(!crs_i2c_address(bus, 18)); // type data exceeds this descriptor
    bus[10] = 6;
    assert(crs_i2c_address(bus, 18) == 0x2c);
    const uint8_t vendor[] = {0x8e, 19, 0, 2, 0, 1, 0, 0, 0, 1, 7, 0,
                              0x80, 0x1a, 0x06, 0, 0x15, 0, 0xaa, 'I', '2', 0, 0x79, 0};
    assert(crs_i2c_address(vendor, sizeof(vendor)) == 0x15);
    // a mouse, a precision touchpad, its configuration and a vendor collection: the two in the middle are left out
    uint8_t pad[] = {0x05,0x01,0x09,0x02,0xa1,0x01,0x85,0x01,0x09,0x01,0xa1,0x00,0x05,0x09,0x81,0x02,0xc0,0xc0,
                     0x05,0x0d,0x09,0x05,0xa1,0x01,0x85,0x04,0x09,0x22,0xa1,0x02,0x81,0x02,0xc0,0xc0,
                     0x05,0x0d,0x09,0x0e,0xa1,0x01,0x85,0x03,0xb1,0x02,0xc0,
                     0x06,0x00,0xff,0x09,0x01,0xa1,0x01,0x85,0x0d,0xb1,0x02,0xc0};
    assert(hid_mouse_only(pad, sizeof(pad)) == 34);          // 30 kept, and the usage page item of each left out one
    assert(pad[22] == 0x06 && pad[23] == 0x00 && pad[24] == 0xff);
    // touchpad first: the report size and logical minimum it declares still reach the mouse collection after it
    uint8_t first[] = {0x05,0x0d,0x09,0x05,0xa1,0x01,0x85,0x04,0x15,0x00,0x75,0x08,0x81,0x02,0xc0,
                       0x05,0x01,0x09,0x02,0xa1,0x01,0x81,0x02,0xc0};
    const uint8_t after[] = {0x05,0x0d,0x15,0x00,0x75,0x08, 0x05,0x01,0x09,0x02,0xa1,0x01,0x81,0x02,0xc0};
    assert(hid_mouse_only(first, sizeof(first)) == sizeof(after) && !memcmp(first, after, sizeof(after)));
    // without a mouse collection the descriptor stays as it is
    uint8_t only[] = {0x05,0x0d,0x09,0x05,0xa1,0x01,0xc0};
    assert(hid_mouse_only(only, sizeof(only)) == sizeof(only));
    puts("i2chid: ok");
}
