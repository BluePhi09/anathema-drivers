/* Ported from OpenBSD: if_urndis.c,v 1.75 (the RNDIS messages, their order, the receive walk and the matched classes) */

/*
 * Copyright (c) 2010 Jonathan Armani <armani@openbsd.org>
 * Copyright (c) 2010 Fabien Romano <fabien@openbsd.org>
 * Copyright (c) 2010 Michael Knudsen <mk@openbsd.org>
 * All rights reserved.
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

/* AnathemaRNDIS: USB tethering of the phones that speak RNDIS (most Android phones before Android 14). macOS has no
 * driver for it. The IOKit side follows AnathemaAXEN:
 *  - our personality matches the RNDIS control interface; its data interface is the next one of the same device
 *  - control messages are synchronous and only sent from our work loop (or start), never from a completion
 *  - bulk transfers are asynchronous; disable() and willTerminate() clear `enabled`, then abort the pipes
 * One frame per transmit transfer; a receive transfer may hold several. No checksum offload. */

#include <IOKit/IOLib.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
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

#define LOG(fmt, ...) IOLog("AnathemaRNDIS: " fmt "\n", ##__VA_ARGS__)

/* [MS-RNDIS] messages and object ids used here */
enum : uint32_t {
    kMsgPacket = 1, kMsgInit = 2, kMsgHalt = 3, kMsgQuery = 4, kMsgSet = 5, kMsgIndicate = 7, kMsgKeepalive = 8,
    kMsgCmplt = 0x80000000u,
    kOidMaxFrame = 0x00010106, kOidFilter = 0x0001010e, kOidMediaStatus = 0x00010114,
    kOidPermanentAddr = 0x01010101, kOidCurrentAddr = 0x01010102,
    kFilterDirected = 1, kFilterMulticast = 2, kFilterAllMulticast = 4, kFilterBroadcast = 8, kFilterPromiscuous = 0x20,
};

enum {
    kNumRx = 4,
    kNumTx = 32,
    kRxBufSize = 16 * 1024,     /* the max_transfer_size we give in INITIALIZE (OpenBSD's RNDIS_BUFSZ) */
    kHdrLen = 44,               /* REMOTE_NDIS_PACKET_MSG */
    kMaxFrame = 1518,
    kTxBufSize = kHdrLen + kMaxFrame + 1,
    kCtrlLen = 1024,            /* OpenBSD's RNDIS_RESPONSE_LEN */
    kCtrlTimeoutMs = 2000,
    kTxTimeoutMs = 5000,
};

class AnathemaRNDIS;

struct RndisSlot {
    IOBufferMemoryDescriptor *md;
    uint8_t *va;
    IOUSBHostCompletion done;
    RndisSlot *next;
    volatile uint32_t armed;
};

class AnathemaRNDIS : public IOEthernetController {
    OSDeclareDefaultStructors(AnathemaRNDIS)

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    bool willTerminate(IOService *provider, IOOptionBits options) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;

    bool createWorkLoop() override;
    IOWorkLoop *getWorkLoop() const override;
    IOOutputQueue *createOutputQueue() override;
    bool configureInterface(IONetworkInterface *netif) override;

    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    UInt32 outputPacket(mbuf_t m, void *param) override;

    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn setPromiscuousMode(bool active) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *, UInt32) override { return kIOReturnSuccess; }
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    const OSString *newVendorString() const override;
    const OSString *newModelString() const override;

