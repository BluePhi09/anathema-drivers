/* Ported from OpenBSD: if_axen.c,v 1.34 2024/10/07 07:35:40 kevlo */

/*
 * Copyright (c) 2013 Yojiro UO <yuo@openbsd.org>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

/* AnathemaAXEN: ASIX AX88179 USB 3.0 gigabit Ethernet (and the AX88179A / AX88772D the same code drives), a port of
 * OpenBSD's axen(4) to IOKit. macOS ships no driver for these chips.
 *
 * It is also Anathema's first USB network driver, laid out to be copied:
 *  - Matching (Info.plist): one personality on the IOUSBHostDevice puts Apple's AppleUSBHostCompositeDevice on it,
 *    which selects configuration 1 and publishes IOUSBHostInterface nubs; ours matches interface 0 by vendor,
 *    product, configuration and interface number. That is how Apple's own AppleUSBEthernet is matched.
 *  - start(): open the interface, walk its endpoint descriptors, copyPipe() each endpoint once and keep the pipes
 *    for the driver's lifetime.
 *  - Control requests are synchronous (IOUSBHostInterface::deviceRequest) and only ever issued from our own work
 *    loop or start/stop, never from a USB completion: IOUSBHost runs them by sleeping on the device's work loop.
 *  - Bulk and interrupt transfers are asynchronous (IOUSBHostPipe::io with an IOUSBHostCompletion). Completions run
 *    on IOUSBHost's thread, not ours: the receive completion hands frames to the interface and re-arms itself, the
 *    transmit completion returns its buffer to a spinlocked free list and restarts the output queue, the interrupt
 *    completion only pokes our timer. Anything that needs a control request (link, PHY) runs on our work loop.
 *  - disable()/willTerminate() clear `running` first, then abort the pipes synchronously; completions check
 *    `running` and do not re-arm.
 *  - Trouble: a request costs at most half a second, and the first one without an answer ends the series it belongs
 *    to, so no call holds the gate for long. The timer clears halted pipes, sees a chip that lost its settings or
 *    does not answer, and sets it up again, at growing intervals (shared/net_card.h). `enabled` says the interface is
 *    up, `running` that the chip is.
 *
 * What differs from axen(4): several receive and transmit transfers in flight instead of one each; link changes
 * come from the interrupt endpoint (axen leaves it unused) as well as a one-second PHY poll; the PHY is driven by a
 * few lines of clause-22 autonegotiation instead of OpenBSD's mii layer; receive bounds are checked against the
 * transfer length; stopping the interface stops the receiver instead of re-running the chip init; frames with a bad
 * checksum go up marked bad instead of being dropped. No TSO, no jumbo frames, no wake-on-LAN. */

#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
/* RootDomain.h (pulled in by IOUSBHostDevice.h) uses these without declaring them in this SDK; as in
 * AnathemaACPIPlatform/anacpi.h */
typedef uint64_t IOPMDriverAssertionID;
typedef uint64_t IOPMDriverAssertionType;
typedef uint32_t IOPMDriverAssertionLevel;
#include <IOKit/usb/IOUSBHostDevice.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <libkern/OSByteOrder.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include "axen_hw.h"
#include "../shared/anx_off.h"
#include "../shared/net_card.h"

#define LOG(fmt, ...) IOLog("AnathemaAXEN: " fmt "\n", ##__VA_ARGS__)

enum {
    kNumRx = 4,             /* bulk-in transfers kept in flight */
    kNumTx = 32,            /* bulk-out transfers, one frame each */
    kRxBufMax = 24 * 1024,  /* the SuperSpeed aggregation buffer; the chip is told size - 1 KiB */
    kTxBufSize = 2048,
    kMaxFrame = 1518,       /* 1514 + a VLAN tag */
    kMaxPacked = 200,       /* axen's sanity limit on frames per transfer */
    kCtrlTimeoutMs = 500,
    kMaxEmpty = 1000,       /* transfers in a second without one good frame, before the next has to wait for the timer */
    kMaxHalts = 5,          /* halts of a pipe without a good transfer in between, before the chip is set up again */
    kTxTimeoutMs = 5000,
};

enum Chip { kAX179 = 1, kAX179A = 2, kAX772D = 4 };

class AnathemaAXEN;

struct UsbSlot {
    AnathemaAXEN *owner;
    IOBufferMemoryDescriptor *md;
    uint8_t *va;
    IOUSBHostCompletion done;
    UsbSlot *next;          /* tx free list */
    volatile uint32_t armed;    /* rx/intr: a transfer is outstanding; claimed with compare-and-swap */
};

