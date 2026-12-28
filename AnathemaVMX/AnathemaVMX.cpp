/* AnathemaVMX: a macOS driver for VMware's paravirtual network card vmxnet3 (15ad:07b0), ported from FreeBSD's vmx(4).
 * if_vmxreg.h is FreeBSD's, unchanged; this file is the IOKit side, written after FreeBSD's if_vmx.c, whose attach, shared
 * area, init, stop, ring, completion, filter, event and link routines it follows (their names are in the comments). The
 * IOKit structure follows AnathemaIX and AnathemaEM.
 *
 * FreeBSD sys/dev/vmware/vmxnet3/if_vmx.c, tree be7ed462ef97 (2026-12-23)
 *
 * Copyright (c) 2013 Tsubai Masanari
 * Copyright (c) 2013 Bryan Venteicher <bryanv@FreeBSD.org>
 * Copyright (c) 2018 Patrick Kelsey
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
 *
 * $OpenBSD: src/sys/dev/pci/if_vmx.c,v 1.11 2013/06/22 00:28:10 uebayasi Exp $
 *
 * Differences from FreeBSD:
 * - one transmit and one receive queue on one interrupt (FreeBSD: a pair and a vector per CPU, with RSS)
 * - frames are copied through preallocated buffers instead of mapping mbufs for DMA: a transmitted frame of any length
 *   lies in as many 4 KB buffers, one per descriptor, as it needs; a received one in a 2 KB buffer and as many 4 KB ones
 * - the pseudo header sum for segmentation is made here (macOS puts the length in, the device wants it without)
 * - LRO goes off by itself while the interface is in a bridge (promiscuous) or the system forwards packets: merged frames
 *   can't be sent on. FreeBSD leaves that to the administrator.
 * - no VLAN tag offload (tagged frames pass as they are), no netmap
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/pci/IOPCIDevice.h>
#include "../shared/pci_quiet.h"
#include "../shared/tx_watch.h"
#include "../shared/net_card.h"
#include "../shared/irq_storm.h"
#include "../shared/pci_again.h"
#include "../shared/pci_back.h"
#include "../shared/pci_keep.h"
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <sys/kpi_mbuf.h>
#include <net/kpi_interface.h>
#include <net/ethernet.h>

#ifndef __packed
#define __packed __attribute__((__packed__))   /* FreeBSD's name for it */
#endif
extern "C" {
#include "if_vmxreg.h"
#include "../shared/anx_off.h"
int sysctlbyname(const char *name, void *oldp, size_t *oldlenp, void *newp, size_t newlen);
}

#define LOG(fmt, ...) IOLog("AnathemaVMX: " fmt "\n", ##__VA_ARGS__)

enum {
    kNumTx = 512, kNumRx = 512,          /* FreeBSD's defaults; kNumRx for each of the two receive rings */
    kNumRxComp = 2 * kNumRx,
    kTxBuf = 4096, kHeadBuf = 2048, kBodyBuf = 4096,
    kMaxTso = 65535 + 18,                /* the longest frame of macOS: an IP packet and an Ethernet header with a VLAN tag */
    kMaxTxDesc = (kMaxTso + kTxBuf - 1) / kTxBuf,
    kMaxRxSegs = 1 + (kMaxTso + kBodyBuf - 1) / kBodyBuf,
    kMaxMulticast = 32,                  /* VMXNET3_MULTICAST_MAX */
    kFrameOverhead = ETHER_HDR_LEN + ETHER_CRC_LEN,
    kMaxHeader = 1023,                   /* what the descriptor's hlen holds */
};

/* where things are in the shared block */
enum { kQueueShared = 1024, kMcastTable = 2048, kDriverData = 3072, kSharedSize = 8192 };
static_assert(sizeof(struct vmxnet3_driver_shared) <= kQueueShared, "driver_shared");
static_assert(sizeof(struct vmxnet3_txq_shared) == 256 && sizeof(struct vmxnet3_rxq_shared) == 256, "queue shared");
static_assert(sizeof(struct vmxnet3_txdesc) == 16 && sizeof(struct vmxnet3_rxdesc) == 16, "descriptors");
static_assert(sizeof(struct vmxnet3_txcompdesc) == 16 && sizeof(struct vmxnet3_rxcompdesc) == 16, "completions");

/* The rings are ordinary memory shared with the host: x86 keeps loads in order among themselves and stores too, also before a
 * write to a register, so only the compiler has to be told. */
static inline void ringBarrier() { __asm__ volatile("" ::: "memory"); }

/* a physically contiguous, device-visible block */
struct DmaBlock {
    IOBufferMemoryDescriptor *md;
    IODMACommand *cmd;
    uint8_t *va;
    uint64_t pa;
};

/* n buffers of one size in contiguous pieces of 256 KB: a loaded system has no 2 MB in one piece */
struct BufPool {
    enum { kPiece = 256 * 1024, kMaxPieces = 8 };
    DmaBlock piece[kMaxPieces];
    uint32_t size;
    uint8_t *va(uint32_t i) const { uint32_t n = kPiece / size; return piece[i / n].va + (i % n) * size; }
    uint64_t pa(uint32_t i) const { uint32_t n = kPiece / size; return piece[i / n].pa + (i % n) * size; }
};
static_assert(kNumTx * kTxBuf <= BufPool::kMaxPieces * BufPool::kPiece && kNumRx * kBodyBuf <= BufPool::kMaxPieces * BufPool::kPiece, "pool");

struct RxRing {
    struct vmxnet3_rxdesc *d;
    uint32_t fill, gen;       /* the next descriptor to give back, and the generation it gets */
};

struct Offload { uint32_t mode, hlen, pos; };

class AnathemaVMX : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaVMX)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override {     // the card is gone: IOKit calls stop() only once nobody holds the device open any more
        if (provider == pci && provider->isOpen(this)) provider->close(this);
        return IOEthernetController::didTerminate(provider, options, defer);
    }
    void detach(IOService *provider) override {     // unloaded by hand: the next load must find the card (shared/pci_again.h)
        IOEthernetController::detach(provider);
        anaPCIAgain(this, provider);
    }
    void free() override;

    bool createWorkLoop() override;
    IOWorkLoop *getWorkLoop() const override;
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *netif) override;
    UInt32 getFeatures() const override;

    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
    IOReturn setPowerState(unsigned long state, IOService *policyMaker) override;
    void systemWillShutdown(IOOptionBits specifier) override {
        anaNetShutdown(this, workLoop, specifier);
        IOEthernetController::systemWillShutdown(specifier);
    }
    UInt32 outputPacket(mbuf_t m, void *param) override;

    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setHardwareAddress(const IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) override;
    IOReturn getMaxPacketSize(UInt32 *maxSize) const override;
    IOReturn setMaxPacketSize(UInt32 maxSize) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