private:
    IOUSBHostInterface *ctl, *data;
    IOUSBHostPipe *pipeIn, *pipeOut;
    uint16_t outMaxPacket;
    uint8_t ctlNumber;
    bool ctlOpen, dataOpen;

    IOWorkLoop *workLoop;
    IOTimerEventSource *timer;
    IOEthernetInterface *netif;
    IOOutputQueue *queue;
    IONetworkStats *stats;
    OSDictionary *media;
    const IONetworkMedium *medium;

    RndisSlot rx[kNumRx], tx[kNumTx];
    RndisSlot *txFree;
    IOSimpleLock *txLock;
    volatile bool txStalled;
    volatile bool enabled;
    bool promisc, linkUp;
    uint32_t requestId, rxErrors, ctrlErrors;
    IOEthernetAddress macAddr;
    uint8_t ctrlBuf[kCtrlLen];

    IOReturn encapsulated(bool in, void *buf, uint16_t len, uint32_t &done);
    bool command(uint32_t *msg, uint32_t len);
    bool rndisInit();
    bool query(uint32_t oid, void *out, uint32_t len);
    bool set32(uint32_t oid, uint32_t value);
    void setFilter();
    void checkLink();

    bool findData(IOUSBHostDevice *dev);
    bool allocSlot(RndisSlot &s, size_t bytes, IOUSBHostCompletionAction action);
    void armRx(RndisSlot *s);
    void abortPipes();
    void closeInterfaces();
    void parseRx(const uint8_t *buf, uint32_t len);

    static void rxDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void txDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    void tick(IOTimerEventSource *src);
};

OSDefineMetaClassAndStructors(AnathemaRNDIS, IOEthernetController)
#define super IOEthernetController

/* ---- control messages: SEND_ENCAPSULATED_COMMAND and GET_ENCAPSULATED_RESPONSE of CDC */

IOReturn AnathemaRNDIS::encapsulated(bool in, void *buf, uint16_t len, uint32_t &done) {
    StandardUSB::DeviceRequest req;
    req.bmRequestType = (in ? kDeviceRequestDirectionIn : kDeviceRequestDirectionOut) |
                        kDeviceRequestTypeClass | kDeviceRequestRecipientInterface;
    req.bRequest = in ? 1 : 0;
    req.wValue = 0;
    req.wIndex = ctlNumber;
    req.wLength = len;
    done = 0;
    return ctl->deviceRequest(req, buf, done, kCtrlTimeoutMs);
}

/* sends one message (its request id is filled in here) and leaves the matching completion in ctrlBuf */
bool AnathemaRNDIS::command(uint32_t *msg, uint32_t len) {
    uint32_t type = OSSwapLittleToHostInt32(msg[0]), id = ++requestId, done;
    msg[2] = OSSwapHostToLittleInt32(id);
    IOReturn r = encapsulated(false, msg, (uint16_t)len, done);
    if (r != kIOReturnSuccess) {
        if (ctrlErrors++ < 20) LOG("command %u failed: 0x%x", type, r);
        return false;
    }
    /* a phone may answer "nothing yet" for a while, and may have other messages queued before ours */
    for (int tries = 0; tries < 100; tries++) {
        bzero(ctrlBuf, sizeof(ctrlBuf));
        r = encapsulated(true, ctrlBuf, sizeof(ctrlBuf), done);
        if (r == kIOReturnSuccess && done >= 16 && done <= sizeof(ctrlBuf)) {
            uint32_t got = OSReadLittleInt32(ctrlBuf, 0);
            if (got == (type | kMsgCmplt) && OSReadLittleInt32(ctrlBuf, 8) == id) {
                uint32_t status = OSReadLittleInt32(ctrlBuf, 12);
                if (status && ctrlErrors++ < 20) LOG("command %u: status 0x%x", type, status);
                return status == 0;
            }
            if (got == kMsgKeepalive) {
                uint32_t k[4] = { OSSwapHostToLittleInt32(kMsgKeepalive | kMsgCmplt), OSSwapHostToLittleInt32(16),
                                  OSReadLittleInt32(ctrlBuf, 8), 0 };
                k[2] = OSSwapHostToLittleInt32(k[2]);
                encapsulated(false, k, 16, done);
            }
        } else if (r == kIOReturnNotResponding || r == kIOReturnNoDevice || r == kIOReturnAborted) {
            break;
        }
        IOSleep(tries < 10 ? 2 : 20);
    }
    if (ctrlErrors++ < 20) LOG("command %u: no answer", type);
    return false;
}

