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
 *  - disable()/willTerminate() clear `enabled` first, then abort the pipes synchronously; completions check
 *    `enabled` and do not re-arm.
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

#define LOG(fmt, ...) IOLog("AnathemaAXEN: " fmt "\n", ##__VA_ARGS__)

enum {
    kNumRx = 4,             /* bulk-in transfers kept in flight */
    kNumTx = 32,            /* bulk-out transfers, one frame each */
    kRxBufMax = 24 * 1024,  /* the SuperSpeed aggregation buffer; the chip is told size - 1 KiB */
    kTxBufSize = 2048,
    kMaxFrame = 1518,       /* 1514 + a VLAN tag */
    kMaxPacked = 200,       /* axen's sanity limit on frames per transfer */
    kCtrlTimeoutMs = 1000,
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
    uint32_t rxErrors;          /* rate-limits the bulk-in error log, decays in tick() */
    uint32_t ctrlErrors;        /* rate-limits the control-request error log */
    /* transfer counters, published as the "AXEN Counters" property once a second for ioreg */
    volatile uint32_t nRxArm, nRxDone, nRxFail, nTxDone, nTxFail, nIntrDone, nIntrFail;
    void publishCounters();

    IOEthernetAddress macAddr;
    uint8_t mcastHash[8];
    uint16_t advertise, advertise1000;
    volatile bool enabled;
    bool promisc, allMulti;
    bool linkUp;
    uint32_t linkSpeed;
    bool linkFull;

    /* chip access (ported from axen_cmd and friends) */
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

    bool allocSlot(UsbSlot &s, size_t bytes, IOUSBHostCompletionAction action);
    void freeSlot(UsbSlot &s);
    void armRx(UsbSlot *s);
    void armIntr();
    void abortPipes();
    void parseRx(const uint8_t *buf, uint32_t len);

    static void rxDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void txDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void intrDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    void tick(IOTimerEventSource *src);
};

OSDefineMetaClassAndStructors(AnathemaAXEN, IOEthernetController)
#define super IOEthernetController

/* ---- chip access */