private:
    IOPCIDevice *pci;
    IOMemoryMap *map0, *map1;
    volatile void *bar0, *bar1;

    IOWorkLoop *workLoop;
    IOFilterInterruptEventSource *irq;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *mediumAuto, *medium10G;

    DmaBlock shared, txRing, txCompRing, rxRing0, rxRing1, rxCompRing;
    BufPool txBuf, headBuf, bodyBuf;
    struct vmxnet3_driver_shared *ds;
    struct vmxnet3_txq_shared *ts;
    struct vmxnet3_rxq_shared *rs;

    struct vmxnet3_txdesc *tx;
    struct vmxnet3_txcompdesc *txc;
    uint32_t txProd, txCons, txGen, txcNext, txcGen, txDone;
    AnaTxWatch txWatch;
    AnaHole hole;
    uint32_t rxDone, rxSeen;        /* receive reports taken since the start, and how many at the last tick */
    uint64_t rxTook, rxTookThen;    /* frames the device had for us by its own count: now, and when the last report came */
    bool rxSettled;

    RxRing rx[2];
    struct vmxnet3_rxcompdesc *rxc;
    uint32_t rxcNext, rxcGen;
    /* the frame being received: its pieces so far */
    struct { uint16_t idx, len; uint8_t ring; } seg[kMaxRxSegs];
    uint32_t segs, segBytes;
    int rxUsed[2];       /* per ring: the last descriptor this frame used, else -1 */
    bool rxDropping;
    uint32_t rxLost[3], rxLostSaid;   /* marked bad or broken off, too long, no memory; and the sum when it was last logged */

    uint8_t mac[ETHER_ADDR_LEN];
    uint32_t mcCount, mtu;
    uint8_t groups[kMaxMulticast][ETHER_ADDR_LEN];   /* the page the device reads is cleared at each start */
    bool enabled;        /* the interface is up */
    bool running;        /* and the device took our rings */
    bool promisc, allMulti, asleep, linkUp, linkKnown;
    bool noTso, noLro, forwarding, lro;
    bool legacy, activeMask, needReset, saidOdd;
    bool versions;       /* the device was told which versions we speak; it forgets that when it loses its power */
    bool counts;         /* it has written its counters for us before, see askCounters() */
    uint32_t silent;     /* seconds in a row it did not */
    AnaCard card;        /* is it there, when to try again */
    AnaStorm storm;
    bool irqOff;             /* interrupts without end: ours is off, see rest() */
    uint16_t msiControl;
    uint32_t polls;          /* looks at the rings meanwhile */
    AnaPCIBack back;         /* its configuration space, for when it comes back without */
    const char *intrName;

    uint32_t rd1(uint32_t r) { return OSReadLittleInt32(bar1, r); }
    void wr1(uint32_t r, uint32_t v) { OSWriteLittleInt32(bar1, r, v); }
    void wr0(uint32_t r, uint32_t v) { OSWriteLittleInt32(bar0, r, v); }
    void writeCmd(uint32_t cmd) { ringBarrier(); wr1(VMXNET3_BAR1_CMD, cmd); }
    uint32_t readCmd(uint32_t cmd) { writeCmd(cmd); return rd1(VMXNET3_BAR1_CMD); }

    bool allocDma(DmaBlock &b, size_t bytes);
    void freeDma(DmaBlock &b);
    AnaKeep keep;                 /* the card didn't confirm its end: rings and buffers stay */
    bool allocPool(BufPool &p, uint32_t count, uint32_t size);
    void freePool(BufPool &p);
    bool setupInterrupts(IOService *provider);

    bool pickVersion();
    void initShared();
    void loadShared();
    void initRings();
    void refill(int ring, uint32_t upto);
    void frameDone(bool *moved);
    void setAddress();
    void setFilter(bool address);
    bool wantLro() const { return !noLro && !promisc && !forwarding; }
    bool isForwarding();
    void updateLink();
    void askCounters();
    bool counted();
    bool passedBy();
    bool takesUs();
    bool hwInit();
    void hwStop();
    void maskIntr();
    void unmaskIntr();
    void irqOn(bool on);
    void rest();
    void events();

    uint32_t txFree() const { return (txCons + kNumTx - txProd - 1) % kNumTx; }
    bool offload(uint8_t *frame, size_t len, UInt32 demand, bool tso, uint32_t mss, Offload &o);
    void txeof();
    bool rxeof();
    void deliver(const struct vmxnet3_rxcompdesc &last, uint32_t &queued, uint32_t &bytes, uint32_t &errs);
    mbuf_t assemble();
    bool filter(IOFilterInterruptEventSource *src);
    void interrupt(IOInterruptEventSource *src, int count);
    void tick(IOTimerEventSource *src);
};

#define super IOEthernetController
OSDefineMetaClassAndStructors(AnathemaVMX, IOEthernetController)

/* ---- DMA memory */

bool AnathemaVMX::allocDma(DmaBlock &b, size_t bytes) {
    /* page aligned (the rings need 512 bytes), never less than two pages: 27.3 ignores the mask for one */
    if (bytes < 2 * PAGE_SIZE) bytes = 2 * PAGE_SIZE;
    b.md = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task,
        kIODirectionInOut | kIOMemoryPhysicallyContiguous, bytes, 0x00000000FFFFF000ULL);
    if (!b.md || b.md->prepare() != kIOReturnSuccess) return false;
    b.cmd = IODMACommand::withSpecification(kIODMACommandOutputHost64, 64, 0, IODMACommand::kMapped, 0, 1);
    if (!b.cmd || b.cmd->setMemoryDescriptor(b.md) != kIOReturnSuccess) return false;
    UInt64 offset = 0;
    IODMACommand::Segment64 seg64;
    UInt32 n = 1;
    if (b.cmd->gen64IOVMSegments(&offset, &seg64, &n) != kIOReturnSuccess || n != 1 || seg64.fLength < bytes) return false;
    b.va = (uint8_t *)b.md->getBytesNoCopy();
    b.pa = seg64.fIOVMAddr;
    bzero(b.va, bytes);
    return true;
}

void AnathemaVMX::freeDma(DmaBlock &b) {
    if (anaKept(&keep, b.cmd, b.md)) { b.cmd = NULL; b.md = NULL; }
    if (b.cmd) { b.cmd->clearMemoryDescriptor(); b.cmd->release(); b.cmd = NULL; }
    if (b.md) { b.md->complete(); b.md->release(); b.md = NULL; }
    b.va = NULL;
}

bool AnathemaVMX::allocPool(BufPool &p, uint32_t count, uint32_t size) {
    p.size = size;
    uint32_t pieces = (count * size + BufPool::kPiece - 1) / BufPool::kPiece;
    if (pieces > BufPool::kMaxPieces) return false;
    for (uint32_t i = 0; i < pieces; i++)
        if (!allocDma(p.piece[i], BufPool::kPiece)) return false;
    return true;
}

void AnathemaVMX::freePool(BufPool &p) {
    for (DmaBlock &b : p.piece) freeDma(b);
}

/* ---- the device, after FreeBSD */