bool AnathemaRNDIS::rndisInit() {
    uint32_t m[6] = { OSSwapHostToLittleInt32(kMsgInit), OSSwapHostToLittleInt32(24), 0,
                      OSSwapHostToLittleInt32(1), OSSwapHostToLittleInt32(0), OSSwapHostToLittleInt32(kRxBufSize) };
    return command(m, sizeof(m));
}

bool AnathemaRNDIS::query(uint32_t oid, void *out, uint32_t len) {
    uint32_t m[7] = { OSSwapHostToLittleInt32(kMsgQuery), OSSwapHostToLittleInt32(28), 0,
                      OSSwapHostToLittleInt32(oid), 0, 0, 0 };
    if (!command(m, sizeof(m))) return false;
    uint32_t n = OSReadLittleInt32(ctrlBuf, 16), off = OSReadLittleInt32(ctrlBuf, 20);
    /* the offset counts from the request id, at byte 8 */
    if (n < len || off > kCtrlLen - 8 || len > kCtrlLen - 8 - off) return false;
    memcpy(out, ctrlBuf + 8 + off, len);
    return true;
}

bool AnathemaRNDIS::set32(uint32_t oid, uint32_t value) {
    uint32_t m[8] = { OSSwapHostToLittleInt32(kMsgSet), OSSwapHostToLittleInt32(32), 0, OSSwapHostToLittleInt32(oid),
                      OSSwapHostToLittleInt32(4), OSSwapHostToLittleInt32(20), 0, OSSwapHostToLittleInt32(value) };
    return command(m, sizeof(m));
}

void AnathemaRNDIS::setFilter() {
    uint32_t f = kFilterDirected | kFilterMulticast | kFilterAllMulticast | kFilterBroadcast;
    if (promisc) f |= kFilterPromiscuous;
    set32(kOidFilter, f);
}

void AnathemaRNDIS::checkLink() {
    uint32_t state = 0;
    /* 0 = connected. A device without the object is taken as connected */
    bool up = !query(kOidMediaStatus, &state, 4) || state == 0;
    if (up == linkUp) return;
    linkUp = up;
    if (up) setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, 100000000);
    else setLinkStatus(kIONetworkLinkValid);
    LOG("link %s", up ? "up" : "down");
    if (up && queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- transfers */

bool AnathemaRNDIS::allocSlot(RndisSlot &s, size_t bytes, IOUSBHostCompletionAction action) {
    s.md = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task, kIODirectionInOut | kIOMemoryPhysicallyContiguous, bytes, PAGE_SIZE);
    if (!s.md) return false;
    s.va = (uint8_t *)s.md->getBytesNoCopy();
    s.done.owner = this;
    s.done.action = action;
    s.done.parameter = &s;
    s.next = NULL;
    s.armed = 0;
    return true;
}

void AnathemaRNDIS::armRx(RndisSlot *s) {
    if (!enabled || !__sync_bool_compare_and_swap(&s->armed, 0, 1)) return;
    IOReturn r = pipeIn->io(s->md, kRxBufSize, &s->done, 0);
    if (r != kIOReturnSuccess) {
        __sync_lock_release(&s->armed);
        if (rxErrors++ < 20) LOG("bulk-in io failed: 0x%x", r);
    }
}

void AnathemaRNDIS::abortPipes() {
    if (pipeIn) pipeIn->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeOut) pipeOut->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
}

/* urndis_decap: messages one after the other, every length checked against what arrived */
void AnathemaRNDIS::parseRx(const uint8_t *buf, uint32_t len) {
    uint32_t packets = 0, bytes = 0, errors = 0, pos = 0;
    while (len - pos >= kHdrLen) {
        const uint8_t *p = buf + pos;
        uint32_t type = OSReadLittleInt32(p, 0), mlen = OSReadLittleInt32(p, 4);
        uint32_t off = OSReadLittleInt32(p, 8), dlen = OSReadLittleInt32(p, 12);
        if (type != kMsgPacket || mlen < kHdrLen || mlen > len - pos || off > mlen - 8 || dlen > mlen - 8 - off) {
            errors++;
            break;
        }
        if (dlen < 14 || dlen > kMaxFrame) {
            errors++;
        } else if (mbuf_t m = allocatePacket(dlen)) {
            if (mbuf_copyback(m, 0, dlen, p + 8 + off, MBUF_DONTWAIT) == 0) {
                netif->inputPacket(m, dlen, IONetworkInterface::kInputOptionQueuePacket);
                packets++;
                bytes += dlen;
            } else {
                freePacket(m);
                errors++;
            }
        } else {
            errors++;
        }
        pos += mlen;
    }
    if (packets) netif->flushInputQueue();
    if (stats) {
        stats->inputPackets += packets;
        stats->inputErrors += errors;
    }
    /* IONetworkingFamily on 27 no longer feeds the BSD counters (netstat) itself */
    if (packets || errors) ifnet_stat_increment_in(netif->getIfnet(), packets, bytes, errors);
}