class AnathemaAXEN : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaAXEN)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    bool willTerminate(IOService *provider, IOOptionBits options) override;
    IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
    IOReturn setPowerState(unsigned long state, IOService *policyMaker) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {     // the adapter is gone: IOKit calls stop() only once nobody holds the interface open any more
        if (provider == intf && intfOpen) { intf->close(this); intfOpen = false; }
        return IOEthernetController::didTerminate(provider, options, defer);
    }

    bool createWorkLoop() override;
    IOWorkLoop *getWorkLoop() const override;
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *netif) override;

    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    UInt32 outputPacket(mbuf_t m, void *param) override;

    UInt32 getFeatures() const override;
    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setHardwareAddress(const IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

private:
    IOUSBHostInterface *intf;
    IOUSBHostPipe *pipeIn, *pipeOut, *pipeIntr;
    uint16_t outMaxPacket;
    uint8_t addrIn, addrOut, addrIntr;
    uint32_t chip;
    uint16_t bcdDevice;
    const char *model;
    uint32_t rxBufSize;
    bool intfOpen;

    IOWorkLoop *workLoop;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10h, *medium10f, *medium100h, *medium100f, *medium1000;

    UsbSlot rx[kNumRx], tx[kNumTx], intr;
    UsbSlot *txFree;
    IOSimpleLock *txLock;
    volatile bool txStalled;
    volatile bool linkHint;     /* the interrupt endpoint's view of the link */
    /* transfer counters, published as the "AXEN Counters" property once a second for ioreg */
    volatile uint32_t nRxArm, nRxDone, nRxFail, nTxDone, nTxFail, nIntrDone, nIntrFail;
    /* why it does not run, published with them: the log says each trouble only once */
    volatile uint32_t nUp, upStep, reqErr, haltErr, nUnhalt, nSeconds;
    void publishCounters();

    IOEthernetAddress macAddr;
    uint8_t mcastHash[8];
    uint16_t advertise, advertise1000;
    bool enabled;               /* the interface is up */
    volatile bool running;      /* the chip is set up and transfers go */
    volatile bool gone, asleep; /* no request and no transfer any more */
    uint32_t never;             /* stands in for net_card's status register: always "answers" */
    AnaCard card;               /* when to try again */
    uint32_t leftMs;            /* of this series of requests */
    bool cut;                   /* the series is over: one was not answered */
    bool said;                  /* the first failure of this trouble is in the log */
    uint32_t deaf;              /* seconds in a row without an answer */
    bool rxOdd;                 /* a second ago the receiver read as switched off */
    volatile bool haltIn, haltOut, haltIntr, txStuck, linkAsk;
    bool aborted;               /* clear all pipes before the next start */
    uint32_t haltsIn, haltsOut;
    volatile uint32_t emptyRx, burstIntr;
    uint64_t lastSecond;
    bool promisc, allMulti;
    bool linkUp;
    uint32_t linkSpeed;
    bool linkFull;
    uint16_t srSeen;

    /* chip access (ported from axen_cmd and friends) */
    void begin(uint32_t ms) { leftMs = ms; cut = gone || asleep; }
    void nap(uint32_t ms);
    void spent(uint64_t since);
    IOReturn request(StandardUSB::DeviceRequest &req, void *buf);
    IOReturn cmd(uint16_t c, uint16_t index, uint16_t val, void *buf);
    uint8_t read1(uint8_t reg);
    void write1(uint8_t reg, uint8_t v);
    uint16_t read2(uint8_t reg);
    void write2(uint8_t reg, uint16_t v);
    uint16_t miiRead(uint8_t reg);
    void miiWrite(uint8_t reg, uint16_t v);

    bool chipInit();
    void setRxFilter();
    void setMedium(uint32_t speed, bool full);
    void setupPhy();
    void checkLink();
    bool up();
    void halt();
    void fault(const char *why);
    void second();
    bool clearHalts();
    /* the one bit a chip that was reset has lost; the others may be the chip's to change */
    static bool receiverOn(uint16_t v) { return v != 0xffff && (v & AX_RXCTL_START); }
    bool unhalt(IOUSBHostPipe *pipe, uint8_t address);
    bool failed();

    bool allocSlot(UsbSlot &s, size_t bytes, IOUSBHostCompletionAction action);
    void freeSlot(UsbSlot &s);
    void armRx(UsbSlot *s);
    void armIntr();
    void abortPipes();
    bool parseRx(const uint8_t *buf, uint32_t len);

    static void rxDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void txDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void intrDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    void tick(IOTimerEventSource *src);
};

OSDefineMetaClassAndStructors(AnathemaAXEN, IOEthernetController)
#define super IOEthernetController

/* ---- chip access */

void AnathemaAXEN::nap(uint32_t ms) {
    if (cut) return;
    IOSleep(ms);
    leftMs -= ms < leftMs ? ms : leftMs;
}

void AnathemaAXEN::spent(uint64_t since) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time() - since, &ns);
    uint64_t ms = ns / 1000000;
    leftMs -= ms < leftMs ? (uint32_t)ms : leftMs;
}

IOReturn AnathemaAXEN::request(StandardUSB::DeviceRequest &req, void *buf) {
    if (gone || asleep || !leftMs) cut = true;
    if (cut) return kIOReturnNotResponding;
    uint32_t done = 0;
    uint64_t t = mach_absolute_time();
    IOReturn r = intf->deviceRequest(req, buf, done, leftMs < kCtrlTimeoutMs ? leftMs : kCtrlTimeoutMs);
    spent(t);
    if (r == kIOReturnSuccess && done != req.wLength) r = kIOReturnUnderrun;
    if (r == kIOReturnSuccess) return r;
    reqErr = r;
    /* "I do not know this one" costs nothing and says nothing about the next request. Anything else does. */
    if (r != kUSBHostReturnPipeStalled && r != kIOReturnUnderrun) cut = true;
    if (!said && !gone && !asleep) LOG("request 0x%02x index 0x%x value 0x%x failed: 0x%x", req.bRequest, req.wIndex, req.wValue, r);
    said = true;
    return r;
}

IOReturn AnathemaAXEN::cmd(uint16_t c, uint16_t index, uint16_t val, void *buf) {
    StandardUSB::DeviceRequest req;
    req.bmRequestType = (AX_CMD_OUT(c) ? kDeviceRequestDirectionOut : kDeviceRequestDirectionIn) |
                        kDeviceRequestTypeVendor | kDeviceRequestRecipientDevice;
    req.bRequest = AX_CMD_REQ(c);
    req.wValue = val;
    req.wIndex = index;
    req.wLength = AX_CMD_LEN(c);
    return request(req, buf);
}

uint8_t AnathemaAXEN::read1(uint8_t reg) {
    uint8_t v = 0;
    cmd(AX_CMD_READ1, 1, reg, &v);
    return v;
}

void AnathemaAXEN::write1(uint8_t reg, uint8_t v) { cmd(AX_CMD_WRITE1, 1, reg, &v); }

uint16_t AnathemaAXEN::read2(uint8_t reg) {
    uint16_t v = 0;
    cmd(AX_CMD_READ2, 2, reg, &v);
    return OSSwapLittleToHostInt16(v);
}

void AnathemaAXEN::write2(uint8_t reg, uint16_t v) {
    uint16_t le = OSSwapHostToLittleInt16(v);
    cmd(AX_CMD_WRITE2, 2, reg, &le);
}

uint16_t AnathemaAXEN::miiRead(uint8_t reg) {
    uint16_t v = 0;
    cmd(AX_CMD_PHY_READ, reg, AX_PHY_ADDR, &v);
    return OSSwapLittleToHostInt16(v);
}

void AnathemaAXEN::miiWrite(uint8_t reg, uint16_t v) {
    uint16_t le = OSSwapHostToLittleInt16(v);
    cmd(AX_CMD_PHY_WRITE, reg, AX_PHY_ADDR, &le);
}