/* the version check of vmxnet3_attach_pre: revision 1 and UPT version 1 are what this driver speaks */
bool AnathemaVMX::pickVersion() {
    uint32_t version = rd1(VMXNET3_BAR1_VRRS);
    if (version == 0xFFFFFFFF || !(version & 1)) {
        if (!card.pause) LOG("unsupported device versions 0x%x", version);
        return false;
    }
    wr1(VMXNET3_BAR1_VRRS, 1);
    version = rd1(VMXNET3_BAR1_UVRS);
    if (!(version & 1)) {
        if (!card.pause) LOG("unsupported UPT versions 0x%x", version);
        return false;
    }
    wr1(VMXNET3_BAR1_UVRS, 1);
    return versions = true;
}

/* vmxnet3_init_shared_data */
void AnathemaVMX::initShared() {
    bzero(shared.va, kSharedSize);
    ds->magic = VMXNET3_REV1_MAGIC;
    ds->version = 0x00010000;   /* VMXNET3_DRIVER_VERSION */
    ds->guest = VMXNET3_GOS_FREEBSD | VMXNET3_GOS_64BIT;
    ds->vmxnet3_revision = 1;
    ds->upt_version = 1;
    ds->driver_data = shared.pa + kDriverData;
    ds->driver_data_len = 64;
    ds->queue_shared = shared.pa + kQueueShared;
    ds->queue_shared_len = sizeof(*ts) + sizeof(*rs);
    ds->nrxsg_max = kMaxRxSegs;
    ds->ntxqueue = 1;
    ds->nrxqueue = 1;

    /* one interrupt for everything: some versions of the device refuse an index beyond the number configured */
    ds->automask = !activeMask;
    ds->nintr = 1;
    ds->evintr = 0;
    ds->ictrl = VMXNET3_ICTRL_DISABLE_ALL;
    ds->modlevel[0] = UPT1_IMOD_ADAPTIVE;

    ds->mcast_table = shared.pa + kMcastTable;

    ts->cmd_ring = txRing.pa;
    ts->cmd_ring_len = kNumTx;
    ts->comp_ring = txCompRing.pa;
    ts->comp_ring_len = kNumTx;
    ts->driver_data = shared.pa + kDriverData;
    ts->driver_data_len = 64;
    ts->intr_idx = 0;

    rs->cmd_ring[0] = rxRing0.pa;
    rs->cmd_ring[1] = rxRing1.pa;
    rs->cmd_ring_len[0] = rs->cmd_ring_len[1] = kNumRx;
    rs->comp_ring = rxCompRing.pa;
    rs->comp_ring_len = kNumRxComp;
    rs->driver_data = shared.pa + kDriverData;
    rs->driver_data_len = 64;
    rs->intr_idx = 0;
}

/* vmxnet3_reinit_shared_data: what can change between two starts, then where all of it is */
void AnathemaVMX::loadShared() {
    lro = wantLro();
    ds->mtu = mtu;
    ds->upt_features = UPT1_F_CSUM | (lro ? UPT1_F_LRO : 0);
    ds->ictrl |= VMXNET3_ICTRL_DISABLE_ALL;
    ds->event = 0;
    ringBarrier();
    wr1(VMXNET3_BAR1_DSL, (uint32_t)shared.pa);
    wr1(VMXNET3_BAR1_DSH, (uint32_t)(shared.pa >> 32));
}

/* Give descriptors back, up to but not including upto. Ones the device passed over only need the new generation, and as
 * every descriptor keeps its own buffer, the used ones need nothing else either. */
void AnathemaVMX::refill(int ring, uint32_t upto) {
    RxRing &r = rx[ring];
    while (r.fill != upto) {
        r.d[r.fill].gen = r.gen;
        if (++r.fill == kNumRx) { r.fill = 0; r.gen ^= 1; }
    }
}

/* the frame is copied or dropped: its descriptors go back */
void AnathemaVMX::frameDone(bool *moved) {
    for (int q = 0; q < 2; q++) {
        if (rxUsed[q] < 0) continue;
        refill(q, (uint32_t)rxUsed[q]);
        rxUsed[q] = -1;
        moved[q] = true;
    }
    segs = segBytes = 0;
    rxDropping = false;
}

/* vmxnet3_txinit and vmxnet3_rxinit */
void AnathemaVMX::initRings() {
    bzero(tx, kNumTx * sizeof(*tx));
    bzero(txc, kNumTx * sizeof(*txc));
    bzero(rx[0].d, kNumRx * sizeof(struct vmxnet3_rxdesc));
    bzero(rx[1].d, kNumRx * sizeof(struct vmxnet3_rxdesc));
    bzero(rxc, kNumRxComp * sizeof(*rxc));
    txProd = txCons = txcNext = txDone = 0;
    txGen = txcGen = VMXNET3_INIT_GEN;
    rxcNext = 0;
    rxcGen = VMXNET3_INIT_GEN;
    rxDone = 0;
    rxSeen = 0xFFFFFFFF;
    segs = segBytes = 0;
    rxUsed[0] = rxUsed[1] = -1;
    rxDropping = false;
    for (int q = 0; q < 2; q++) {
        for (uint32_t i = 0; i < kNumRx; i++) {
            rx[q].d[i].addr = q ? bodyBuf.pa(i) : headBuf.pa(i);
            rx[q].d[i].len = q ? kBodyBuf : kHeadBuf;
            rx[q].d[i].btype = q ? VMXNET3_BTYPE_BODY : VMXNET3_BTYPE_HEAD;
        }
        rx[q].fill = 0;
        rx[q].gen = VMXNET3_INIT_GEN;
        refill(q, kNumRx - 1);   /* one stays empty: a full ring and an empty one have the same index */
    }
}

/* vmxnet3_set_lladdr */
void AnathemaVMX::setAddress() {
    wr1(VMXNET3_BAR1_MACL, mac[0] | mac[1] << 8 | mac[2] << 16 | (uint32_t)mac[3] << 24);
    wr1(VMXNET3_BAR1_MACH, mac[4] | mac[5] << 8);
}

/* vmxnet3_set_rxfilter */
void AnathemaVMX::setFilter(bool address) {
    uint32_t mode = VMXNET3_RXMODE_UCAST | VMXNET3_RXMODE_BCAST;
    if (promisc) mode |= VMXNET3_RXMODE_PROMISC;
    if (promisc || allMulti) mode |= VMXNET3_RXMODE_ALLMULTI;
    else if (mcCount) mode |= VMXNET3_RXMODE_MCAST;
    memcpy(shared.va + kMcastTable, groups, mcCount * ETHER_ADDR_LEN);
    ds->mcast_tablelen = (promisc || allMulti) ? 0 : (uint16_t)(mcCount * ETHER_ADDR_LEN);
    ds->rxmode = mode;
    writeCmd(VMXNET3_CMD_SET_FILTER);
    writeCmd(VMXNET3_CMD_SET_RXMODE);
    if (address) {
        memset(ds->vlan_filter, 0xff, sizeof(ds->vlan_filter));   /* one bit a VLAN; macOS sorts the tagged frames itself */
        writeCmd(VMXNET3_CMD_VLAN_FILTER);
    }
}

