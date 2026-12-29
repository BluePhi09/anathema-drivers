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
 *  - every series of control messages has a time budget (begin()): a phone that is silent costs half a second
 *  - bulk transfers are asynchronous; halt() and willTerminate() clear `running`, then abort the pipes
 *  - a halted pipe is cleared, and a phone that lost its settings or its power over a sleep is set up again by the tick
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
#include "../shared/anx_off.h"
#include "../shared/net_card.h"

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
    kCtrlTimeoutMs = 500,
    kMaxEmpty = 1000,           /* transfers in a second without one good frame, before the next has to wait for the timer */
    kMaxHalts = 5,              /* halts of a pipe without a good transfer in between, before the phone is set up again */
    kTxTimeoutMs = 5000,
};

/* what came of a control message. Refused: the phone answered, but not with success */
enum Answer { kDone, kRefused, kNoAnswer };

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
    IOReturn registerWithPolicyMaker(IOService *policyMaker) override;
    IOReturn setPowerState(unsigned long state, IOService *policyMaker) override;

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
    bool enabled;               /* the interface is up */
    volatile bool running;      /* the phone is set up and transfers go */
    volatile bool gone, asleep; /* no request and no transfer any more */
    bool promisc, linkUp;
    uint32_t never;             /* stands in for net_card's status register: always "answers" */
    AnaCard card;               /* when to try again */
    uint32_t leftMs;            /* of this series of messages */
    bool cut;                   /* the series is over: one was not answered */
    bool said;                  /* the first failure of this trouble is in the log */
    uint32_t deaf;              /* seconds in a row without an answer */
    bool canReadFilter, lost;   /* the phone tells its packet filter; a second ago it was not ours */
    volatile bool haltIn, haltOut, txStuck;
    bool aborted;               /* clear both pipes before the next start */
    uint32_t haltsIn, haltsOut;
    volatile uint32_t emptyRx;
    uint64_t lastSecond;
    uint32_t requestId;
    /* published as the "RNDIS Counters" property once a second for ioreg */
    volatile uint32_t nRxDone, nRxFail, nTxDone, nTxFail, nUp, upStep, nUnhalt, nSeconds, reqErr, haltErr;
    IOEthernetAddress macAddr;
    uint8_t ctrlBuf[kCtrlLen];

    void begin(uint32_t ms) { leftMs = ms; cut = gone || asleep; }
    void nap(uint32_t ms);
    void spent(uint64_t since);
    IOReturn encapsulated(bool in, void *buf, uint16_t len, uint32_t &done);
    Answer command(uint32_t *msg, uint32_t len);
    Answer rndisInit();
    Answer query(uint32_t oid, void *out, uint32_t len);
    Answer set32(uint32_t oid, uint32_t value);
    uint32_t filter() const;
    void checkLink();
    bool readMac();

    bool up();
    void halt();
    void fault(const char *why);
    void second();
    bool failed();
    bool clearHalts();
    bool unhalt(IOUSBHostPipe *pipe, const char *which);
    void publishCounters();

    bool findData(IOUSBHostDevice *dev);
    bool allocSlot(RndisSlot &s, size_t bytes, IOUSBHostCompletionAction action);
    void armRx(RndisSlot *s);
    void abortPipes();
    void closeInterfaces();
    bool parseRx(const uint8_t *buf, uint32_t len);

    static void rxDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void txDone(void *owner, void *param, IOReturn status, uint32_t bytes);
    void tick(IOTimerEventSource *src);
};

OSDefineMetaClassAndStructors(AnathemaRNDIS, IOEthernetController)
#define super IOEthernetController

/* ---- control messages: SEND_ENCAPSULATED_COMMAND and GET_ENCAPSULATED_RESPONSE of CDC */

void AnathemaRNDIS::nap(uint32_t ms) {
    if (cut) return;
    IOSleep(ms);
    leftMs -= ms < leftMs ? ms : leftMs;
}

void AnathemaRNDIS::spent(uint64_t since) {
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time() - since, &ns);
    uint64_t ms = ns / 1000000;
    leftMs -= ms < leftMs ? (uint32_t)ms : leftMs;
}