/* axen_ax88179_init */
bool AnathemaAXEN::chipInit() {
    (void)read1(AX_REG_UNK05);
    (void)read1(AX_REG_GENERAL_STATUS);    /* axen reads the UA1/UA2 revision here and never uses it */

    /* power the PHY down and up */
    write2(AX_REG_PHYPWR, 0);
    write2(AX_REG_PHYPWR, AX_PHYPWR_PHY_RUN);
    nap(200);

    write1(AX_REG_CLOCK, AX_CLOCK_ACS | AX_CLOCK_BCS);
    nap(100);
    write1(AX_REG_MONITOR, AX_MONITOR_OFF);

    /* auto-detach, if the EEPROM allows it */
    uint16_t flags = 0;
    cmd(AX_CMD_EEPROM_READ2, 2, AX_EEPROM_FLAGS, &flags);
    flags = OSSwapLittleToHostInt16(flags);
    if (flags != 0xffff && !(flags & 0x0100)) {
        write1(AX_REG_CLOCK, 0);
        write1(AX_REG_CLOCK, AX_CLOCK_ULR);
        nap(100);
        const uint16_t ctl = AX_PHYPWR_PHY_RUN | AX_PHYPWR_AUTODETACH;     /* what was written above, not read back */
        write2(AX_REG_PHYPWR, ctl);
        nap(200);
        if (!card.pause) LOG("auto detach enabled (0x%04x)", ctl);
    }

    /* bulk-in aggregation: control, timer, buffer size, inter-frame gap, per USB speed */
    uint8_t q[5];
    uint8_t uplink = read1(AX_REG_UPLINK);
    switch (uplink) {
    case AX_UPLINK_FS: q[0] = 0x07; q[1] = 0xcc; q[2] = 0x4c; q[3] = 8 - 1;  q[4] = 0x08; break;
    case AX_UPLINK_HS: q[0] = 0x07; q[1] = 0x02; q[2] = 0xa0; q[3] = 16 - 1; q[4] = 0xff; break;
    case AX_UPLINK_SS: q[0] = 0x07; q[1] = 0x4f; q[2] = 0x00; q[3] = 24 - 1; q[4] = 0xff; break;
    default:
        if (!cut && !said) LOG("unknown USB uplink 0x%02x", uplink);
        said = true;
        return false;
    }
    rxBufSize = (q[3] + 1) * 1024;
    cmd(AX_CMD_WRITE5, 5, AX_REG_RX_QCTRL, q);

    cmd(AX_CMD_WRITE6, 6, AX_REG_NODE_ID, macAddr.bytes);

    /* pause watermarks */
    write1(AX_REG_PAUSE_LOW, 0x34);
    write1(AX_REG_PAUSE_HIGH, 0x52);

    write1(AX_REG_RX_COE, AX_COE_IPV4 | AX_COE_TCPV4 | AX_COE_UDPV4 | AX_COE_TCPV6 | AX_COE_UDPV6);
    write1(AX_REG_TX_COE, AX_COE_IPV4 | AX_COE_TCPV4 | AX_COE_UDPV4 | AX_COE_TCPV6 | AX_COE_UDPV6);

    write2(AX_REG_RX_CTL, AX_RXCTL_IP_ALIGN | AX_RXCTL_DROP_CRCERR | AX_RXCTL_BCAST_AUTO |
           AX_RXCTL_PHYS_MCAST | AX_RXCTL_ALLMULTI | AX_RXCTL_START);

    write1(AX_REG_MONITOR, AX_MONITOR_PME_TYPE | AX_MONITOR_PME_POL | AX_MONITOR_MAGIC);
    (void)read1(AX_REG_MONITOR);

    write2(AX_REG_MEDIUM, AX_MEDIUM_GIGA | AX_MEDIUM_FDX | AX_MEDIUM_ONE | AX_MEDIUM_RXFLOW | AX_MEDIUM_TXFLOW |
           AX_MEDIUM_RX_EN);
    nap(100);
    (void)read2(AX_REG_MEDIUM);

    /* axen's PHY fix-up: page 5, register 12 cleared, register 1 bit 7 set, back to page 0 */
    miiWrite(MII_PAGE_SELECT, 0x0005);
    miiWrite(0x0c, 0x0000);
    uint16_t fix = miiRead(MII_BMSR);
    if (!cut && fix != 0xffff) miiWrite(MII_BMSR, fix | 0x0080);
    miiWrite(MII_PAGE_SELECT, 0x0000);

    return !cut;
}

/* big-endian CRC-32 of a MAC address, as the multicast hash wants it */
static uint32_t crc32Be(const uint8_t *p, int len) {
    uint32_t crc = 0xffffffff;
    for (int i = 0; i < len; i++)
        for (int b = 0; b < 8; b++) {
            uint32_t carry = ((crc >> 31) & 1) ^ ((p[i] >> b) & 1);
            crc <<= 1;
            if (carry) crc ^= 0x04c11db7;
        }
    return crc;
}

/* axen_iff: broadcast always, multicast always (axen keeps ALLMULTI on and programs the hash besides) */
void AnathemaAXEN::setRxFilter() {
    /* all of it from here, nothing read back: one odd answer must not switch the receiver off */
    uint16_t rxmode = AX_RXCTL_IP_ALIGN | AX_RXCTL_DROP_CRCERR | AX_RXCTL_BCAST_AUTO | AX_RXCTL_START |
                      AX_RXCTL_BCAST | AX_RXCTL_ALLMULTI | AX_RXCTL_PHYS_MCAST;
    if (promisc) rxmode |= AX_RXCTL_PROMISC;
    uint8_t hash[8];
    if (promisc || allMulti) memset(hash, 0xff, sizeof(hash));
    else memcpy(hash, mcastHash, sizeof(hash));
    cmd(AX_CMD_WRITE8, 8, AX_REG_MCAST_HASH, hash);
    write2(AX_REG_RX_CTL, rxmode);
}