/* vmxnet3_link_status: the device says up or down, FreeBSD calls it 10 gigabit */
void AnathemaVMX::updateLink() {
    uint32_t v = running ? readCmd(VMXNET3_CMD_GET_LINK) : 0;
    bool up = v != 0xFFFFFFFF && (v & 1);
    if (linkKnown && up == linkUp) return;
    linkKnown = true;
    linkUp = up;
    if (up) {
        setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium10G, 10000000000ULL);
        LOG("link up");
        if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);
    } else {
        setLinkStatus(kIONetworkLinkValid);
        LOG("link down");
    }
}

/* vmxnet3_enable_all_intrs and vmxnet3_disable_all_intrs */
void AnathemaVMX::unmaskIntr() {
    ds->ictrl &= ~(uint32_t)VMXNET3_ICTRL_DISABLE_ALL;
    ringBarrier();
    wr0(VMXNET3_BAR0_IMASK(0), 0);
}

void AnathemaVMX::maskIntr() {
    ds->ictrl |= VMXNET3_ICTRL_DISABLE_ALL;
    ringBarrier();
    wr0(VMXNET3_BAR0_IMASK(0), 1);
}

/* Our interrupt: the wired line at IOKit, messages at the device's PCI side. The device is masked first and stays so: with
 * its messages off it would raise its wired line, and QEMU ends the whole VM when they come back on while that is up. */
void AnathemaVMX::irqOn(bool on) {
    if (!irq || on != irqOff) return;
    irqOff = !on;
    if (!on) wr0(VMXNET3_BAR0_IMASK(0), 1);
    if (!legacy) anaPCIMute(pci, !on, &msiControl);
    else if (on) irq->enable();
    else irq->disable();
    if (on) anaStormFrom(&storm);
}

/* Interrupts without end: do without them for a while, tick() looks at the rings. */
void AnathemaVMX::rest() {
    irqOn(false);
    if (!running) return;
    anaRest(&card);
    if (card.lull == 1) LOG("interrupts without end, doing without it for now");
    polls = 0;
    timer->setTimeoutMS(ANA_POLL_MS);
}

/*
 * Does the device still work for us? Its registers can't tell: what we gave it can't be read back, and one that lost its power
 * for a moment, or whose registers never change again, answers like a healthy one. But only a device that knows where our memory
 * is can write its counters there, so it is asked for them once a second, as FreeBSD's vmxnet3_update_admin_status does. The
 * place is filled with ones first. A device that never wrote any is not judged by it.
 */
void AnathemaVMX::askCounters() {
    memset(&ts->stats, 0xff, sizeof(ts->stats));
    writeCmd(VMXNET3_CMD_GET_STATS);
}

bool AnathemaVMX::counted() {
    ringBarrier();
    const uint8_t *p = (const uint8_t *)&ts->stats;
    for (size_t i = 0; i < sizeof(ts->stats); i++)
        if (p[i] != 0xff) return counts = true;
    return false;
}

/* Has the device delivered, or dropped for want of buffers, more since the last report we got? Then a report was lost: every
 * later one lies behind a place that never gets its new generation. Once a second, after the ring was emptied. */
bool AnathemaVMX::passedBy() {
    if (rxDone != rxSeen) {
        rxSeen = rxDone;
        rxSettled = false;
    } else if (!rxSettled) {
        rxSettled = true;
        rxTookThen = rxTook;
    } else {
        return rxTook != rxTookThen;
    }
    return false;
}

/* right after its start, so that no link is announced for nothing */
bool AnathemaVMX::takesUs() {
    askCounters();
    for (int i = 0; !counted(); i++) {
        if (i == 20) return !counts;
        anaWait(&card, 1000);
    }
    return true;
}

/* vmxnet3_stop */
void AnathemaVMX::hwStop() {
    running = false;
    maskIntr();
    writeCmd(VMXNET3_CMD_DISABLE);
    writeCmd(VMXNET3_CMD_RESET);
    (void)rd1(VMXNET3_BAR1_CMD);
    anaPCIQuiet(pci);
}

/* vmxnet3_init. If the device does not take it (gone, no power, not awake yet) tick() tries again, less and less often. */
bool AnathemaVMX::hwInit() {
    needReset = false;
    if (!anaBegin(&card, 1000) || (!versions && !pickVersion())) {
        running = versions = false;
        updateLink();
        if (anaFailed(&card)) LOG("the device does not answer, trying again now and then");
        return false;
    }
    hwStop();
    initShared();   /* the device can write there: what it broke would stay broken */
    initRings();
    setAddress();
    loadShared();
    anaPCIMaster(pci, true);   /* the device was reset and has our addresses */
    uint32_t err = readCmd(VMXNET3_CMD_ENABLE);
    if (err) {
        if (anaFailed(&card)) LOG("the device refuses our settings (0x%x), trying again now and then", err);
        hwStop();
        versions = false;
        updateLink();
        return false;
    }
    if (!takesUs()) {
        if (anaFailed(&card)) LOG("the device does not take our settings, trying again now and then");
        hwStop();
        versions = false;
        updateLink();
        return false;
    }
    running = true;
    silent = 0;
    askCounters();
    wr0(VMXNET3_BAR0_RXH1(0), 0);
    wr0(VMXNET3_BAR0_RXH2(0), 0);
    ringBarrier();
    wr0(VMXNET3_BAR0_RXH1(0), rx[0].fill);
    wr0(VMXNET3_BAR0_RXH2(0), rx[1].fill);
    setAddress();   /* QEMU takes the address of the machine again at ENABLE */
    setFilter(true);
    updateLink();
    irqOn(true);
    unmaskIntr();
    return true;
}

/* vmxnet3_event_intr */
void AnathemaVMX::events() {
    uint32_t ev = *(volatile uint32_t *)(shared.va + offsetof(struct vmxnet3_driver_shared, event));
    if (!ev) return;
    wr1(VMXNET3_BAR1_EVENT, ev);
    if (ev & VMXNET3_EVENT_LINK) updateLink();
    if (ev & (VMXNET3_EVENT_TQERROR | VMXNET3_EVENT_RQERROR)) {
        writeCmd(VMXNET3_CMD_GET_STATUS);
        (void)rd1(VMXNET3_BAR1_CMD);
        ringBarrier();
        if (needReset) return;
        needReset = true;    /* by the timer, so once a second at most, and less and less often if that brings nothing */
        if (anaFailed(&card)) LOG("queue error event 0x%x, transmit 0x%x, receive 0x%x: the device is set up again", ev,
            ts->stopped ? ts->error : 0, rs->stopped ? rs->error : 0);
    }
}

/* ---- data path */

static uint32_t addWords(uint32_t sum, const uint8_t *p, size_t len) {
    for (size_t i = 0; i + 1 < len; i += 2) sum += *(const uint16_t *)(p + i);
    return sum;
}

static uint16_t fold(uint32_t sum) {
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)sum;
}

/* What the first descriptor says about checksum and segmentation (the end of vmxnet3_isc_txd_encap). frame: the first buffer,
 * which holds all headers. macOS left the pseudo header sum in the checksum field; for segmentation the device wants
 * it without the length (iflib_parse_header does the same). false: this frame can't be sent as asked. */
