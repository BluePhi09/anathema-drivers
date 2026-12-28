/* Multiboot guest. Only QEMU's PCI bus, PIT, debug console and test NIC are used. */
#include <stdint.h>

asm(".section .text\n"
    ".long 0x1badb002, 0, -0x1badb002\n"
    ".global _start\n"
    "_start: cli\n"
    "cld\n"
    "mov $0x800000, %esp\n"
    "call test\n"
    "hlt\n");

static void out8(uint16_t port, uint8_t value) { asm volatile("outb %0,%1" :: "a"(value), "Nd"(port)); }
static uint8_t in8(uint16_t port) {
    uint8_t v;
    asm volatile("inb %1,%0" : "=a"(v) : "Nd"(port));
    return v;
}
static void print(const char *s) {
    while (*s) out8(0xe9, *s++);
    out8(0xe9, '\n');
}
[[noreturn]] static void finish(const char *msg, uint8_t status) {
    print(msg);
    out8(0xf4, status);
    for (;;) asm volatile("hlt");
}
#define CHECK(expr) do { if (!(expr)) finish("FAIL " #expr, 1); } while (0)
#define LOG(fmt, ...) finish("FAIL " fmt, 1)

/* PIT channel 2 one-shot, independent of the TCG host's clock rate. */
static void IODelay(unsigned us) {
    unsigned ticks = (us * 1193 + 999) / 1000;
    out8(0x61, 0);
    out8(0x43, 0xb0);
    out8(0x42, ticks);
    out8(0x42, ticks >> 8);
    out8(0x61, 1);
    while (!(in8(0x61) & 0x20)) asm volatile("pause");
}
static void IOSleep(unsigned ms) {
    while (ms--) IODelay(1000);
}
#include "../hardware.h"

static uint32_t pci(unsigned offset) {
    uint32_t val;
    asm volatile("outl %0,%1" :: "a"(0x80002000u | offset), "d"((uint16_t)0xcf8)); // 00:04.0
    asm volatile("inl %1,%0" : "=a"(val) : "d"((uint16_t)0xcfc));
    return val;
}

alignas(4096) static TxDesc tx[kNumTx];
alignas(4096) static RxDesc rx[kNumRx];
alignas(4096) static uint8_t buffers[kNumRx][kBufSize];
static uint32_t mta[128];
static const uint8_t mac[] = {0x52, 0x54, 0, 0x12, 0x34, 0x56};
static uint8_t request[60] = {
    255,255,255,255,255,255, 0x52,0x54,0,0x12,0x34,0x56, 8,6,
    0,1, 8,0, 6,4, 0,1, 0x52,0x54,0,0x12,0x34,0x56, 10,0,2,15,
    0,0,0,0,0,0, 10,0,2,2
};

static bool intx() { return (pci(4) & (1u << 19)) != 0; } // PCI Status.Interrupt Status

extern "C" void test() {
    uint32_t id = pci(0);
    CHECK(id == 0x100e8086 || id == 0x10d38086);
    uint32_t base = pci(0x10) & ~15u;
    CHECK(base && base != 0xfffffff0u);
    pci(4);
    asm volatile("outw %0,%1" :: "a"((uint16_t)6), "d"((uint16_t)0xcfc)); // memory + bus master
    GbeHardware hw{(volatile uint8_t *)base, id == 0x100e8086 ? kMac82540 : kMac82574, nullptr};
    print(hw.mac == kMac82540 ? "82540EM" : "82574L");
    hw.resetMac();
    uint8_t addr[6];
    CHECK(hw.readMac(addr));
    for (unsigned i = 0; i < 6; ++i) CHECK(addr[i] == mac[i]);
    hw.wr(R_RAH0, 0); // force the fallback, including nonzero word offsets
    CHECK(hw.readMac(addr));
    for (unsigned i = 0; i < 6; ++i) CHECK(addr[i] == mac[i]);
    hw.writeRar0(addr);
    print("MAC and EEPROM OK");

    hw.wr(R_ICS, INT_LSC);
    CHECK(!intx());
    CHECK(!hw.claimInterrupt(false)); // masked, shared IRQ
    hw.wr(R_IMS, INT_ENABLE_MASK);
    IOSleep(1);
    CHECK(intx()); // still latched after unmask
    CHECK(hw.claimInterrupt(false) & INT_LSC);
    CHECK(!intx());
    CHECK(!(hw.rr(R_IMS) & INT_ENABLE_MASK));
    CHECK(!hw.claimInterrupt(false));
    print("INTx cause filter OK");

    for (unsigned i = 0; i < kNumRx; ++i) rx[i].addr = (uintptr_t)buffers[i];
    hw.programRings((uintptr_t)tx, (uintptr_t)rx);
    hw.writeFilters(mta, 128, false, false, true);
    hw.wr(R_RDT, kNumRx - 1);
    hw.setupLink(ANAR_10HD | ANAR_10FD | ANAR_100HD | ANAR_100FD, GTCR_1000FD);
    CHECK(hw.poll(R_STATUS, STATUS_LU, STATUS_LU, 3000));
    IOSleep(1100); // QEMU e1000 delays receive after RCTL changes
    (void)hw.rr(R_ICR);
    print("link up");

    uint32_t tail = 0;
    for (unsigned n = 0; n < kNumTx + 4; ++n) {
        unsigned t = tail, r = n % kNumRx;
        hw.wr(R_IMS, INT_ENABLE_MASK);
        hw.submit(tx, tail, (uintptr_t)request, sizeof(request));
        for (unsigned i = 0; i < 1000 && (!(rx[r].status & RXS_DD) || !intx()); ++i) IOSleep(1);
        CHECK(intx());
        __sync_synchronize();
        CHECK(tx[t].status & TXS_DD);
        CHECK((rx[r].status & (RXS_DD | RXS_EOP)) == (RXS_DD | RXS_EOP));
        CHECK(!(rx[r].errors & RXE_FRAME) && rx[r].length >= 42);
        const volatile uint8_t *reply = buffers[r];
        CHECK(reply[12] == 8 && reply[13] == 6 && reply[20] == 0 && reply[21] == 2);
        for (unsigned i = 0; i < 6; ++i) CHECK(reply[i] == mac[i] && reply[32 + i] == mac[i]);
        for (unsigned i = 0; i < 4; ++i) CHECK(reply[28 + i] == request[38 + i] && reply[38 + i] == request[28 + i]);
        CHECK(hw.claimInterrupt(false) & INT_RXT0);
        rx[r].status = 0;
        __sync_synchronize();
        hw.wr(R_RDT, r);
    }
    hw.disableInterrupts();
    finish("PASS 260 ARP replies, TX/RX wrapped", 0x10);
}