/* axen_miibus_statchg */
void AnathemaAXEN::setMedium(uint32_t speed, bool full) {
    uint16_t val = AX_MEDIUM_RX_EN | AX_MEDIUM_ONE | AX_MEDIUM_RXFLOW | AX_MEDIUM_TXFLOW;
    if (full) val |= AX_MEDIUM_FDX;
    if (speed == 1000) val |= AX_MEDIUM_GIGA | AX_MEDIUM_125MHZ;
    else if (speed == 100) val |= AX_MEDIUM_100;
    write2(AX_REG_MEDIUM, val);
}

/* clause-22 autonegotiation with what selectMedium() allows (stands in for OpenBSD's mii_mediachg) */
void AnathemaAXEN::setupPhy() {
    miiWrite(MII_ANAR, advertise | ANAR_PAUSE | ANAR_ASM_PAUSE | ANAR_CSMA);
    miiWrite(MII_GTCR, advertise1000);
    miiWrite(MII_BMCR, BMCR_AUTOEN | BMCR_STARTNEG);
}

void AnathemaAXEN::checkLink() {
    (void)miiRead(MII_BMSR);    /* link status is latched low: the second read is current */
    uint16_t bmsr = miiRead(MII_BMSR), sr = miiRead(MII_PHYSR);
    bool same = linkUp && (bmsr & BMSR_LINK) && sr == srSeen;
    for (int i = 0; !same; i++) {       /* one odd answer is no news: a change counts once it reads the same twice */
        uint16_t b = miiRead(MII_BMSR), p = miiRead(MII_PHYSR);
        same = b == bmsr && p == sr;
        bmsr = b;
        sr = p;
        if (cut || (i == 5 && !same)) return;
    }
    if (cut || bmsr == 0xffff) return;      /* no PHY says that */
    bool up = (bmsr & BMSR_LINK) && (sr & PHYSR_LINK);
    uint32_t speed = (sr & PHYSR_SPEED_MASK) == PHYSR_SPEED_1000 ? 1000 :
                     (sr & PHYSR_SPEED_MASK) == PHYSR_SPEED_100 ? 100 : 10;
    bool full = (sr & PHYSR_FDX) != 0;
    if (chip & kAX772D && speed == 1000) up = false;   /* a 100 Mbit/s part */
    if (up == linkUp && (!up || (speed == linkSpeed && full == linkFull))) return;
    linkUp = up;
    linkSpeed = speed;
    linkFull = full;
    srSeen = sr;

    if (!up) {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
        return;
    }
    setMedium(speed, full);
    const IONetworkMedium *m = speed == 1000 ? medium1000 :
                               speed == 100 ? (full ? medium100f : medium100h) : (full ? medium10f : medium10h);
    setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, m, (uint64_t)speed * 1000000);
    LOG("link up, %u Mbit/s %s duplex", speed, full ? "full" : "half");
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- transfers */

bool AnathemaAXEN::allocSlot(UsbSlot &s, size_t bytes, IOUSBHostCompletionAction action) {
    s.owner = this;
    s.md = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut, bytes, 64);
    if (!s.md) return false;
    s.va = (uint8_t *)s.md->getBytesNoCopy();
    s.done.owner = this;
    s.done.action = action;
    s.done.parameter = &s;
    s.next = NULL;
    s.armed = 0;
    return true;
}

void AnathemaAXEN::freeSlot(UsbSlot &s) {
    OSSafeReleaseNULL(s.md);
    s.va = NULL;
}

void AnathemaAXEN::armRx(UsbSlot *s) {
    /* the completion and the tick both re-arm: only one of them may own the buffer */
    if (!running || gone || haltIn || !__sync_bool_compare_and_swap(&s->armed, 0, 1)) return;
    nRxArm++;
    IOReturn r = pipeIn->io(s->md, rxBufSize, &s->done, 0);
    if (r != kIOReturnSuccess) {
        nRxFail++;
        if (r != kIOReturnNoMemory && r != kIOReturnAborted) haltIn = true;     /* the tick clears it and tries again */
        __sync_lock_release(&s->armed);
    }
}

void AnathemaAXEN::armIntr() {
    if (!running || gone || haltIntr || !pipeIntr || !__sync_bool_compare_and_swap(&intr.armed, 0, 1)) return;
    IOReturn r = pipeIntr->io(intr.md, 16, &intr.done, 0);
    if (r == kIOReturnSuccess) return;
    if (r != kIOReturnNoMemory && r != kIOReturnAborted) haltIntr = true;
    __sync_lock_release(&intr.armed);
}

void AnathemaAXEN::abortPipes() {
    aborted = true;
    /* no forClient: transfers from io() are not filed under our client, so naming it aborts nothing */
    if (pipeIn) pipeIn->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeIntr) pipeIntr->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeOut) pipeOut->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
}

/* false: not one good frame. axen_rxeof's walk over one aggregated transfer, with every offset checked against the transfer */
bool AnathemaAXEN::parseRx(const uint8_t *buf, uint32_t len) {
    uint32_t packets = 0, bytes = 0, errors = 0;
    if (len < 4) { errors++; goto out; }
    {
        uint32_t trailer = OSReadLittleInt32(buf, len - 4);
        uint32_t hdrOff = trailer >> 16, count = trailer & 0xffff;
        if (count == 0 || count > kMaxPacked || hdrOff > len - 4 || count * 4 > len - 4 - hdrOff) {
            errors++;
            goto out;
        }
        /* each frame starts with the 2-byte pseudo header; the AX88179 also leaves its 4-byte FCS on */
        uint32_t pad = 2 + ((chip & (kAX179A | kAX772D)) ? 0 : 4);
        uint32_t pos = 0;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t h = OSReadLittleInt32(buf, hdrOff + 4 * i);
            uint32_t plen = AX_RXHDR_LEN(h);
            if (plen == 0) continue;    /* the AX88179A's filler headers */
            if (pos + plen > hdrOff || buf[pos] != 0xee || buf[pos + 1] != 0xee) {
                errors += count - i;
                break;
            }
            uint32_t flen = plen > pad ? plen - pad : 0;
            if ((h & (AX_RXHDR_CRC_ERR | AX_RXHDR_DROP_ERR)) || flen < 14 || flen > kMaxFrame) {
                errors++;
            } else if (mbuf_t m = allocatePacket(flen)) {
                const uint8_t *f = buf + pos + 2;
                if (mbuf_copyback(m, 0, flen, f, MBUF_DONTWAIT) == 0) {
                    /* trusted for IPv4 only, where the flags mean what IOKit expects */
                    if (AX_RXHDR_L3_TYPE(h) == AX_L3_IPV4 && f[12] == 0x08 && f[13] == 0x00) {
                        UInt32 checked = kChecksumIP, good = (h & AX_RXHDR_L3CSUM_ERR) ? 0 : kChecksumIP;
                        uint32_t l4 = AX_RXHDR_L4_TYPE(h);
                        if (l4 == AX_L4_TCP || l4 == AX_L4_UDP) {
                            UInt32 kind = l4 == AX_L4_TCP ? kChecksumTCP : kChecksumUDP;
                            checked |= kind;
                            if (!(h & AX_RXHDR_L4CSUM_ERR)) good |= kind;
                        }
                        setChecksumResult(m, kChecksumFamilyTCPIP, checked, good);
                    }
                    netif->inputPacket(m, flen, IONetworkInterface::kInputOptionQueuePacket);
                    packets++;
                    bytes += flen;
                } else {
                    freePacket(m);
                    errors++;
                }
            } else {
                errors++;
            }
            pos += (plen + 7) & ~7u;
        }
    }