bool AnathemaVMX::offload(uint8_t *frame, size_t len, UInt32 demand, bool tso, uint32_t mss, Offload &o) {
    size_t have = len < kTxBuf ? len : (size_t)kTxBuf, l3 = ETHER_HDR_LEN, l4;
    uint16_t type = (uint16_t)(frame[12] << 8 | frame[13]);
    if (type == 0x8100 && have >= ETHER_HDR_LEN + 4) {
        l3 += 4;
        type = (uint16_t)(frame[16] << 8 | frame[17]);
    }
    const uint8_t *ip = frame + l3, *addrs;
    size_t addrBytes;
    uint8_t proto;
    if (type == 0x0800 && have >= l3 + 20) {
        l4 = l3 + (ip[0] & 0x0f) * 4;
        if (l4 < l3 + 20) return false;
        proto = ip[9];
        addrs = ip + 12; addrBytes = 8;
    } else if (type == 0x86dd && have >= l3 + 40) {
        l4 = l3 + 40;
        proto = ip[6];
        addrs = ip + 8; addrBytes = 32;
        while (proto == 0 || proto == 43 || proto == 60) {   /* hop by hop, routing, destination options */
            if (have < l4 + 8) return false;
            proto = frame[l4];
            l4 += (frame[l4 + 1] + 1) * 8;
        }
    } else {
        return false;
    }
    size_t field, l4hdr;
    if (proto == 6 && have >= l4 + 20) { field = 16; l4hdr = (frame[l4 + 12] >> 4) * 4; if (l4hdr < 20) return false; }
    else if (proto == 17 && have >= l4 + 8 && !tso) { field = 6; l4hdr = 8; }
    else return false;
    if (have < l4 + l4hdr || l4 + l4hdr > kMaxHeader) return false;

    if (tso) {
        /* one segment's worth or less: nothing to cut, only the checksum */
        bool cut = len - l4 - l4hdr > mss;
        uint32_t sum = addWords(0, addrs, addrBytes) + OSSwapHostToBigInt16(6);
        if (!cut) sum += OSSwapHostToBigInt16((uint16_t)(len - l4));
        *(uint16_t *)(frame + l4 + field) = fold(sum);
        if (cut) {
            o.mode = VMXNET3_OM_TSO;
            o.hlen = (uint32_t)(l4 + l4hdr);
            o.pos = mss;
            return true;
        }
    } else if (!(demand & (proto == 6 ? kChecksumTCP | kChecksumTCPIPv6 : kChecksumUDP | kChecksumUDPIPv6))) {
        return false;
    }
    o.mode = VMXNET3_OM_CSUM;
    o.hlen = (uint32_t)l4;
    o.pos = (uint32_t)(l4 + field);
    return true;
}

/* vmxnet3_isc_txd_encap and vmxnet3_isc_txd_flush: called by the gated output queue, so it runs on the work loop */
UInt32 AnathemaVMX::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    mbuf_tso_request_flags_t request = 0;
    u_int32_t mss = 0;
    if (mbuf_get_tso_requested(m, &request, &mss) != 0 || !mss) request = 0;
    bool tso = (request & (MBUF_TSO_IPV4 | MBUF_TSO_IPV6)) != 0;
    if (!running || !linkUp || len < ETHER_HDR_LEN || len > (tso ? (size_t)kMaxTso : (size_t)mtu + ETHER_HDR_LEN + 4)) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    uint32_t need = (uint32_t)((len + kTxBuf - 1) / kTxBuf);
    if (txFree() < need) {
        txeof();
        if (txFree() < need) return kIOReturnOutputStall;
    }

    UInt32 demand = 0;
    getChecksumDemand(m, kChecksumFamilyTCPIP, &demand);
    demand &= kChecksumTCP | kChecksumUDP | kChecksumTCPIPv6 | kChecksumUDPIPv6;
    bool ok = true;
    for (uint32_t i = 0, slot = txProd; i < need && ok; i++, slot = (slot + 1) % kNumTx) {
        size_t off = (size_t)i * kTxBuf, n = len - off < kTxBuf ? len - off : (size_t)kTxBuf;
        ok = mbuf_copydata(m, off, n, txBuf.va(slot)) == 0;
    }
    freePacket(m);
    Offload o = {VMXNET3_OM_NONE, 0, 0};
    if (ok && (tso || demand)) {
        ok = offload(txBuf.va(txProd), len, demand, tso, mss, o);
        if (!ok && !saidOdd) { saidOdd = true; LOG("a frame of %u bytes asks for an offload we can't do (0x%x)", (unsigned)len, demand); }
    }
    if (!ok) {
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }

    struct vmxnet3_txdesc *sop = &tx[txProd];
    uint32_t gen = txGen ^ 1;   /* the first one stays ours until all are written */
    for (uint32_t i = 0; i < need; i++) {
        struct vmxnet3_txdesc d = {};
        size_t left = len - (size_t)i * kTxBuf;
        d.addr = txBuf.pa(txProd);
        d.len = (uint32_t)(left < kTxBuf ? left : (size_t)kTxBuf);
        d.gen = gen;
        if (i == 0) { d.offload_mode = o.mode; d.hlen = o.hlen; d.offload_pos = o.pos; }
        if (i == need - 1) d.eop = d.compreq = 1;
        tx[txProd] = d;
        if (++txProd == kNumTx) { txProd = 0; txGen ^= 1; }
        gen = txGen;
    }
    ringBarrier();
    sop->gen ^= 1;              /* finally, change the ownership */
    ringBarrier();
    wr0(VMXNET3_BAR0_TXH(0), txProd);
    if (stats) stats->outputPackets++;
    return kIOReturnOutputSuccess;
}

/* vmxnet3_isc_txd_credits_update */
void AnathemaVMX::txeof() {
    for (uint32_t n = 0; n < kNumTx; n++) {
        struct vmxnet3_txcompdesc *c = &txc[txcNext];
        ringBarrier();
        if (c->gen != txcGen) break;
        ringBarrier();
        uint32_t last = c->eop_idx;
        /* only what is under way can be done: with another index buffers still being sent would be filled again */
        if (last < kNumTx && (last + kNumTx - txCons) % kNumTx < (txProd + kNumTx - txCons) % kNumTx) txCons = (last + 1) % kNumTx;
        txDone++;
        if (++txcNext == kNumTx) { txcNext = 0; txcGen ^= 1; }
    }
}