void AnathemaRNDIS::rxDone(void *owner, void *param, IOReturn status, uint32_t bytes) {
    AnathemaRNDIS *me = (AnathemaRNDIS *)owner;
    RndisSlot *s = (RndisSlot *)param;
    if (status == kIOReturnSuccess && me->enabled && bytes <= kRxBufSize) me->parseRx(s->va, bytes);
    __sync_lock_release(&s->armed);
    if (!me->enabled) return;
    if (status == kIOReturnSuccess) {
        me->armRx(s);
    } else if (status != kIOReturnAborted && me->rxErrors++ < 20) {
        LOG("bulk-in error 0x%x", status);      /* the tick re-arms, so a dead device cannot spin us */
    }
}

void AnathemaRNDIS::txDone(void *owner, void *param, IOReturn status, uint32_t) {
    AnathemaRNDIS *me = (AnathemaRNDIS *)owner;
    RndisSlot *s = (RndisSlot *)param;
    if (status != kIOReturnSuccess && status != kIOReturnAborted && me->stats) me->stats->outputErrors++;
    IOSimpleLockLock(me->txLock);
    s->next = me->txFree;
    me->txFree = s;
    bool kick = me->txStalled;
    me->txStalled = false;
    IOSimpleLockUnlock(me->txLock);
    if (kick && me->enabled) me->queue->service(IOBasicOutputQueue::kServiceAsync);
}