out:
    if (packets) netif->flushInputQueue();
    if (stats) {
        stats->inputPackets += packets;
        stats->inputErrors += errors;
    }
    /* IONetworkingFamily on 27 no longer feeds the BSD counters (netstat) itself */
    if (packets || errors) ifnet_stat_increment_in(netif->getIfnet(), packets, bytes, errors);
    return packets != 0;
}

void AnathemaAXEN::rxDone(void *owner, void *param, IOReturn status, uint32_t bytes) {
    AnathemaAXEN *me = (AnathemaAXEN *)owner;
    UsbSlot *s = (UsbSlot *)param;
    if (status == kIOReturnSuccess) me->nRxDone++; else me->nRxFail++;
    if (status == kIOReturnSuccess && me->running) me->emptyRx = me->parseRx(s->va, bytes) ? 0 : me->emptyRx + 1;
    else if (status != kIOReturnSuccess && status != kIOReturnAborted) me->haltIn = true;  /* an endpoint halts at any error */
    __sync_lock_release(&s->armed);    /* the buffer is ours again only after parsing */
    if (!me->running) return;
    if (status == kIOReturnSuccess) {
        me->haltsIn = 0;
        /* a device that sends nothing useful as fast as it can may not have a processor for itself */
        if (me->emptyRx < kMaxEmpty) me->armRx(s);
    } else if (status != kIOReturnAborted) {
        if (me->stats) me->stats->inputErrors++;
        if (!me->haltsIn) me->timer->setTimeoutMS(20);  /* the first one is cleared at once, the next ones by the tick */
    }
}

void AnathemaAXEN::txDone(void *owner, void *param, IOReturn status, uint32_t) {
    AnathemaAXEN *me = (AnathemaAXEN *)owner;
    UsbSlot *s = (UsbSlot *)param;
    if (status == kIOReturnSuccess) me->nTxDone++; else me->nTxFail++;
    if (status == kIOReturnSuccess) {
        me->haltsOut = 0;
    } else if (status != kIOReturnAborted) {
        if (me->stats) me->stats->outputErrors++;
        if (status == kIOReturnTimeout) me->txStuck = true;     /* five seconds for one frame */
        me->haltOut = true;
        if (me->running && !me->haltsOut) me->timer->setTimeoutMS(20);
    }
    IOSimpleLockLock(me->txLock);
    s->next = me->txFree;
    me->txFree = s;
    bool kick = me->txStalled;
    me->txStalled = false;
    IOSimpleLockUnlock(me->txLock);
    if (kick && me->running) me->queue->service(IOBasicOutputQueue::kServiceAsync);
}

void AnathemaAXEN::intrDone(void *owner, void *, IOReturn status, uint32_t bytes) {
    AnathemaAXEN *me = (AnathemaAXEN *)owner;
    bool link = (OSReadLittleInt32(me->intr.va, 0) & AX_INTR_LINK) != 0;
    __sync_lock_release(&me->intr.armed);   /* from here on the tick may arm it: the buffer is not ours any more */
    if (status == kIOReturnSuccess) me->nIntrDone++; else me->nIntrFail++;
    if (status != kIOReturnSuccess && status != kIOReturnAborted) me->haltIntr = true;
    if (!me->running) return;
    if (status == kIOReturnSuccess) {
        if (bytes >= 8) {
            if (link != me->linkHint) {
                me->linkHint = link;
                me->linkAsk = true;
                me->timer->setTimeoutMS(20);    /* checkLink needs control requests: our work loop */
            }
        }
        if (++me->burstIntr < 200) me->armIntr();   /* else the tick does */
    }
}

/* ---- trouble: everything here runs on our work loop */

/* A halted pipe, the chip's end and the controller's. macOS refuses CLEAR_FEATURE(ENDPOINT_HALT) from a driver
 * (kIOReturnNotPermitted): only clearStall(true) may send it, and that one waits five seconds for a chip that is
 * silent. So a question of ours, with our own short time-out, goes first. */
bool AnathemaAXEN::unhalt(IOUSBHostPipe *pipe, uint8_t address) {
    (void)read2(AX_REG_RX_CTL);
    if (cut) return false;
    uint64_t t = mach_absolute_time();
    IOReturn r = pipe->clearStall(true);    /* gives every pending transfer back, too */
    spent(t);
    nUnhalt++;
    haltErr = r;
    /* the chip itself refuses the request (QEMU's adapter always does): our side can still start over. If the endpoint
     * is halted after all, the next transfer says so and kMaxHalts counts it */
    if (r == kUSBHostReturnPipeStalled) r = pipe->clearStall(false);
    if (r == kIOReturnSuccess) return true;
    if (r != kUSBHostReturnPipeStalled) cut = true;
    if (!said && !gone && !asleep) LOG("endpoint 0x%02x stays halted: 0x%x", address, r);
    said = true;
    return false;
}