/* the pieces in seg[] as one mbuf chain */
mbuf_t AnathemaVMX::assemble() {
    mbuf_t m = NULL;
    if (segs == 1 && segBytes <= kHeadBuf) {
        m = allocatePacket(segBytes);
        if (!m) return NULL;
        const uint8_t *from = seg[0].ring ? bodyBuf.va(seg[0].idx) : headBuf.va(seg[0].idx);
        if (mbuf_copyback(m, 0, segBytes, from, MBUF_DONTWAIT) == 0) return m;
        freePacket(m);
        return NULL;
    }
    unsigned int chunks = 0;
    if (mbuf_allocpacket(MBUF_DONTWAIT, segBytes, &chunks, &m) != 0) return NULL;
    uint32_t s = 0, at = 0, left = segBytes;
    for (mbuf_t n = m; n; n = mbuf_next(n)) {
        uint32_t room = (uint32_t)mbuf_maxlen(n), put = 0;
        uint8_t *to = (uint8_t *)mbuf_data(n);
        while (left && put < room) {
            uint32_t k = seg[s].len - at;
            if (k > room - put) k = room - put;
            const uint8_t *from = seg[s].ring ? bodyBuf.va(seg[s].idx) : headBuf.va(seg[s].idx);
            memcpy(to + put, from + at, k);
            put += k; at += k; left -= k;
            if (at == seg[s].len) { s++; at = 0; }
        }
        mbuf_setlen(n, put);
    }
    if (left) { freePacket(m); return NULL; }
    mbuf_pkthdr_setlen(m, segBytes);
    return m;
}

/* one whole frame (the second half of vmxnet3_isc_rxd_pkt_get): the last completion says whether it is good */
void AnathemaVMX::deliver(const struct vmxnet3_rxcompdesc &last, uint32_t &queued, uint32_t &bytes, uint32_t &errs) {
    if (last.error || segBytes < ETHER_HDR_LEN) { rxLost[0]++; errs++; return; }
    if (rxDropping) { rxLost[1]++; errs++; return; }
    mbuf_t m = assemble();
    if (!m) { rxLost[2]++; errs++; return; }
    if (!last.no_csum) {
        /* only what the device found good: the rest is checked again by the system */
        UInt32 good = 0;
        if (last.ipv4 && last.ipcsum_ok) good |= kChecksumIP;
        if (!last.fragment && last.csum_ok && (last.ipv4 || last.ipv6)) {
            if (last.tcp) good |= last.ipv6 ? kChecksumTCPIPv6 : kChecksumTCP;
            else if (last.udp) good |= last.ipv6 ? kChecksumUDPIPv6 : kChecksumUDP;
        }
        if (good) setChecksumResult(m, kChecksumFamilyTCPIP, good, good);
    }
    netif->inputPacket(m, 0, IONetworkInterface::kInputOptionQueuePacket);
    queued++;
    bytes += segBytes;
}

/* vmxnet3_isc_rxd_available, _pkt_get, _refill and _flush. true: stopped at the limit with frames left */
bool AnathemaVMX::rxeof() {
    uint32_t done = 0, queued = 0, bytes = 0, errs = 0;
    bool moved[2] = {};
    while (done < kNumRxComp) {
        struct vmxnet3_rxcompdesc *c = &rxc[rxcNext];
        ringBarrier();
        if (c->gen != rxcGen) break;
        ringBarrier();
        struct vmxnet3_rxcompdesc d = *c;
        if (++rxcNext == kNumRxComp) { rxcNext = 0; rxcGen ^= 1; }
        done++;
        rxDone++;

        if (d.sop && (segs || rxDropping)) {   /* the last frame never ended */
            rxLost[0]++;
            errs++;
            frameDone(moved);
        }
        if (d.len) {           /* zero: the device had nothing for this one */
            uint8_t ring = d.qid >= 1;
            uint32_t idx = d.rxd_idx, room = ring ? kBodyBuf : kHeadBuf;
            if (idx < kNumRx) rxUsed[ring] = (int)idx;
            if (idx >= kNumRx || segs == kMaxRxSegs || d.len > room || segBytes + d.len > kMaxTso) {
                rxDropping = true;
            } else {
                seg[segs].idx = (uint16_t)idx;
                seg[segs].len = (uint16_t)d.len;
                seg[segs].ring = ring;
                segs++;
                segBytes += d.len;
            }
        }
        if (!d.eop) continue;
        if (segs || rxDropping) deliver(d, queued, bytes, errs);
        frameDone(moved);
    }
    ringBarrier();
    if (moved[0]) wr0(VMXNET3_BAR0_RXH1(0), rx[0].fill);
    if (moved[1]) wr0(VMXNET3_BAR0_RXH2(0), rx[1].fill);
    if (queued) netif->flushInputQueue();
    if (stats) { stats->inputPackets += queued; stats->inputErrors += errs; }
    /* IONetworkingFamily on 27 leaves the BSD input counters at 0 (see AnathemaIGC), so count received frames */
    if (queued || errs) ifnet_stat_increment_in(netif->getIfnet(), queued, bytes, errs);
    return done == kNumRxComp;
}

/* vmxnet3_rxq_intr's and vmxnet3_event_intr's first lines */
bool AnathemaVMX::filter(IOFilterInterruptEventSource *) {
    if (legacy) {
        uint32_t ours = rd1(VMXNET3_BAR1_INTR);
        if (!ours || ours == 0xFFFFFFFF) return false;   /* a shared line, not ours; or the device is gone */
    }
    anaCame(&storm);
    if (activeMask) wr0(VMXNET3_BAR0_IMASK(0), 1);
    return true;
}

void AnathemaVMX::interrupt(IOInterruptEventSource *, int) {
    uint32_t sent = txDone, got = rxDone;
    bool more = false;
    if (running) { txeof(); more = rxeof(); events(); }
    /* only those for nothing count: the device sets its own pace, there is no most for the others */
    if (!irqOff && anaStorm(&storm, more || sent != txDone || got != rxDone, 0)) rest();
    if (!running) return;
    if (queue && txFree() >= kMaxTxDesc) queue->service(IOBasicOutputQueue::kServiceAsync);
    if (more) irq->signalInterrupt();   /* let others have the work loop, the interrupt stays masked */
    else if (!irqOff) wr0(VMXNET3_BAR0_IMASK(0), 0);
}

/* does the system send on what arrives here? */
bool AnathemaVMX::isForwarding() {
    int v4 = 0, v6 = 0;
    size_t n = sizeof(v4);
    if (sysctlbyname("net.inet.ip.forwarding", &v4, &n, NULL, 0) != 0) v4 = 0;
    n = sizeof(v6);
    if (sysctlbyname("net.inet6.ip6.forwarding", &v6, &n, NULL, 0) != 0) v6 = 0;
    return v4 || v6;
}

/* Once a second: the link, what a lost interrupt left behind (the device masks itself with each one, so without this the
 * card would stay silent for ever), and everything that needs the device set up again. */