UInt32 AnathemaRNDIS::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!enabled || !linkUp || len < 14 || len > kMaxFrame) {
        freePacket(m);
        if (stats) stats->outputErrors++;
        return kIOReturnOutputDropped;
    }
    IOSimpleLockLock(txLock);
    RndisSlot *s = txFree;
    if (s) txFree = s->next;
    else txStalled = true;
    IOSimpleLockUnlock(txLock);
    if (!s) return kIOReturnOutputStall;

    uint32_t total = kHdrLen + (uint32_t)len;
    bzero(s->va, kHdrLen);
    OSWriteLittleInt32(s->va, 0, kMsgPacket);
    OSWriteLittleInt32(s->va, 8, kHdrLen - 8);
    OSWriteLittleInt32(s->va, 12, (uint32_t)len);
    bool copied = mbuf_copydata(m, 0, len, s->va + kHdrLen) == 0;
    freePacket(m);
    /* a transfer that ends on a packet boundary would not end at all: one byte more, outside the message's data */
    if (outMaxPacket && total % outMaxPacket == 0) s->va[total++] = 0;
    OSWriteLittleInt32(s->va, 4, total);
    if (!copied || pipeOut->io(s->md, total, &s->done, kTxTimeoutMs) != kIOReturnSuccess) {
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

/* once a second on our work loop */
void AnathemaRNDIS::tick(IOTimerEventSource *src) {
    if (!enabled) return;
    checkLink();
    for (RndisSlot &s : rx) armRx(&s);
    if (rxErrors) rxErrors--;
    src->setTimeoutMS(1000);
}

/* ---- IOKit glue */

bool AnathemaRNDIS::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaRNDIS::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaRNDIS::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/* the data interface is the control interface's neighbour (an interface association of two); its nub may come a
 * moment after ours */
bool AnathemaRNDIS::findData(IOUSBHostDevice *dev) {
    for (int tries = 0; tries < 100 && !data; tries++) {
        OSIterator *it = dev->getChildIterator(gIOServicePlane);
        if (!it) return false;
        while (OSObject *o = it->getNextObject()) {
            IOUSBHostInterface *i = OSDynamicCast(IOUSBHostInterface, o);
            const StandardUSB::InterfaceDescriptor *d = i ? i->getInterfaceDescriptor() : NULL;
            if (d && d->bInterfaceNumber == ctlNumber + 1 && d->bInterfaceClass == 0x0a) {
                data = i;
                data->retain();
                break;
            }
        }
        it->release();
        if (!data) IOSleep(20);
    }
    return data != NULL;
}

bool AnathemaRNDIS::start(IOService *provider) {
    ctl = OSDynamicCast(IOUSBHostInterface, provider);
    if (!ctl) return false;
    ctl->retain();
    IOUSBHostDevice *dev = ctl->getDevice();
    const StandardUSB::InterfaceDescriptor *cid = ctl->getInterfaceDescriptor();
    if (!dev || !cid) return false;
    ctlNumber = cid->bInterfaceNumber;
    txLock = IOSimpleLockAlloc();
    if (!txLock) return false;
    if (!super::start(provider)) return false;

    if (!ctl->open(this)) { LOG("cannot open the control interface"); goto fail; }
    ctlOpen = true;
    if (!findData(dev)) { LOG("no data interface"); goto fail; }
    for (int tries = 0; tries < 50 && !dataOpen; tries++) {
        dataOpen = data->open(this);
        if (!dataOpen) IOSleep(20);
    }
    if (!dataOpen) { LOG("cannot open the data interface"); goto fail; }

    {
        uint8_t addrIn = 0, addrOut = 0;
        for (int alt = 0; alt < 2 && !(addrIn && addrOut); alt++) {
            if (alt && data->selectAlternateSetting(alt) != kIOReturnSuccess) break;
            const StandardUSB::ConfigurationDescriptor *cd = data->getConfigurationDescriptor();
            const StandardUSB::InterfaceDescriptor *id = data->getInterfaceDescriptor();
            const StandardUSB::EndpointDescriptor *ed = NULL;
            while (cd && id && (ed = StandardUSB::getNextEndpointDescriptor(cd, id, (const StandardUSB::Descriptor *)ed))) {
                if ((ed->bmAttributes & 3) != 2) continue;
                if (ed->bEndpointAddress & 0x80) addrIn = ed->bEndpointAddress;
                else {
                    addrOut = ed->bEndpointAddress;
                    outMaxPacket = OSSwapLittleToHostInt16(ed->wMaxPacketSize) & 0x7ff;
                }
            }
        }
        if (!addrIn || !addrOut) { LOG("bulk endpoints missing"); goto fail; }
        pipeIn = data->copyPipe(addrIn);
        pipeOut = data->copyPipe(addrOut);
        if (!pipeIn || !pipeOut) { LOG("cannot open the bulk pipes"); goto fail; }
    }

    for (RndisSlot &s : rx)
        if (!allocSlot(s, kRxBufSize, rxDone)) goto fail;
    for (RndisSlot &s : tx) {
        if (!allocSlot(s, kTxBufSize, txDone)) goto fail;
        s.next = txFree;
        txFree = &s;
    }

    if (!rndisInit()) { LOG("the device did not accept INITIALIZE"); goto fail; }
    if (!query(kOidPermanentAddr, macAddr.bytes, 6) && !query(kOidCurrentAddr, macAddr.bytes, 6)) {
        LOG("cannot read the MAC address");
        goto fail;
    }

    timer = IOTimerEventSource::timerEventSource(this,
        OSMemberFunctionCast(IOTimerEventSource::Action, this, &AnathemaRNDIS::tick));
    if (!timer || workLoop->addEventSource(timer) != kIOReturnSuccess) goto fail;

    {
        media = OSDictionary::withCapacity(1);
        IONetworkMedium *m = IONetworkMedium::medium(kIOMediumEthernetAuto, 100000000);
        if (!media || !m) goto fail;
        IONetworkMedium::addMedium(media, m);
        medium = m;
        m->release();
        if (!publishMediumDictionary(media)) goto fail;
        setSelectedMedium(medium);
        setCurrentMedium(medium);
    }

    queue = getOutputQueue();
    if (!attachInterface((IONetworkInterface **)&netif, false)) { LOG("cannot attach the interface"); goto fail; }
    setLinkStatus(kIONetworkLinkValid);
    netif->registerService();
    registerService();
    LOG("RNDIS device %02x:%02x:%02x:%02x:%02x:%02x", macAddr.bytes[0], macAddr.bytes[1], macAddr.bytes[2],
        macAddr.bytes[3], macAddr.bytes[4], macAddr.bytes[5]);
    return true;

fail:
    stop(provider);
    return false;
}

bool AnathemaRNDIS::willTerminate(IOService *provider, IOOptionBits options) {
    enabled = false;
    abortPipes();
    return super::willTerminate(provider, options);
}

void AnathemaRNDIS::closeInterfaces() {
    OSSafeReleaseNULL(pipeIn);
    OSSafeReleaseNULL(pipeOut);
    if (data && dataOpen) { data->close(this); dataOpen = false; }
    if (ctl && ctlOpen) { ctl->close(this); ctlOpen = false; }
}

/* IOKit calls stop() only once the provider is closed */
bool AnathemaRNDIS::didTerminate(IOService *provider, IOOptionBits options, bool *defer) {
    closeInterfaces();
    return super::didTerminate(provider, options, defer);
}

void AnathemaRNDIS::stop(IOService *provider) {
    if (netif) {
        detachInterface(netif, true);
        netif->release();
        netif = NULL;
    }
    enabled = false;
    if (timer) { timer->cancelTimeout(); workLoop->removeEventSource(timer); timer->release(); timer = NULL; }
    abortPipes();
    closeInterfaces();
    super::stop(provider);
}

void AnathemaRNDIS::free() {
    for (RndisSlot &s : rx) OSSafeReleaseNULL(s.md);
    for (RndisSlot &s : tx) OSSafeReleaseNULL(s.md);
    if (txLock) { IOSimpleLockFree(txLock); txLock = NULL; }
    OSSafeReleaseNULL(media);
    OSSafeReleaseNULL(workLoop);
    OSSafeReleaseNULL(data);
    OSSafeReleaseNULL(ctl);
    super::free();
}

bool AnathemaRNDIS::configureInterface(IONetworkInterface *interface) {
    if (!super::configureInterface(interface)) return false;
    IONetworkData *d = interface->getParameter(kIONetworkStatsKey);
    if (!d || !(stats = (IONetworkStats *)d->getBuffer())) return false;
    return true;
}

IOReturn AnathemaRNDIS::enable(IONetworkInterface *) {
    if (enabled) return kIOReturnSuccess;
    setFilter();
    linkUp = false;
    rxErrors = 0;
    enabled = true;
    for (RndisSlot &s : rx) armRx(&s);
    queue->setCapacity(1024);
    queue->start();
    checkLink();
    timer->setTimeoutMS(1000);
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::disable(IONetworkInterface *) {
    if (!enabled) return kIOReturnSuccess;
    enabled = false;
    queue->stop();
    queue->flush();
    queue->setCapacity(0);
    timer->cancelTimeout();
    set32(kOidFilter, 0);
    abortPipes();
    linkUp = false;
    txStalled = false;
    setLinkStatus(kIONetworkLinkValid);
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::setPromiscuousMode(bool active) {
    promisc = active;
    if (enabled) setFilter();
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::setMulticastMode(bool) { return kIOReturnSuccess; }    /* all multicast is always on */

IOReturn AnathemaRNDIS::selectMedium(const IONetworkMedium *m) {
    setSelectedMedium(m ? m : medium);
    return kIOReturnSuccess;
}

const OSString *AnathemaRNDIS::newVendorString() const { return OSString::withCString("USB"); }
const OSString *AnathemaRNDIS::newModelString() const { return OSString::withCString("Phone USB tethering"); }