IOReturn AnathemaAXEN::cmd(uint16_t c, uint16_t index, uint16_t val, void *buf) {
    StandardUSB::DeviceRequest req;
    req.bmRequestType = (AX_CMD_OUT(c) ? kDeviceRequestDirectionOut : kDeviceRequestDirectionIn) |
                        kDeviceRequestTypeVendor | kDeviceRequestRecipientDevice;
    req.bRequest = AX_CMD_REQ(c);
    req.wValue = val;
    req.wIndex = index;
    req.wLength = AX_CMD_LEN(c);
    uint32_t done = 0;
    IOReturn r = intf->deviceRequest(req, buf, done, kCtrlTimeoutMs);
    if (r != kIOReturnSuccess && ctrlErrors++ < 20)
        LOG("vendor request 0x%04x index 0x%x value 0x%x failed: 0x%x", c, index, val, r);
    return r;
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
    IOSleep(200);

    write1(AX_REG_CLOCK, AX_CLOCK_ACS | AX_CLOCK_BCS);
    IOSleep(100);
    write1(AX_REG_MONITOR, AX_MONITOR_OFF);

    /* auto-detach, if the EEPROM allows it */
    uint16_t flags = 0;
    cmd(AX_CMD_EEPROM_READ2, 2, AX_EEPROM_FLAGS, &flags);
    flags = OSSwapLittleToHostInt16(flags);
    if (flags != 0xffff && !(flags & 0x0100)) {
        write1(AX_REG_CLOCK, 0);
        write1(AX_REG_CLOCK, AX_CLOCK_ULR);
        IOSleep(100);
        uint16_t ctl = read2(AX_REG_PHYPWR) | AX_PHYPWR_AUTODETACH;
        write2(AX_REG_PHYPWR, ctl);
        IOSleep(200);
        LOG("auto detach enabled (0x%04x)", ctl);
    }

    /* bulk-in aggregation: control, timer, buffer size, inter-frame gap, per USB speed */
    uint8_t q[5];
    uint8_t uplink = read1(AX_REG_UPLINK);
    switch (uplink) {
    case AX_UPLINK_FS: q[0] = 0x07; q[1] = 0xcc; q[2] = 0x4c; q[3] = 8 - 1;  q[4] = 0x08; break;
    case AX_UPLINK_HS: q[0] = 0x07; q[1] = 0x02; q[2] = 0xa0; q[3] = 16 - 1; q[4] = 0xff; break;
    case AX_UPLINK_SS: q[0] = 0x07; q[1] = 0x4f; q[2] = 0x00; q[3] = 24 - 1; q[4] = 0xff; break;
    default:
        LOG("unknown USB uplink 0x%02x", uplink);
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
    IOSleep(100);
    (void)read2(AX_REG_MEDIUM);

    /* axen's PHY fix-up: page 5, register 12 cleared, register 1 bit 7 set, back to page 0 */
    miiWrite(MII_PAGE_SELECT, 0x0005);
    miiWrite(0x0c, 0x0000);
    miiWrite(MII_BMSR, miiRead(MII_BMSR) | 0x0080);
    miiWrite(MII_PAGE_SELECT, 0x0000);

    return true;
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
    uint16_t rxmode = read2(AX_REG_RX_CTL);
    rxmode &= ~(AX_RXCTL_ALLMULTI | AX_RXCTL_PHYS_MCAST | AX_RXCTL_PROMISC);
    rxmode |= AX_RXCTL_BCAST | AX_RXCTL_ALLMULTI | AX_RXCTL_PHYS_MCAST;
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
    uint16_t bmsr = miiRead(MII_BMSR);
    uint16_t sr = miiRead(MII_PHYSR);
    bool up = (bmsr & BMSR_LINK) && (sr & PHYSR_LINK);
    uint32_t speed = (sr & PHYSR_SPEED_MASK) == PHYSR_SPEED_1000 ? 1000 :
                     (sr & PHYSR_SPEED_MASK) == PHYSR_SPEED_100 ? 100 : 10;
    bool full = (sr & PHYSR_FDX) != 0;
    if (chip & kAX772D && speed == 1000) up = false;   /* a 100 Mbit/s part */
    if (up == linkUp && (!up || (speed == linkSpeed && full == linkFull))) return;
    linkUp = up;
    linkSpeed = speed;
    linkFull = full;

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
    if (!enabled || !__sync_bool_compare_and_swap(&s->armed, 0, 1)) return;
    nRxArm++;
    IOReturn r = pipeIn->io(s->md, rxBufSize, &s->done, 0);
    if (r != kIOReturnSuccess) {
        __sync_lock_release(&s->armed);    /* the tick tries again */
        if (rxErrors++ < 20) LOG("bulk-in io failed: 0x%x", r);
    }
}

void AnathemaAXEN::armIntr() {
    if (!enabled || !pipeIntr || !__sync_bool_compare_and_swap(&intr.armed, 0, 1)) return;
    if (pipeIntr->io(intr.md, 16, &intr.done, 0) != kIOReturnSuccess) __sync_lock_release(&intr.armed);
}

void AnathemaAXEN::abortPipes() {
    /* no forClient: transfers from io() are not filed under our client, so naming it aborts nothing */
    if (pipeIn) pipeIn->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeIntr) pipeIntr->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeOut) pipeOut->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
}

/* axen_rxeof's walk over one aggregated transfer, with every offset checked against the transfer */
void AnathemaAXEN::parseRx(const uint8_t *buf, uint32_t len) {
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
}

void AnathemaAXEN::rxDone(void *owner, void *param, IOReturn status, uint32_t bytes) {
    AnathemaAXEN *me = (AnathemaAXEN *)owner;
    UsbSlot *s = (UsbSlot *)param;
    if (status == kIOReturnSuccess) me->nRxDone++; else me->nRxFail++;
    if (status == kIOReturnSuccess && me->enabled) me->parseRx(s->va, bytes);
    __sync_lock_release(&s->armed);    /* the buffer is ours again only after parsing */
    if (!me->enabled) return;
    if (status == kIOReturnSuccess) {
        me->armRx(s);
    } else if (status != kIOReturnAborted) {
        /* leave it to the tick, so a dead device cannot spin us */
        if (me->rxErrors++ < 20) LOG("bulk-in error 0x%x", status);
        if (me->stats) me->stats->inputErrors++;
    }
}

void AnathemaAXEN::txDone(void *owner, void *param, IOReturn status, uint32_t) {
    AnathemaAXEN *me = (AnathemaAXEN *)owner;
    UsbSlot *s = (UsbSlot *)param;
    if (status == kIOReturnSuccess) me->nTxDone++; else me->nTxFail++;
    if (status != kIOReturnSuccess && status != kIOReturnAborted && me->stats) me->stats->outputErrors++;
    IOSimpleLockLock(me->txLock);
    s->next = me->txFree;
    me->txFree = s;
    bool kick = me->txStalled;
    me->txStalled = false;
    IOSimpleLockUnlock(me->txLock);
    if (kick && me->enabled) me->queue->service(IOBasicOutputQueue::kServiceAsync);
}