void AnathemaVMX::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    if (card.rest && ++polls % (1000 / ANA_POLL_MS)) {
        if (running) interrupt(NULL, 0);
        src->setTimeoutMS(ANA_POLL_MS);
        return;
    }
    if (anaRested(&card)) irqOn(true);
    forwarding = isForwarding();
    if (running && !anaAnswers(&card)) {
        if (anaFailed(&card)) LOG("the device does not answer any more");
        running = versions = false;
        updateLink();
    }
    if (running && !needReset) {
        silent = counted() || !counts ? 0 : silent + 1;
        if (silent >= 2) {
            if (anaFailed(&card)) LOG("the device lost its settings, starting it again");
            running = versions = false;
            updateLink();
        } else {
            const struct UPT1_RxStats &d = rs->stats;
            rxTook = d.ucast_packets + d.mcast_packets + d.bcast_packets + d.nobuffer;
            askCounters();
        }
    }
    if (running) {
        interrupt(NULL, 0);
        updateLink();
        if (anaHole(&hole, rxcNext, passedBy())) {
            LOG("receive reports got lost at %u: the device is set up again", rxcNext);
            if (stats) stats->inputErrors++;
            needReset = true;
        }
        if (txWatch.stalled(txCons != txProd, txDone, !linkUp)) {
            LOG("watchdog: nothing sent for %d s, head %u tail %u: the device is set up again", ANA_TX_TIMEOUT, txProd, txCons);
            if (stats) stats->outputErrors++;
            needReset = true;
            versions = false;   /* perhaps it lost its power for a moment */
        }
        uint32_t lost = rxLost[0] + rxLost[1] + rxLost[2];
        if (lost && lost >= 2 * rxLostSaid) {   /* at 1, 2, 4... so that a bad cable doesn't fill the log */
            writeCmd(VMXNET3_CMD_GET_STATS);
            ringBarrier();
            const struct UPT1_RxStats &d = rs->stats;
            LOG("received frames dropped: %u by the device, %u too long, %u for want of memory; its own count: no buffer %llu, damaged %llu, merged %llu",
                rxLost[0], rxLost[1], rxLost[2], d.nobuffer, d.error, d.LRO_packets);
            rxLostSaid = lost;
        }
        if (lro != wantLro()) { LOG("large receive %s", lro ? "off: frames are sent on" : "on again"); needReset = true; }
    }
    /* it was without power: its addresses are written back, and the next try is now */
    if (!asleep && anaPCIBack(&back, pci, kIOPCIConfigBaseAddress1, running && !needReset && !irqOff)) card.next = 0;
    if (running && !needReset) {
        anaFine(&card);
    } else if (anaAgain(&card)) {
        hwInit();
        if (queue && running) queue->service(IOBasicOutputQueue::kServiceAsync);
    }
    src->setTimeoutMS(card.rest ? ANA_POLL_MS : 1000);
}

/* ---- IOKit glue */

bool AnathemaVMX::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaVMX::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaVMX::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

UInt32 AnathemaVMX::getFeatures() const {
    return kIONetworkFeatureSoftwareVlan | kIONetworkFeatureMultiPages | (noTso ? 0 : kIONetworkFeatureTSOIPv4 | kIONetworkFeatureTSOIPv6);
}

/* the device says which kinds it can do and who masks it (VMXNET3_CMD_GET_INTRCFG); MSI-X, else MSI, else the line */
bool AnathemaVMX::setupInterrupts(IOService *provider) {
    uint32_t config = readCmd(VMXNET3_CMD_GET_INTRCFG), kind = config & 3;
    activeMask = ((config >> 2) & 3) == VMXNET3_IMM_ACTIVE;
    int want = 0, index = 0, type = 0;
    if ((kind == VMXNET3_IT_AUTO || kind == VMXNET3_IT_MSIX) &&
        pci->configureInterrupts(kIOInterruptTypePCIMessagedX, 1, 1) == kIOReturnSuccess)
        want = kIOInterruptTypePCIMessagedX;
    else if (kind != VMXNET3_IT_LEGACY && pci->configureInterrupts(kIOInterruptTypePCIMessaged, 1, 1) == kIOReturnSuccess)
        want = kIOInterruptTypePCIMessaged;
    legacy = true;
    intrName = "legacy interrupt";
    for (int i = 0; want && pci->getInterruptType(i, &type) == kIOReturnSuccess; i++) {
        if (!(type & (kIOInterruptTypePCIMessaged | kIOInterruptTypePCIMessagedX))) continue;
        index = i;
        legacy = false;
        intrName = (type & kIOInterruptTypePCIMessagedX) ? "MSI-X" : "MSI";
        break;
    }
    irq = IOFilterInterruptEventSource::filterInterruptEventSource(this,
        OSMemberFunctionCast(IOInterruptEventAction, this, &AnathemaVMX::interrupt),
        OSMemberFunctionCast(IOFilterInterruptAction, this, &AnathemaVMX::filter), provider, index);
    if (!irq || workLoop->addEventSource(irq) != kIOReturnSuccess) return false;
    irq->enable();
    anaPCIQuiet(pci);   /* macOS switched it on for the interrupt; ours comes with our rings */
    return true;
}

/* vmxnet3_attach_pre and _post */
bool AnathemaVMX::start(IOService *provider) {
    if (anxOff("vmx")) return false;
    int v = 1;
    noTso = PE_parse_boot_argn("anvmxtso", &v, sizeof(v)) && v == 0;
    v = 1;
    noLro = PE_parse_boot_argn("anvmxlro", &v, sizeof(v)) && v == 0;
    mtu = 1500;
    pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) return false;
    pci->retain();   /* released in free() */
    if (!super::start(provider)) return false;   /* creates the work loop and output queue */
    if (!pci->open(this)) { LOG("cannot open the PCI device"); goto fail; }

    if (pci->hasPCIPowerManagement(kPCIPMCD3Support)) pci->enablePCIPowerManagement(kPCIPMCSPowerStateD0);
    anaPCIQuiet(pci);   /* on again once the device is reset and has our addresses */
    anaKeepBack(pci);
    pci->setMemoryEnable(true);
    map0 = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress0);
    map1 = pci->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress1);
    if (!map0 || !map1) { LOG("cannot map the registers"); goto fail; }
    bar0 = (volatile void *)map0->getVirtualAddress();
    bar1 = (volatile void *)map1->getVirtualAddress();
    card.alive = (volatile uint32_t *)((volatile uint8_t *)bar1 + VMXNET3_BAR1_VRRS);   /* a bit per version it speaks */
    if (!pickVersion()) goto fail;
    writeCmd(VMXNET3_CMD_DISABLE);
    writeCmd(VMXNET3_CMD_RESET);
    {
        uint32_t lo = readCmd(VMXNET3_CMD_GET_MACL), hi = readCmd(VMXNET3_CMD_GET_MACH);
        for (int i = 0; i < 4; i++) mac[i] = (uint8_t)(lo >> (8 * i));
        for (int i = 0; i < 2; i++) mac[4 + i] = (uint8_t)(hi >> (8 * i));
        if ((mac[0] & 1) || !(mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5])) { LOG("invalid MAC address"); goto fail; }
    }

    if (!allocDma(shared, kSharedSize) || !allocDma(txRing, kNumTx * sizeof(*tx)) || !allocDma(txCompRing, kNumTx * sizeof(*txc)) ||
        !allocDma(rxRing0, kNumRx * sizeof(struct vmxnet3_rxdesc)) || !allocDma(rxRing1, kNumRx * sizeof(struct vmxnet3_rxdesc)) ||
        !allocDma(rxCompRing, kNumRxComp * sizeof(*rxc)) || !allocPool(txBuf, kNumTx, kTxBuf) ||
        !allocPool(headBuf, kNumRx, kHeadBuf) || !allocPool(bodyBuf, kNumRx, kBodyBuf)) {
        LOG("cannot allocate DMA memory");
        goto fail;
    }
    ds = (struct vmxnet3_driver_shared *)shared.va;
    ts = (struct vmxnet3_txq_shared *)(shared.va + kQueueShared);
    rs = (struct vmxnet3_rxq_shared *)(shared.va + kQueueShared + sizeof(*ts));
    tx = (struct vmxnet3_txdesc *)txRing.va;
    txc = (struct vmxnet3_txcompdesc *)txCompRing.va;
    rx[0].d = (struct vmxnet3_rxdesc *)rxRing0.va;
    rx[1].d = (struct vmxnet3_rxdesc *)rxRing1.va;
    rxc = (struct vmxnet3_rxcompdesc *)rxCompRing.va;

    /* our shared area in place of the last owner's, then the interrupt (shared/pci_quiet.h) */
    initShared();
    loadShared();
    if (!setupInterrupts(provider)) { LOG("cannot register the interrupt"); goto fail; }
    ds->automask = !activeMask;
    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaVMX::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) { LOG("cannot create the timer"); goto fail; }

    media = OSDictionary::withCapacity(2);
    if (!media) goto fail;
    {
        IONetworkMedium *a = IONetworkMedium::medium(kIOMediumEthernetAuto, 0);
        IONetworkMedium *t = IONetworkMedium::medium(kIOMediumEthernet10GBaseT | kIOMediumOptionFullDuplex, 10000000000ULL);
        if (a) { IONetworkMedium::addMedium(media, a); mediumAuto = a; a->release(); }   /* the dictionary holds them */
        if (t) { IONetworkMedium::addMedium(media, t); medium10G = t; t->release(); }
    }
    if (!mediumAuto || !medium10G || !publishMediumDictionary(media)) { LOG("cannot publish the media"); goto fail; }
    setSelectedMedium(mediumAuto);
    setCurrentMedium(mediumAuto);

    queue = getOutputQueue();
    if (!queue) { LOG("no output queue"); goto fail; }
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("vmxnet3 (rev %u), MAC %02x:%02x:%02x:%02x:%02x:%02x, %s, %s masks it%s%s", pci->configRead8(kIOPCIConfigRevisionID),
        mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], intrName, activeMask ? "the driver" : "the device",
        noTso ? ", no TSO" : "", noLro ? ", no LRO" : "");
    return true;