/* false: this does not help any more */
bool AnathemaAXEN::clearHalts() {
    if (txStuck) return false;
    if (haltIn) {
        if (haltsIn++ >= kMaxHalts) return false;
        if (unhalt(pipeIn, addrIn)) haltIn = false;
    }
    if (haltOut) {
        if (haltsOut++ >= kMaxHalts) return false;
        if (unhalt(pipeOut, addrOut)) haltOut = false;
    }
    if (haltIntr && pipeIntr && unhalt(pipeIntr, addrIntr)) haltIntr = false;
    return true;
}

/* axen_init, about 0.8 s. false: the chip is not usable, or does not answer */
bool AnathemaAXEN::up() {
    uint8_t mac[8];
    begin(2000);
    nUp++;
    upStep = 1;
    if (cmd(AX_CMD_READ6, 6, AX_REG_NODE_ID, mac) != kIOReturnSuccess) return false;   /* is anybody there? */
    upStep = 2;
    if (!chipInit()) return false;
    upStep = 3;
    write1(AX_REG_UNK28, 0x01);
    /* A pipe whose transfers were aborted can take new ones and never complete any (seen in macOS after 20 s of NAKs):
     * clear them all, which starts the data toggle over at both ends */
    if (aborted) haltIn = haltOut = haltIntr = true;
    if (haltIn && unhalt(pipeIn, addrIn)) haltIn = false;
    if (haltOut && unhalt(pipeOut, addrOut)) haltOut = false;
    if (haltIntr && pipeIntr && unhalt(pipeIntr, addrIntr)) haltIntr = false;
    setRxFilter();
    upStep = haltIn || haltOut ? 4 : 5;
    if (cut || haltIn || haltOut || !receiverOn(read2(AX_REG_RX_CTL)) || cut) return false;
    upStep = 0;
    aborted = rxOdd = false;
    deaf = haltsIn = haltsOut = emptyRx = burstIntr = 0;
    txStuck = linkHint = false;
    running = true;
    for (UsbSlot &s : rx) armRx(&s);
    armIntr();
    setupPhy();
    return true;
}

void AnathemaAXEN::halt() {
    running = false;
    abortPipes();       /* every transmit buffer is back after this */
    txStalled = false;
    if (linkUp) LOG("link down");
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid);
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);   /* outputPacket drops what waits */
}

/* anaFailed(), but asked again every 8 s at the latest, not 64: an adapter that is pulled out is gone by itself, and one
 * that is silent costs half a second each time. After a long silence the first question can still fail (seen in macOS) */
bool AnathemaAXEN::failed() {
    bool say = anaFailed(&card);
    if (card.pause > 8) card.pause = card.next = 8;
    return say;
}

void AnathemaAXEN::fault(const char *why) {
    if (!card.pause) LOG("%s: chip set up again", why);
    said = true;
    bool now = anaTrouble(&card);
    halt();
    if (now) up();      /* if it fails, second() tries again */
}

void AnathemaAXEN::second() {
    if (!running) {
        if (anaAgain(&card) && !up() && failed()) LOG("the chip cannot be set up, trying again now and then");
        return;
    }
    anaFine(&card);
    if (!card.pause) said = false;
    begin(700);
    checkLink();
    uint16_t rx = read2(AX_REG_RX_CTL);
    if (cut) {
        if (++deaf >= 3) fault("the chip does not answer");
        return;
    }
    deaf = 0;
    bool odd = !receiverOn(rx);
    if (odd && rxOdd) { fault("the chip lost its settings"); return; }
    rxOdd = odd;
}

/* once a second, and right away when a pipe halts or the interrupt endpoint reports a change */
void AnathemaAXEN::tick(IOTimerEventSource *src) {
    if (!enabled || gone || asleep) return;
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time() - lastSecond, &ns);
    bool full = ns >= 900000000ull;
    if (running && (haltIn || haltOut || haltIntr || txStuck)) {
        begin(700);
        if (!clearHalts()) fault(txStuck ? "sending stands still" : "transfers fail");
    }
    if (full) {
        lastSecond = mach_absolute_time();
        linkAsk = false;
        emptyRx = burstIntr = 0;
        second();
        nSeconds++;
        publishCounters();
    } else if (linkAsk) {
        linkAsk = false;
        begin(500);
        if (running) checkLink();
    }
    for (UsbSlot &s : rx) armRx(&s);
    armIntr();
    src->setTimeoutMS(1000);
}

void AnathemaAXEN::publishCounters() {
    const struct { const char *k; uint32_t v; } c[] = {
        {"rx armed", nRxArm}, {"rx done", nRxDone}, {"rx failed", nRxFail}, {"tx done", nTxDone},
        {"tx failed", nTxFail}, {"intr done", nIntrDone}, {"intr failed", nIntrFail},
        {"seconds", nSeconds}, {"runs", running}, {"off", (uint32_t)(gone | asleep << 1)}, {"pause", (uint32_t)card.pause}, {"starts", nUp}, {"start stopped at", upStep},
        {"halted", (uint32_t)(haltIn | haltOut << 1 | haltIntr << 2)}, {"halts cleared", nUnhalt}, {"last halt answer", haltErr}, {"last request error", reqErr},
    };
    OSDictionary *d = OSDictionary::withCapacity(16);
    if (!d) return;
    for (auto &e : c) {
        OSNumber *n = OSNumber::withNumber(e.v, 32);
        if (n) { d->setObject(e.k, n); n->release(); }
    }
    setProperty("AXEN Counters", d);
    d->release();
}