void AnathemaAXEN::intrDone(void *owner, void *, IOReturn status, uint32_t bytes) {
    AnathemaAXEN *me = (AnathemaAXEN *)owner;
    __sync_lock_release(&me->intr.armed);
    if (status == kIOReturnSuccess) me->nIntrDone++; else me->nIntrFail++;
    if (!me->enabled) return;
    if (status == kIOReturnSuccess) {
        if (bytes >= 8) {
            bool link = (OSReadLittleInt32(me->intr.va, 0) & AX_INTR_LINK) != 0;
            if (link != me->linkHint) {
                me->linkHint = link;
                me->timer->setTimeoutMS(1);     /* checkLink needs control requests: our work loop */
            }
        }
        me->armIntr();
    }
}

/* runs on our work loop: once a second, and right away when the interrupt endpoint reports a change */
void AnathemaAXEN::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    checkLink();
    for (UsbSlot &s : rx) armRx(&s);
    armIntr();
    if (rxErrors) rxErrors--;
    publishCounters();
    src->setTimeoutMS(1000);
}

void AnathemaAXEN::publishCounters() {
    const struct { const char *k; uint32_t v; } c[] = {
        {"rx armed", nRxArm}, {"rx done", nRxDone}, {"rx failed", nRxFail}, {"tx done", nTxDone},
        {"tx failed", nTxFail}, {"intr done", nIntrDone}, {"intr failed", nIntrFail},
    };
    OSDictionary *d = OSDictionary::withCapacity(8);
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
    if (!enabled || !linkUp || len < 14 || len > kMaxFrame) {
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

    txLock = IOSimpleLockAlloc();
    if (!txLock) return false;
    if (!super::start(provider)) return false;     /* creates the work loop and output queue */
    if (!intf->open(this)) { LOG("cannot open the USB interface"); goto fail; }
    intfOpen = true;

    {
        const StandardUSB::ConfigurationDescriptor *cd = intf->getConfigurationDescriptor();
        const StandardUSB::InterfaceDescriptor *id = intf->getInterfaceDescriptor();
        const StandardUSB::EndpointDescriptor *ed = NULL;
        uint8_t addrIn = 0, addrOut = 0, addrIntr = 0;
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
    if (cmd(AX_CMD_READ6, 6, AX_REG_NODE_ID, macAddr.bytes) != kIOReturnSuccess) { LOG("cannot read the MAC address"); goto fail; }
    if (!chipInit()) goto fail;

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
    enabled = false;
    abortPipes();
    return super::willTerminate(provider, options);
}

void AnathemaAXEN::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    enabled = false;
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    abortPipes();
    OSSafeReleaseNULL(pipeIn);
    OSSafeReleaseNULL(pipeOut);
    OSSafeReleaseNULL(pipeIntr);
    if (intf && intfOpen) { intf->close(this); intfOpen = false; }
    super::stop(provider);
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

/* axen_init */
IOReturn AnathemaAXEN::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    if (!chipInit()) return kIOReturnIOError;
    write1(AX_REG_UNK28, 0x01);
    setRxFilter();
    write2(AX_REG_RX_CTL, read2(AX_REG_RX_CTL) | AX_RXCTL_START);

    linkUp = false;
    linkHint = false;
    rxErrors = 0;
    enabled = true;
    for (UsbSlot &s : rx) armRx(&s);
    armIntr();
    setupPhy();
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    setLinkStatus(kIONetworkLinkValid);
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
    abortPipes();
    write2(AX_REG_MEDIUM, read2(AX_REG_MEDIUM) & ~AX_MEDIUM_RX_EN);
    write2(AX_REG_RX_CTL, AX_RXCTL_STOP);
    linkUp = false;
    txStalled = false;
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setHardwareAddress(const IOEthernetAddress *addr) {
    macAddr = *addr;
    cmd(AX_CMD_WRITE6, 6, AX_REG_NODE_ID, macAddr.bytes);
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setPromiscuousMode(bool active) {
    promisc = active;
    setRxFilter();
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setMulticastMode(bool active) {
    allMulti = active;
    setRxFilter();
    return kIOReturnSuccess;
}

IOReturn AnathemaAXEN::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    bzero(mcastHash, sizeof(mcastHash));
    for (UInt32 i = 0; i < count; i++) {
        uint32_t h = crc32Be(addrs[i].bytes, 6) >> 26;
        mcastHash[h / 8] |= 1 << (h % 8);
    }
    setRxFilter();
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
    if (enabled) setupPhy();
    return kIOReturnSuccess;
}

const OSString *AnathemaAXEN::newVendorString() const { return OSString::withCString("ASIX"); }
const OSString *AnathemaAXEN::newModelString() const { return OSString::withCString(model ? model : "AX88179"); }