fail:
    stop(provider);
    return false;
}

void AnathemaVMX::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    if (bar0 && ds) hwStop();
    enabled = false;
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    irqOn(true);             /* the next driver finds the device's messages as we did */
    if (irq) { irq->disable(); workLoop->removeEventSource(irq); irq->release(); irq = NULL; }
    anaPCIQuiet(pci);
    anaKeepAsk(&keep, pci, shared.md != NULL, "AnathemaVMX");
    if (pci) pci->close(this);
    super::stop(provider);
}

void AnathemaVMX::free() {
    freeDma(shared);
    freeDma(txRing);
    freeDma(txCompRing);
    freeDma(rxRing0);
    freeDma(rxRing1);
    freeDma(rxCompRing);
    freePool(txBuf);
    freePool(headBuf);
    freePool(bodyBuf);
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(map0);
    OSSafeReleaseNULL(map1);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(pci);
    super::free();
}

bool AnathemaVMX::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *data = interface->getParameter(kIONetworkStatsKey);
    if (!data || !(stats = (IONetworkStats *)data->getBuffer())) return false;
    return true;
}

IOReturn AnathemaVMX::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    enabled = true;
    forwarding = isForwarding();
    linkKnown = false;
    hwInit();   /* if the device refuses, the timer tries again */
    queue->setCapacity(1024);
    queue->start();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    enabled = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    hwStop();
    linkUp = linkKnown = false;
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

/*
 * System sleep takes the device's settings. With power states registered the family calls disable() before that and enable()
 * after it, for an interface that is up, and enable() sets everything up again, the versions too.
 */
IOReturn AnathemaVMX::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

IOReturn AnathemaVMX::setPowerState(unsigned long state, IOService *) {
    anaPCIBackForget(&back);
    if (state && asleep) {
        pci->setMemoryEnable(true);
        versions = false;   /* enable() comes next and says them again, or tick() once the device answers */
        LOG("awake");
    } else if (!state && !asleep) {
        LOG("going to sleep%s", enabled ? " with the interface still enabled" : "");
    }
    asleep = state == 0;
    return IOPMAckImplied;
}

IOReturn AnathemaVMX::getHardwareAddress(IOEthernetAddress *addr) {
    memcpy(addr->bytes, mac, ETHER_ADDR_LEN);
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::setHardwareAddress(const IOEthernetAddress *addr) {
    memcpy(mac, addr->bytes, ETHER_ADDR_LEN);
    if (running) setAddress();
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::setPromiscuousMode(bool active) {
    promisc = active;
    if (running && lro && !wantLro()) hwInit();   /* a bridge must not wait for the timer */
    else if (running) setFilter(false);
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::setMulticastMode(bool active) {
    if (!active) { mcCount = 0; allMulti = false; if (running) setFilter(false); }
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::setMulticastList(IOEthernetAddress *addrs, UInt32 count) {
    allMulti = count > kMaxMulticast;
    mcCount = allMulti ? 0 : count;
    for (UInt32 i = 0; i < mcCount; i++)
        memcpy(groups[i], addrs[i].bytes, ETHER_ADDR_LEN);
    if (running) setFilter(false);
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::getChecksumSupport(UInt32 *mask, UInt32 family, bool isOutput) {
    if (family != kChecksumFamilyTCPIP) return kIOReturnUnsupported;
    *mask = kChecksumTCP | kChecksumUDP | kChecksumTCPIPv6 | kChecksumUDPIPv6 | (isOutput ? 0 : kChecksumIP);
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::getMaxPacketSize(UInt32 *maxSize) const {
    *maxSize = VMXNET3_MAX_MTU + kFrameOverhead;
    return kIOReturnSuccess;
}

/* vmxnet3_mtu_set */
IOReturn AnathemaVMX::setMaxPacketSize(UInt32 maxSize) {
    if (maxSize < VMXNET3_MIN_MTU + kFrameOverhead || maxSize > VMXNET3_MAX_MTU + kFrameOverhead) return kIOReturnBadArgument;
    if (mtu == maxSize - kFrameOverhead) return kIOReturnSuccess;
    mtu = maxSize - kFrameOverhead;
    LOG("MTU %u", mtu);
    if (running) hwInit();
    return kIOReturnSuccess;
}

IOReturn AnathemaVMX::selectMedium(const IONetworkMedium *medium) {
    setSelectedMedium(medium ? medium : mediumAuto);   /* there is only one speed */
    return kIOReturnSuccess;
}

const OSString *AnathemaVMX::newVendorString() const { return OSString::withCString("VMware"); }
const OSString *AnathemaVMX::newModelString() const { return OSString::withCString("vmxnet3"); }