/* called by the gated output queue, so on our work loop */
UInt32 AnathemaAXEN::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!running || !linkUp || len < 14 || len > kMaxFrame) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    IOSimpleLockLock(txLock);
    UsbSlot *s = txFree;
    if (s) txFree = s->next;
    else txStalled = true;
    IOSimpleLockUnlock(txLock);
    if (!s) return kIOReturnOutputStall;

    /* axen_encap: 8-byte header (length, no segmentation), the frame, and a filler header if the transfer would
     * end on a packet boundary */
    OSWriteLittleInt32(s->va, 0, (uint32_t)len);
    OSWriteLittleInt32(s->va, 4, 0);
    if (mbuf_copydata(m, 0, len, s->va + 8) != 0) {
        freePacket(m);
        IOSimpleLockLock(txLock);
        s->next = txFree;
        txFree = s;
        IOSimpleLockUnlock(txLock);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    freePacket(m);
    uint32_t total = 8 + (uint32_t)len;
    if (outMaxPacket && total % outMaxPacket == 0) {
        OSWriteLittleInt32(s->va, total, 0);
        OSWriteLittleInt32(s->va, total + 4, AX_TXHDR_PAD);
        total += 8;
    }
    IOReturn r = pipeOut->io(s->md, total, &s->done, kTxTimeoutMs);
    if (r != kIOReturnSuccess) {
        IOSimpleLockLock(txLock);
        s->next = txFree;
        txFree = s;
        IOSimpleLockUnlock(txLock);
        if (stats) stats->outputErrors++;
        if (r != kIOReturnNoMemory && r != kIOReturnAborted && !haltOut) {
            haltOut = true;
            if (!haltsOut) timer->setTimeoutMS(20);
        }
        return kIOReturnOutputDropped;
    }
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* ---- IOKit glue */

bool AnathemaAXEN::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaAXEN::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaAXEN::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

bool AnathemaAXEN::start(IOService *provider) {
    if (anxOff("axen")) return false;
    intf = OSDynamicCast(IOUSBHostInterface, provider);
    if (!intf) return false;
    intf->retain();     /* released in free() */
    IOUSBHostDevice *dev = intf->getDevice();
    const StandardUSB::DeviceDescriptor *dd = dev ? dev->getDeviceDescriptor() : NULL;
    bcdDevice = dd ? OSSwapLittleToHostInt16(dd->bcdDevice) : 0;
    /* axen_attach: the bcdDevice tells the variants apart */
    chip = bcdDevice == 0x200 ? kAX179A : bcdDevice == 0x300 ? kAX772D : kAX179;
    model = chip == kAX179A ? "AX88179A" : chip == kAX772D ? "AX88772D" : "AX88179";
    if (dd && OSSwapLittleToHostInt16(dd->idProduct) == 0x178a) model = "AX88178A";
    advertise = ANAR_10 | ANAR_10_FD | ANAR_TX | ANAR_TX_FD;
    advertise1000 = (chip & kAX772D) ? 0 : GTCR_ADV_1000TFDX;
    allMulti = true;
    card.alive = &never;

    txLock = IOSimpleLockAlloc();
    if (!txLock) return false;
    if (!super::start(provider)) return false;     /* creates the work loop and output queue */
    if (!intf->open(this)) { LOG("cannot open the USB interface"); goto fail; }
    intfOpen = true;

    {
        const StandardUSB::ConfigurationDescriptor *cd = intf->getConfigurationDescriptor();
        const StandardUSB::InterfaceDescriptor *id = intf->getInterfaceDescriptor();
        const StandardUSB::EndpointDescriptor *ed = NULL;
        while (cd && id && (ed = StandardUSB::getNextEndpointDescriptor(cd, id, (const StandardUSB::Descriptor *)ed))) {
            uint8_t type = ed->bmAttributes & 3, in = ed->bEndpointAddress & 0x80;
            if (type == 2 && in) addrIn = ed->bEndpointAddress;
            else if (type == 2 && !in) { addrOut = ed->bEndpointAddress; outMaxPacket = OSSwapLittleToHostInt16(ed->wMaxPacketSize) & 0x7ff; }
            else if (type == 3 && in) addrIntr = ed->bEndpointAddress;
        }
        if (!addrIn || !addrOut) { LOG("bulk endpoints missing"); goto fail; }
        pipeIn = intf->copyPipe(addrIn);
        pipeOut = intf->copyPipe(addrOut);
        pipeIntr = addrIntr ? intf->copyPipe(addrIntr) : NULL;
        if (!pipeIn || !pipeOut) { LOG("cannot open the bulk pipes"); goto fail; }
    }

    for (UsbSlot &s : rx)
        if (!allocSlot(s, kRxBufMax, rxDone)) { LOG("cannot allocate receive buffers"); goto fail; }
    for (UsbSlot &s : tx) {
        if (!allocSlot(s, kTxBufSize, txDone)) { LOG("cannot allocate transmit buffers"); goto fail; }
        s.next = txFree;
        txFree = &s;
    }
    if (!allocSlot(intr, 64, intrDone)) goto fail;

    /* the station address the chip loaded from its EEPROM or eFuse */
    for (int i = 0;; i++) {
        uint8_t mac[8] = {};
        begin(600);
        bool ok = cmd(AX_CMD_READ6, 6, AX_REG_NODE_ID, mac) == kIOReturnSuccess;
        if (ok && !(mac[0] & 1) && (mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5])) { memcpy(macAddr.bytes, mac, 6); break; }
        if (i == 2) { LOG("cannot read the MAC address"); goto fail; }
        IOSleep(100);
    }
    {
        /* the rest of axen_attach's chip init waits for enable(), which does all of it */
        uint8_t uplink = read1(AX_REG_UPLINK);
        rxBufSize = uplink == AX_UPLINK_SS ? 24 * 1024 : uplink == AX_UPLINK_HS ? 16 * 1024 : 8 * 1024;
        said = false;
    }

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaAXEN::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    {
        media = OSDictionary::withCapacity(6);
        if (!media) goto fail;
        struct { const IONetworkMedium **slot; IOMediumType type; uint64_t speed; } list[] = {
            {&mediumAuto, kIOMediumEthernetAuto, 0},
            {&medium10h, kIOMediumEthernet10BaseT | kIOMediumOptionHalfDuplex, 10000000},
            {&medium10f, kIOMediumEthernet10BaseT | kIOMediumOptionFullDuplex, 10000000},
            {&medium100h, kIOMediumEthernet100BaseTX | kIOMediumOptionHalfDuplex, 100000000},
            {&medium100f, kIOMediumEthernet100BaseTX | kIOMediumOptionFullDuplex, 100000000},
            {&medium1000, kIOMediumEthernet1000BaseT | kIOMediumOptionFullDuplex, 1000000000},
        };
        for (auto &e : list) {
            if (e.slot == &medium1000 && chip & kAX772D) continue;   /* a 100 Mbit/s part: this choice would leave it without a link */
            IONetworkMedium *m = IONetworkMedium::medium(e.type, e.speed);
            if (!m) goto fail;
            IONetworkMedium::addMedium(media, m);
            *e.slot = m;    /* the dictionary holds the reference */
            m->release();
        }
        if (!publishMediumDictionary(media)) { LOG("cannot publish the media"); goto fail; }
        setSelectedMedium(mediumAuto);
        setCurrentMedium(mediumAuto);
    }

    queue = getOutputQueue();
    if (!queue) { LOG("cannot create the output queue"); goto fail; }
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("%s (bcdDevice %04x) at %s, MAC %02x:%02x:%02x:%02x:%02x:%02x", model, bcdDevice,
        rxBufSize == 24 * 1024 ? "SuperSpeed" : rxBufSize == 16 * 1024 ? "high speed" : "full speed",
        macAddr.bytes[0], macAddr.bytes[1], macAddr.bytes[2], macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5]);
    return true;

