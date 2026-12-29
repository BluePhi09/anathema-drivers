/*-
 * Copyright (c) 2018 VMware, Inc.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 *   * Redistributions of source code must retain the above copyright
 *     notice, this list of conditions and the following disclaimer.
 *
 *   * Redistributions in binary form must reproduce the above copyright
 *     notice, this list of conditions and the following disclaimer in
 *     the documentation and/or other materials provided with the
 *     distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
 * "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
 * LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
 * A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
 * OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
 * SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
 * LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
 * OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * After FreeBSD's sys/dev/vmware/pvscsi/pvscsi.c, offered there as (BSD-2-Clause OR GPL-2.0) and taken here under
 * BSD-2-Clause. The changes are Copyright (c) 2026 the Anathema contributors, under the same licence.
 */
// The controller without any of macOS in it: rings, commands, what a completion means, and the way back from a command
// that doesn't come back. AnathemaPVSCSI.cpp puts it under IOSCSIParallelInterfaceController; tests/ puts it on a desk.
//
// The one rule: a command is given back only once the device can't touch its memory any more, and as done only if the
// device said so. Different from FreeBSD because of it: completions are checked before they are believed (each command
// has a number of its own, so a late answer to an old one is not taken for the new one in its place), a controller reset
// sets the rings up again and gives back what was under way, and stopping resets the controller.
#pragma once
#include "pvscsireg.h"

enum {
	PV_PAGE = 4096,
	PV_RING_PAGES = 8,                      // requests and completions, 256 of each, as FreeBSD has it
	PV_REQS = PV_RING_PAGES * PV_PAGE / 128,
	PV_CMPS = PV_RING_PAGES * PV_PAGE / 32,
	PV_MSGS = PV_PAGE / 128,
	PV_SLOTS = 128,                         // commands under way; always fewer than the rings hold
	PV_SG = PVSCSI_MAX_SG_ENTRIES_PER_SEGMENT,
	PV_SENSE = 252,
	PV_RINGS_BYTES = (1 + 2 * PV_RING_PAGES + 1) * PV_PAGE,
	PV_SENSE_ROOM = 256,
	PV_SLOTS_BYTES = PV_SLOTS * (PV_SG * 16 + PV_SENSE_ROOM),
	PV_TARGETS = 256,
	PV_HUNG = 4,
	PV_TRIES = 30,                          // so many seconds without a start until data disks are given up
};

enum PvWhat {
	PV_DONE,        // the disk answered: PvDone::scsi is its status, moved the bytes
	PV_RETRY,       // not carried out, may be sent again
	PV_NO_DEVICE,
	PV_TIMED_OUT,   // took too long and was taken back
	PV_LOST,        // was under way when the controller was reset
	PV_ERROR,
};

struct PvCmd {
	uint32_t target;
	uint8_t lun, cdbLen, tag;               // tag: 0x20 simple, 0x21 head of queue, 0x22 ordered
	uint8_t cdb[16];
	uint32_t flags;                         // PVSCSI_FLAG_CMD_DIR_*
	uint64_t bytes;
	uint32_t segments;                      // filled in at sg(slot)
};

struct PvDone {
	int slot;
	void *owner;
	PvWhat what;
	uint8_t scsi;
	uint16_t host;
	uint64_t moved;
	const uint8_t *sense;
	uint32_t senseLen;
};

// Which of the six base address registers is the first one of memory (not I/O ports, not empty)? -1: none.
int pvMemoryBar(const uint32_t bars[6]);