IOReturn AnathemaRNDIS::encapsulated(bool in, void *buf, uint16_t len, uint32_t &done) {
    done = 0;
    if (gone || asleep || !leftMs) cut = true;
    if (cut) return kIOReturnNotResponding;
    StandardUSB::DeviceRequest req;
    req.bmRequestType = (in ? kDeviceRequestDirectionIn : kDeviceRequestDirectionOut) |
                        kDeviceRequestTypeClass | kDeviceRequestRecipientInterface;
    req.bRequest = in ? 1 : 0;
    req.wValue = 0;
    req.wIndex = ctlNumber;
    req.wLength = len;
    uint64_t t = mach_absolute_time();
    IOReturn r = ctl->deviceRequest(req, buf, done, leftMs < kCtrlTimeoutMs ? leftMs : kCtrlTimeoutMs);
    spent(t);
    /* "nothing for you" costs nothing and says nothing about the next request. Anything else does. */
    if (r != kIOReturnSuccess && r != kUSBHostReturnPipeStalled && r != kIOReturnUnderrun) cut = true;
    if (r != kIOReturnSuccess) reqErr = r;
    return r;
}

/* sends one message (its request id is filled in here) and leaves the matching completion in ctrlBuf */
Answer AnathemaRNDIS::command(uint32_t *msg, uint32_t len) {
    uint32_t type = OSSwapLittleToHostInt32(msg[0]), id = ++requestId, done;
    msg[2] = OSSwapHostToLittleInt32(id);
    IOReturn r = encapsulated(false, msg, (uint16_t)len, done);
    if (r == kIOReturnSuccess) {
        /* a phone may answer "nothing yet" for a while, and may have other messages queued before ours */
        for (int tries = 0; !cut; tries++) {
            bzero(ctrlBuf, sizeof(ctrlBuf));
            r = encapsulated(true, ctrlBuf, sizeof(ctrlBuf), done);
            if (r == kIOReturnSuccess && done >= 12 && done <= sizeof(ctrlBuf)) {     /* KEEPALIVE has 12 bytes */
                uint32_t got = OSReadLittleInt32(ctrlBuf, 0);
                if (done >= 16 && got == (type | kMsgCmplt) && OSReadLittleInt32(ctrlBuf, 8) == id) {
                    uint32_t status = OSReadLittleInt32(ctrlBuf, 12);
                    if (status && !said) { said = true; LOG("message %u: status 0x%x", type, status); }
                    return status ? kRefused : kDone;
                }
                if (got == kMsgKeepalive) {
                    uint32_t k[4] = { OSSwapHostToLittleInt32(kMsgKeepalive | kMsgCmplt), OSSwapHostToLittleInt32(16), 0, 0 };
                    memcpy(&k[2], ctrlBuf + 8, 4);
                    encapsulated(false, k, 16, done);
                }
            }
            nap(tries < 10 ? 2 : 20);
        }
    } else if (!cut) {
        return kRefused;
    }
    cut = true;
    if (!said && !gone && !asleep) { said = true; LOG("message %u: no answer (0x%x)", type, r); }
    return kNoAnswer;
}

Answer AnathemaRNDIS::rndisInit() {
    uint32_t m[6] = { OSSwapHostToLittleInt32(kMsgInit), OSSwapHostToLittleInt32(24), 0,
                      OSSwapHostToLittleInt32(1), OSSwapHostToLittleInt32(0), OSSwapHostToLittleInt32(kRxBufSize) };
    return command(m, sizeof(m));
}

Answer AnathemaRNDIS::query(uint32_t oid, void *out, uint32_t len) {
    uint32_t m[7] = { OSSwapHostToLittleInt32(kMsgQuery), OSSwapHostToLittleInt32(28), 0,
                      OSSwapHostToLittleInt32(oid), 0, 0, 0 };
    Answer a = command(m, sizeof(m));
    if (a != kDone) return a;
    uint32_t n = OSReadLittleInt32(ctrlBuf, 16), off = OSReadLittleInt32(ctrlBuf, 20);
    /* the offset counts from the request id, at byte 8 */
    if (n < len || off > kCtrlLen - 8 || len > kCtrlLen - 8 - off) return kRefused;
    memcpy(out, ctrlBuf + 8 + off, len);
    return kDone;
}

