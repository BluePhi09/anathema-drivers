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

int main() {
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

    // I2cSerialBus(0x2C, ControllerInitiated, 400000, AddressingMode7Bit, "\_SB.PCI0.I2C0") and a Memory32Fixed
    uint8_t crs[] = {0x86, 9, 0, 1, 0x00, 0x20, 0xdc, 0xfe, 0, 0x10, 0, 0,
                     0x8e, 15, 0, 2, 0, 1, 0, 0, 0, 1, 6, 0, 0x80, 0x1a, 0x06, 0, 0x2c, 0, 0x79, 0};
    // the slave address sits 16 bytes into the descriptor
    assert(crs_i2c_address(crs, sizeof(crs)) == 0x2c);
    assert(crs_memory32(crs, sizeof(crs)) == 0xfedc2000);
    assert(!crs_i2c_address(crs, 12));
    puts("i2chid: ok");
}