fail:
    stop(provider);
    return false;
}

bool AnathemaAXEN::willTerminate(IOService *provider, IOOptionBits options) {
    /* the device is going away: stop issuing transfers before stop() runs */
    gone = true;
    running = false;
    abortPipes();
    return super::willTerminate(provider, options);
}

void AnathemaAXEN::stop(IOService *provider) {
    /* first no transfer and no timer any more, then the interface they hand frames to */
    gone = true;
    if (enabled)
        workLoop->runAction([](OSObject *o, void *, void *, void *, void *) { return ((AnathemaAXEN *)o)->disable(NULL); }, this);
    running = false;
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); }
    abortPipes();
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    OSSafeReleaseNULL(timer);
    OSSafeReleaseNULL(pipeIn);
    OSSafeReleaseNULL(pipeOut);
    OSSafeReleaseNULL(pipeIntr);
    if (intf && intfOpen) { intf->close(this); intfOpen = false; }
    super::stop(provider);
}

IOReturn AnathemaAXEN::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* The port may lose its power over the sleep. If macOS then takes the device for a new one, all of this starts over;
 * if not, the chip has forgotten its settings: the timer sets it up again. */
IOReturn AnathemaAXEN::setPowerState(unsigned long state, IOService *) {
    bool was = asleep;
    asleep = state == 0;        /* ends a series of requests that holds the gate right now */
    if (was == asleep || !workLoop) return IOPMAckImplied;
    workLoop->runAction([](OSObject *o, void *, void *, void *, void *) -> IOReturn {
        AnathemaAXEN *me = (AnathemaAXEN *)o;
        if (me->asleep) {
            if (me->enabled) LOG("going to sleep with the interface still enabled");
            me->halt();
        } else if (me->enabled && !me->gone) {
            bzero(&me->card, sizeof(me->card));
            me->card.alive = &me->never;
            me->said = false;
            me->timer->setTimeoutMS(100);
        }
        return kIOReturnSuccess;
    }, this);
    return IOPMAckImplied;
}

void AnathemaAXEN::free() {
    for (UsbSlot &s : rx) freeSlot(s);
    for (UsbSlot &s : tx) freeSlot(s);
    freeSlot(intr);
    if (txLock) { IOSimpleLockFree(txLock); txLock = NULL; }
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(intf);
    super::free();
}

bool AnathemaAXEN::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaAXEN::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    if (gone) return kIOReturnNoDevice;
    enabled = true;
    linkUp = false;
    queue->setCapacity(1024);
    queue->start();
    setLinkStatus(kIONetworkLinkValid);
    /* a chip that does not answer now may do so later: the interface is up either way */
    if (!asleep && !up() && failed()) LOG("the chip cannot be set up, trying again now and then");
    lastSecond = mach_absolute_time();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

/* axen_stop */
IOReturn AnathemaAXEN::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    enabled = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    bool was = running;
    halt();
    begin(600);
    if (was) {
        write2(AX_REG_MEDIUM, AX_MEDIUM_ONE);
        write2(AX_REG_RX_CTL, AX_RXCTL_STOP);
    }
    return kIOReturnSuccess;
}

/* no tag offload, but frames with a VLAN tag (4 bytes more) pass whole: without this macOS gives a VLAN on this card 1496 bytes */
UInt32 AnathemaAXEN::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan;
}

IOReturn AnathemaAXEN::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setHardwareAddress(const IOEthernetAddress *addr) {
    macAddr = *addr;
    begin(500);
    if (running) cmd(AX_CMD_WRITE6, 6, AX_REG_NODE_ID, macAddr.bytes);    /* else up() writes it */
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setPromiscuousMode(bool active) {
    promisc = active;
    begin(500);
    if (running) setRxFilter();
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setMulticastMode(bool active) {
    allMulti = active;
    begin(500);
    if (running) setRxFilter();
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    bzero(mcastHash, sizeof(mcastHash));
    for (UInt32 i = 0; i < count; i++) {
        uint32_t h = crc32Be(addrs[i].bytes, 6) >> 26;
        mcastHash[h / 8] |= 1 << (h % 8);
    }
    begin(500);
    if (running) setRxFilter();
    return kIOReturnSuccess;
}

/* the chip checks IPv4, TCP and UDP checksums on receive and fills them in on transmit (TX_COE) */
IOReturn AnathemaAXEN::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = kChecksumIP | kChecksumTCP | kChecksumUDP;
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::selectMedium(const IONetworkMedium *medium) {
    if (!medium) medium = mediumAuto;
    if (medium == mediumAuto) {
        advertise = ANAR_10 | ANAR_10_FD | ANAR_TX | ANAR_TX_FD;
        advertise1000 = (chip & kAX772D) ? 0 : GTCR_ADV_1000TFDX;
    } else {    /* a fixed choice is still negotiated, with only that mode offered */
        advertise = medium == medium10h ? ANAR_10 : medium == medium10f ? ANAR_10_FD :
                    medium == medium100h ? ANAR_TX : medium == medium100f ? ANAR_TX_FD : 0;
        advertise1000 = medium == medium1000 ? GTCR_ADV_1000TFDX : 0;
    }
    setSelectedMedium(medium);
    begin(500);
    if (running) setupPhy();
    return kIOReturnSuccess;
}

const OSString *AnathemaAXEN::newVendorString() const { return OSString::withCString("ASIX"); }
const OSString *AnathemaAXEN::newModelString() const { return OSString::withCString(model ? model : "AX88179"); }