Answer AnathemaRNDIS::set32(uint32_t oid, uint32_t value) {
    uint32_t m[8] = { OSSwapHostToLittleInt32(kMsgSet), OSSwapHostToLittleInt32(32), 0, OSSwapHostToLittleInt32(oid),
                      OSSwapHostToLittleInt32(4), OSSwapHostToLittleInt32(20), 0, OSSwapHostToLittleInt32(value) };
    return command(m, sizeof(m));
}

uint32_t AnathemaRNDIS::filter() const {
    return kFilterDirected | kFilterMulticast | kFilterAllMulticast | kFilterBroadcast | (promisc ? kFilterPromiscuous : 0);
}

void AnathemaRNDIS::checkLink() {
    bool is = linkUp;
    for (int same = 0, i = 0; same < 2; i++) {      /* one odd answer is no news: a change counts once it reads the same twice */
        uint32_t state = 0;
        Answer a = query(kOidMediaStatus, &state, 4);
        state = OSSwapLittleToHostInt32(state);
        if (a == kNoAnswer || i == 6) return;
        if (a == kDone && state > 1) { same = 0; continue; }
        bool now = a == kRefused || state == 0;     /* 0 = connected. A device without the object is taken as connected */
        if (now == linkUp) return;
        same = now == is ? same + 1 : 1;
        is = now;
    }
    linkUp = is;
    if (linkUp) setLinkStatus(kIONetworkLinkValid | kIONetworkLinkActive, medium, 100000000);
    else setLinkStatus(kIONetworkLinkValid);
    LOG("link %s", linkUp ? "up" : "down");
    if (linkUp && queue) queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* the address the phone wants this end of the cable to have */
bool AnathemaRNDIS::readMac() {
    static const uint32_t oids[2] = { kOidPermanentAddr, kOidCurrentAddr };
    for (uint32_t oid : oids) {
        uint8_t m[6];
        if (query(oid, m, 6) != kDone || (m[0] & 1) || !(m[0] | m[1] | m[2] | m[3] | m[4] | m[5])) continue;
        memcpy(macAddr.bytes, m, 6);
        return true;
    }
    return false;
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
    /* the completion and the tick both re-arm: only one of them may own the buffer */
    if (!running || gone || haltIn || !__sync_bool_compare_and_swap(&s->armed, 0, 1)) return;
    IOReturn r = pipeIn->io(s->md, kRxBufSize, &s->done, 0);
    if (r != kIOReturnSuccess) {
        nRxFail++;
        if (r != kIOReturnNoMemory && r != kIOReturnAborted) haltIn = true;     /* the tick clears it and tries again */
        __sync_lock_release(&s->armed);
    }
}

void AnathemaRNDIS::abortPipes() {
    aborted = true;
    if (pipeIn) pipeIn->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
    if (pipeOut) pipeOut->abort(IOUSBHostIOSource::kAbortSynchronous, kIOReturnAborted);
}

/* false: not one good frame. urndis_decap: messages one after the other, every length checked against what arrived */
bool AnathemaRNDIS::parseRx(const uint8_t *buf, uint32_t len) {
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
    return packets != 0;
}

void AnathemaRNDIS::rxDone(void *owner, void *param, IOReturn status, uint32_t bytes) {
    AnathemaRNDIS *me = (AnathemaRNDIS *)owner;
    RndisSlot *s = (RndisSlot *)param;
    if (status == kIOReturnSuccess) {
        me->nRxDone++;
        if (me->running) me->emptyRx = bytes <= kRxBufSize && me->parseRx(s->va, bytes) ? 0 : me->emptyRx + 1;
    } else {
        me->nRxFail++;
        if (status != kIOReturnAborted) me->haltIn = true;     /* an endpoint halts at any error */
    }
    __sync_lock_release(&s->armed);     /* the buffer is ours again only after parsing */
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

void AnathemaRNDIS::txDone(void *owner, void *param, IOReturn status, uint32_t) {
    AnathemaRNDIS *me = (AnathemaRNDIS *)owner;
    RndisSlot *s = (RndisSlot *)param;
    if (status == kIOReturnSuccess) {
        me->nTxDone++;
        me->haltsOut = 0;
    } else {
        me->nTxFail++;
        if (status != kIOReturnAborted) {
            if (me->stats) me->stats->outputErrors++;
            if (status == kIOReturnTimeout) me->txStuck = true;     /* five seconds for one frame */
            me->haltOut = true;
            if (me->running && !me->haltsOut) me->timer->setTimeoutMS(20);
        }
    }
    IOSimpleLockLock(me->txLock);
    s->next = me->txFree;
    me->txFree = s;
    bool kick = me->txStalled;
    me->txStalled = false;
    IOSimpleLockUnlock(me->txLock);
    if (kick && me->running) me->queue->service(IOBasicOutputQueue::kServiceAsync);
}

/* ---- trouble: everything here runs on our work loop, and follows AnathemaAXEN */

/* A halted pipe, the phone's end and the controller's. macOS refuses CLEAR_FEATURE(ENDPOINT_HALT) from a driver: only
 * clearStall(true) may send it, and that one waits five seconds for a phone that is silent. So a question of ours, with
 * our own short time-out, goes first. */
bool AnathemaRNDIS::unhalt(IOUSBHostPipe *pipe, const char *which) {
    uint32_t state;
    if (query(kOidMediaStatus, &state, 4) == kNoAnswer) return false;
    uint64_t t = mach_absolute_time();
    IOReturn r = pipe->clearStall(true);    /* gives every pending transfer back, too */
    spent(t);
    nUnhalt++;
    haltErr = r;
    /* the phone itself refuses the request (QEMU's device always does): our side can still start over. If the endpoint
     * is halted after all, the next transfer says so and kMaxHalts counts it */
    if (r == kUSBHostReturnPipeStalled) r = pipe->clearStall(false);
    if (r == kIOReturnSuccess) return true;
    cut = true;
    if (!said && !gone && !asleep) LOG("the %s pipe stays halted: 0x%x", which, r);
    said = true;
    return false;
}

/* false: this does not help any more */
bool AnathemaRNDIS::clearHalts() {
    if (txStuck) return false;
    if (haltIn) {
        if (haltsIn++ >= kMaxHalts) return false;
        if (unhalt(pipeIn, "receive")) haltIn = false;
    }
    if (haltOut) {
        if (haltsOut++ >= kMaxHalts) return false;
        if (unhalt(pipeOut, "send")) haltOut = false;
    }
    return true;
}

/* INITIALIZE again each time: the phone may have lost its power, or its patience. false: not usable, or no answer */
bool AnathemaRNDIS::up() {
    begin(2000);
    nUp++;
    upStep = 1;
    if (rndisInit() != kDone) return false;
    upStep = 2;
    /* a pipe whose transfers were aborted can take new ones and never complete any (AnathemaAXEN): clear both */
    if (aborted) haltIn = haltOut = true;
    if (haltIn && unhalt(pipeIn, "receive")) haltIn = false;
    if (haltOut && unhalt(pipeOut, "send")) haltOut = false;
    if (haltIn || haltOut) return false;
    upStep = 3;
    if (set32(kOidFilter, filter()) != kDone) return false;
    uint32_t f = 0;
    Answer a = query(kOidFilter, &f, 4);
    if (a == kNoAnswer) return false;
    canReadFilter = a == kDone && OSSwapLittleToHostInt32(f) == filter();
    upStep = 0;
    aborted = lost = txStuck = false;
    deaf = haltsIn = haltsOut = emptyRx = 0;
    running = true;
    for (RndisSlot &s : rx) armRx(&s);
    checkLink();
    return true;
}

void AnathemaRNDIS::halt() {
    running = false;
    abortPipes();       /* every transmit buffer is back after this */
    txStalled = false;
    if (linkUp) LOG("link down");
    linkUp = false;
    setLinkStatus(kIONetworkLinkValid);
    if (queue) queue->service(IOBasicOutputQueue::kServiceAsync);   /* outputPacket drops what waits */
}

/* asked again every 8 s at the latest: a phone that is pulled out is gone by itself, a silent one costs half a second */
bool AnathemaRNDIS::failed() {
    bool say = anaFailed(&card);
    if (card.pause > 8) card.pause = card.next = 8;
    return say;
}

void AnathemaRNDIS::fault(const char *why) {
    if (!card.pause) LOG("%s: phone set up again", why);
    said = true;
    bool now = anaTrouble(&card);
    halt();
    if (now) up();      /* if it fails, second() tries again */
}

void AnathemaRNDIS::second() {
    if (!running) {
        if (anaAgain(&card) && !up() && failed()) LOG("the phone cannot be set up, trying again now and then");
        return;
    }
    anaFine(&card);
    if (!card.pause) said = false;
    begin(700);
    checkLink();
    uint32_t f = 0;
    Answer a = canReadFilter && !cut ? query(kOidFilter, &f, 4) : kDone;
    if (cut) {
        if (++deaf >= 3) fault("the phone does not answer");
        return;
    }
    deaf = 0;
    bool odd = canReadFilter && (a != kDone || OSSwapLittleToHostInt32(f) != filter());
    if (odd && lost) { fault("the phone lost its settings"); return; }
    lost = odd;
}

/* once a second, and right away when a pipe halts */
void AnathemaRNDIS::tick(IOTimerEventSource *src) {
    if (!enabled || gone || asleep) return;
    uint64_t ns;
    absolutetime_to_nanoseconds(mach_absolute_time() - lastSecond, &ns);
    if (running && (haltIn || haltOut || txStuck)) {
        begin(700);
        if (!clearHalts()) fault(txStuck ? "sending stands still" : "transfers fail");
    }
    if (ns >= 900000000ull) {
        lastSecond = mach_absolute_time();
        emptyRx = 0;
        second();
        nSeconds++;
        publishCounters();
    }
    for (RndisSlot &s : rx) armRx(&s);
    src->setTimeoutMS(1000);
}

void AnathemaRNDIS::publishCounters() {
    const struct { const char *k; uint32_t v; } c[] = {
        {"rx done", nRxDone}, {"rx failed", nRxFail}, {"tx done", nTxDone}, {"tx failed", nTxFail}, {"seconds", nSeconds},
        {"runs", running}, {"starts", nUp}, {"start stopped at", upStep}, {"pause", card.pause},
        {"halted", (uint32_t)(haltIn | haltOut << 1)}, {"halts cleared", nUnhalt}, {"last halt answer", haltErr},
        {"last request error", reqErr}, {"tells its filter", canReadFilter},
    };
    OSDictionary *d = OSDictionary::withCapacity(14);
    if (!d) return;
    for (auto &e : c) {
        OSNumber *n = OSNumber::withNumber(e.v, 32);
        if (n) { d->setObject(e.k, n); n->release(); }
    }
    setProperty("RNDIS Counters", d);
    d->release();
}

/* called by the gated output queue, so on our work loop */
UInt32 AnathemaRNDIS::outputPacket(mbuf_t m, void *) {
    size_t len = mbuf_pkthdr_len(m);
    if (!running || !linkUp || len < 14 || len > kMaxFrame) {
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
    IOReturn r = copied ? pipeOut->io(s->md, total, &s->done, kTxTimeoutMs) : kIOReturnNoMemory;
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

bool AnathemaRNDIS::createWorkLoop() {
    if (!workLoop) workLoop = IOWorkLoop::workLoop();
    return workLoop != NULL;
}

IOWorkLoop *AnathemaRNDIS::getWorkLoop() const { return workLoop; }

IOOutputQueue *AnathemaRNDIS::createOutputQueue() { return IOGatedOutputQueue::withTarget(this, getWorkLoop(), 1024); }

/* the data interface is the control interface's neighbour (an interface association of two); its nub may come a
 * moment after ours */
bool AnathemaRNDIS::findData(IOUSBHostDevice *dev) {
    for (int tries = 0; tries < 100 && !data && !gone; tries++) {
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
    if (anxOff("rndis")) return false;
    card.alive = &never;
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
    for (int tries = 0; tries < 50 && !dataOpen && !gone; tries++) {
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

    for (int i = 0;; i++) {
        begin(1500);
        said = i < 2;       /* the last try says what is wrong */
        if (rndisInit() == kDone && readMac()) break;
        if (gone) goto fail;
        if (i == 2) { LOG("the device did not say its MAC address"); goto fail; }
        IOSleep(100);
    }
    said = false;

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
    if (!queue) { LOG("cannot create the output queue"); goto fail; }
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
    /* the phone is going away: stop issuing transfers before stop() runs */
    gone = true;
    running = false;
    abortPipes();
    return super::willTerminate(provider, options);
}

void AnathemaRNDIS::closeInterfaces() {
    if (data && dataOpen) { data->close(this); dataOpen = false; }
    if (ctl && ctlOpen) { ctl->close(this); ctlOpen = false; }
}

/* IOKit calls stop() only once the provider is closed. The pipes stay: the timer may still be looking at them */
bool AnathemaRNDIS::didTerminate(IOService *provider, IOOptionBits options, bool *defer) {
    if (provider == ctl) closeInterfaces();
    return super::didTerminate(provider, options, defer);
}

void AnathemaRNDIS::stop(IOService *provider) {
    /* first no transfer and no timer any more, then the interface they hand frames to */
    if (enabled)
        workLoop->runAction([](OSObject *o, void *, void *, void *, void *) { return ((AnathemaRNDIS *)o)->disable(NULL); }, this);
    gone = true;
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
    closeInterfaces();
    super::stop(provider);
}

IOReturn AnathemaRNDIS::registerWithPolicyMaker(IOService *policyMaker) {
    static IOPMPowerState states[2] = {
        {kIOPMPowerStateVersion1, 0, 0, 0},
        {kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn},
    };
    return policyMaker->registerPowerDriver(this, states, 2);
}

/* macOS may take the phone for a new one after the sleep, then all of this starts over. If not, the phone may still have
 * forgotten what it was told: the timer sets it up again. */
IOReturn AnathemaRNDIS::setPowerState(unsigned long state, IOService *) {
    bool was = asleep;
    asleep = state == 0;        /* ends a series of messages that holds the gate right now */
    if (was == asleep || !workLoop) return IOPMAckImplied;
    workLoop->runAction([](OSObject *o, void *, void *, void *, void *) -> IOReturn {
        AnathemaRNDIS *me = (AnathemaRNDIS *)o;
        if (me->asleep) {
            me->halt();
        } else if (me->enabled && !me->gone) {
            bzero(&me->card, sizeof(me->card));
            me->card.alive = &me->never;
            me->said = false;
            me->lastSecond = 0;
            me->timer->setTimeoutMS(100);
        }
        return kIOReturnSuccess;
    }, this);
    return IOPMAckImplied;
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
    if (gone) return kIOReturnNoDevice;
    enabled = true;
    linkUp = false;
    queue->setCapacity(1024);
    queue->start();
    setLinkStatus(kIONetworkLinkValid);
    /* a phone that does not answer now may do so later: the interface is up either way */
    if (!asleep && !up() && failed()) LOG("the phone cannot be set up, trying again now and then");
    lastSecond = mach_absolute_time();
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
    bool was = running;
    halt();
    begin(600);
    if (was) set32(kOidFilter, 0);
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::getHardwareAddress(IOEthernetAddress *addr) {
    *addr = macAddr;
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::setPromiscuousMode(bool active) {
    promisc = active;
    begin(500);
    if (running) set32(kOidFilter, filter());   /* else up() does it */
    return kIOReturnSuccess;
}

IOReturn AnathemaRNDIS::setMulticastMode(bool) { return kIOReturnSuccess; }    /* all multicast is always on */

IOReturn AnathemaRNDIS::selectMedium(const IONetworkMedium *m) {
    setSelectedMedium(m ? m : medium);
    return kIOReturnSuccess;
}

const OSString *AnathemaRNDIS::newVendorString() const { return OSString::withCString("USB"); }
const OSString *AnathemaRNDIS::newModelString() const { return OSString::withCString("Phone USB tethering"); }