struct PvOS {
	void *ctx;
	uint32_t (*read)(void *, uint32_t reg);
	void (*write)(void *, uint32_t reg, uint32_t v);
	void (*lock)(void *);
	void (*unlock)(void *);
	void (*sleepMs)(void *, uint32_t);
	// Without the lock. done() must release() the slot, after it has what it needs of the sense data.
	void (*done)(void *, const PvDone &);
	void (*changed)(void *, uint32_t target, bool added);
	void (*master)(void *, bool on);        // may the device reach memory? Off once this returns
	// With the lock. The controller is gone or never comes up again; memory is out of its reach already.
	void (*lost)(void *);
	// With the lock. The controller answers but doesn't start after a reset: call revive() once a second while trying().
	void (*down)(void *);
	void (*hung)(void *, uint32_t target);  // this disk answered nothing PV_HUNG time-outs in a row
	void (*log)(void *, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

class Pvscsi {
public:
	// both blocks contiguous for the device, page-aligned, zeroed
	void init(const PvOS &os, void *rings, uint64_t ringsPA, void *slots, uint64_t slotsPA);

	bool bringUp(uint32_t ms);              // from any state; waits this long for a device that isn't there yet
	bool absent();                          // its registers read as ones: pulled out, or without power
	bool lose();                            // if absent: all commands given back, up() is false; in the gate
	void silence();                         // reset, no interrupts: before the first start and at the end
	bool start();                           // rings, messages; bus mastering must be on
	void enableInterrupts();
	void stop();                            // silence(), and give back what was under way
	uint32_t maxTargets() const { return fMaxTargets; }

	int take(void *owner);                  // a slot, or -1
	void release(int slot);
	struct pvscsi_sg_element *sg(int slot) { return fSG + (uint32_t)slot * PV_SG; }
	bool post(int slot, const PvCmd &c);    // false: not sent, the slot is still the caller's

	// These four from one thread at a time (in macOS: inside the work loop's gate).
	uint32_t service();                     // takes completions and messages; how many commands were finished
	bool recover(int slot, void *owner);    // the command took too long; false: it isn't under way (any more)
	bool taken(int slot, void *owner);      // has its slot but isn't sent yet
	bool revive();                          // one more try with a controller that didn't start; true: it runs
	bool waitIdle(uint32_t ms);
	bool flush(uint32_t ms);                // the caches of all disks written to since their last flush

	uint32_t busy() const { return __atomic_load_n(&fBusy, __ATOMIC_RELAXED); }
	bool trying() const { return __atomic_load_n(&fTries, __ATOMIC_RELAXED); }
	void keep() { __atomic_store_n(&fKeep, true, __ATOMIC_RELAXED); }       // the start disk is on it: never give up
	bool up() const { return __atomic_load_n(&fUp, __ATOMIC_RELAXED); }

	struct { uint64_t commands, strange, aborts, deviceResets, busResets, resets, flushes; } count;

private:
	enum State : uint8_t { FREE, TAKEN, POSTED, ENDED };
	struct Slot {
		void *owner;
		uint32_t serial, writes;
		uint64_t bytes;
		uint8_t target, op;
		State state;
		bool late, own;
	};
	PvOS os;
	struct pvscsi_rings_state *fState;
	struct pvscsi_ring_req_desc *fReq;
	struct pvscsi_ring_cmp_desc *fCmp;
	struct pvscsi_ring_msg_desc *fMsg;
	struct pvscsi_sg_element *fSG;
	uint8_t *fSense;
	uint64_t fRingsPA, fSlotsPA;
	Slot fSlot[PV_SLOTS];
	int16_t fFree[PV_SLOTS];
	uint32_t fFrees, fBusy, fMaxTargets, fSerial;
	uint32_t fReqProd, fCmpCons, fMsgCons;  // ours; the device's copies are written from them, never read back
	uint32_t fWrites[PV_TARGETS], fFlushed[PV_TARGETS], fHangSerial[PV_TARGETS];
	uint8_t fHangs[PV_TARGETS];
	bool fUp, fMessages, fBroken, fKeep;
	uint32_t fTries;                        // not 0: not up, but not given up either
	uint8_t fOwnEnd[PV_TARGETS];
	PvDone fAll[PV_SLOTS];                   // too large for a kernel stack

	void command(uint32_t cmd, const void *data, uint32_t bytes);
	bool setup();
	bool restart();
	void off();
	uint32_t endAll(bool dead = false);
	bool overdue(uint32_t target, uint32_t serial);
	uint64_t context(int slot) const { return (uint64_t)fSlot[slot].serial << 32 | (uint32_t)(slot + 1); }
	uint32_t collect(PvDone *out, uint32_t max);
	uint32_t collectLost(PvDone *out, uint32_t max, bool dead);
	bool judge(const struct pvscsi_ring_cmp_desc &e, PvDone &d);
	void hand(const PvDone *d, uint32_t n);
	void messages();
	bool gone(int slot, uint32_t serial, uint32_t ms);
	int ownOut(bool all);
	void freeSlot(int slot);
};
