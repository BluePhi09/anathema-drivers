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
#include "pvscsi.h"
#include <string.h>

int pvMemoryBar(const uint32_t bars[6])
{
	for (int i = 0; i < 6; i++) {
		if (bars[i] & 1) continue;
		bool wide = (bars[i] & 6) == 4 && i < 5;	// 64 bits: the next register is the upper half
		if ((bars[i] & ~15u) || (wide && bars[i + 1])) return i;
	}
	return -1;
}

enum { SCSI_GOOD = 0, SCSI_BUSY = 8, SCSI_CHECK = 2, SCSI_FULL = 0x28, OP_SYNC_10 = 0x35, OP_SYNC_16 = 0x91 };
enum { BATCH = 16 };

static bool isRW(uint8_t op)
{
	switch (op) {
	case 0x08: case 0x28: case 0x88: case 0xa8:     // READ 6, 10, 16, 12
	case 0x0a: case 0x2a: case 0x8a: case 0xaa: return true;
	}
	return false;
}

// anything after which the disk's cache may hold what its medium doesn't
static bool isWrite(uint8_t op)
{
	switch (op) {
	case 0x0a: case 0x2a: case 0x8a: case 0xaa:
	case 0x2e: case 0x8e: case 0xae:                // WRITE AND VERIFY
	case 0x41: case 0x93: case 0x42: case 0x89: return true;       // WRITE SAME, UNMAP, COMPARE AND WRITE
	}
	return false;
}

void Pvscsi::init(const PvOS &o, void *rings, uint64_t ringsPA, void *slots, uint64_t slotsPA)
{
	memset((void *)this, 0, sizeof(*this));
	os = o;
	uint8_t *p = (uint8_t *)rings;
	fState = (struct pvscsi_rings_state *)p;
	fReq = (struct pvscsi_ring_req_desc *)(p + PV_PAGE);
	fCmp = (struct pvscsi_ring_cmp_desc *)(p + (1 + PV_RING_PAGES) * PV_PAGE);
	fMsg = (struct pvscsi_ring_msg_desc *)(p + (1 + 2 * PV_RING_PAGES) * PV_PAGE);
	fSG = (struct pvscsi_sg_element *)slots;
	fSense = (uint8_t *)slots + PV_SLOTS * PV_SG * sizeof(*fSG);
	fRingsPA = ringsPA; fSlotsPA = slotsPA;
	for (int i = 0; i < PV_SLOTS; i++) fFree[fFrees++] = (int16_t)(PV_SLOTS - 1 - i);
	fMaxTargets = 16;
}

void Pvscsi::command(uint32_t cmd, const void *data, uint32_t bytes)
{
	os.write(os.ctx, PVSCSI_REG_OFFSET_COMMAND, cmd);
	for (uint32_t i = 0; i < bytes; i += 4) {
		uint32_t w;                     // copied, not read through another type: clang -O2 sent an empty structure then
		memcpy(&w, (const uint8_t *)data + i, 4);
		os.write(os.ctx, PVSCSI_REG_OFFSET_COMMAND_DATA, w);
	}
}

void Pvscsi::silence()
{
	os.write(os.ctx, PVSCSI_REG_OFFSET_INTR_MASK, 0);
	command(PVSCSI_CMD_ADAPTER_RESET, NULL, 0);
	(void)os.read(os.ctx, PVSCSI_REG_OFFSET_INTR_STATUS);   // the reset has reached the device once this is answered
	os.write(os.ctx, PVSCSI_REG_OFFSET_INTR_STATUS, PVSCSI_INTR_ALL_SUPPORTED);
}

// after a reset, with the lock or before anybody else is there
bool Pvscsi::setup()
{
	memset(fState, 0, PV_RINGS_BYTES);
	fReqProd = fCmpCons = fMsgCons = 0;
	fBroken = false;

	struct pvscsi_cmd_desc_setup_rings r;
	memset(&r, 0, sizeof(r));
	uint64_t ppn = fRingsPA / PV_PAGE;
	r.rings_state_ppn = ppn;
	r.req_ring_num_pages = r.cmp_ring_num_pages = PV_RING_PAGES;
	for (uint32_t i = 0; i < PV_RING_PAGES; i++) {
		r.req_ring_ppns[i] = ppn + 1 + i;
		r.cmp_ring_ppns[i] = ppn + 1 + PV_RING_PAGES + i;
	}
	command(PVSCSI_CMD_SETUP_RINGS, &r, sizeof(r));
	(void)os.read(os.ctx, PVSCSI_REG_OFFSET_COMMAND_STATUS);
	// The device writes down how large it takes the rings to be. That is also the proof that it reaches our memory.
	uint32_t rq = __atomic_load_n(&fState->req_num_entries_log2, __ATOMIC_ACQUIRE), cq = fState->cmp_num_entries_log2;
	if (rq >= 32 || cq >= 32 || 1u << rq != PV_REQS || 1u << cq != PV_CMPS) {
		if (fTries < 3) os.log(os.ctx, "the controller didn't take the rings (2^%u requests, 2^%u completions)", rq, cq);
		return false;
	}

	os.write(os.ctx, PVSCSI_REG_OFFSET_COMMAND, PVSCSI_CMD_SETUP_MSG_RING);
	fMessages = os.read(os.ctx, PVSCSI_REG_OFFSET_COMMAND_STATUS) != 0xffffffff;
	if (fMessages) {
		struct pvscsi_cmd_desc_setup_msg_ring m;
		memset(&m, 0, sizeof(m));
		m.num_pages = 1;
		m.ring_ppns[0] = ppn + 1 + 2 * PV_RING_PAGES;
		command(PVSCSI_CMD_SETUP_MSG_RING, &m, sizeof(m));
		(void)os.read(os.ctx, PVSCSI_REG_OFFSET_COMMAND_STATUS);
		fMessages = fState->msg_num_entries_log2 < 32 && 1u << fState->msg_num_entries_log2 == PV_MSGS;
	}
	return true;
}

// Only the lowest four bits of this register exist, so ones are no answer of the device's. Three times: a single bad
// read must cost nobody the disks.
bool Pvscsi::absent()
{
	for (int i = 0; i < 3; i++) if (os.read(os.ctx, PVSCSI_REG_OFFSET_INTR_STATUS) != 0xffffffff) return false;
	return true;
}

// After sleep a device can take a while until it answers, and its first try can fail.
bool Pvscsi::bringUp(uint32_t ms)
{
	for (uint32_t t = 0; t < ms && absent(); t += 10) os.sleepMs(os.ctx, 10);
	for (int i = 0; i < 2 && !absent(); i++) {
		silence();
		os.master(os.ctx, true);        // it writes into the rings while it takes them; the reset made it forget all others
		if (start()) return true;
		os.master(os.ctx, false);
		os.sleepMs(os.ctx, 100);
	}
	return false;
}

bool Pvscsi::lose()
{
	os.lock(os.ctx);
	if ((!fUp && !fTries) || !absent()) { os.unlock(os.ctx); return false; }
	os.log(os.ctx, "the controller is gone, %u commands under way", fBusy);
	__atomic_store_n(&fUp, false, __ATOMIC_RELAXED);
	__atomic_store_n(&fTries, 0, __ATOMIC_RELAXED);
	os.master(os.ctx, false);
	uint32_t n = endAll(true);
	os.lost(os.ctx);
	os.unlock(os.ctx);
	hand(fAll, n);
	return true;
}

bool Pvscsi::start()
{
	os.lock(os.ctx);
	silence();
	bool ok = setup();
	if (ok) {
		command(PVSCSI_CMD_GET_MAX_TARGETS, NULL, 0);
		uint32_t n = os.read(os.ctx, PVSCSI_REG_OFFSET_COMMAND_STATUS);
		fMaxTargets = n == 0xffffffff || !n ? 16 : n > PV_TARGETS ? (uint32_t)PV_TARGETS : n;
	} else silence();
	__atomic_store_n(&fUp, ok, __ATOMIC_RELAXED);
	os.unlock(os.ctx);
	return ok;
}

void Pvscsi::enableInterrupts()
{
	os.write(os.ctx, PVSCSI_REG_OFFSET_INTR_MASK,
	    PVSCSI_INTR_CMPL_MASK | (fMessages ? PVSCSI_INTR_MSG_MASK : 0));
}

int Pvscsi::take(void *owner)
{
	os.lock(os.ctx);
	int s = -1;
	if ((fUp || (fTries && owner)) && fFrees) {
		s = fFree[--fFrees];
		Slot &t = fSlot[s];
		t.owner = owner; t.state = TAKEN; t.late = t.own = false;
		t.serial = ++fSerial;
	}
	os.unlock(os.ctx);
	return s;
}

void Pvscsi::freeSlot(int s)
{
	fSlot[s].state = FREE; fSlot[s].owner = NULL;
	fFree[fFrees++] = (int16_t)s;
}

void Pvscsi::release(int s)
{
	os.lock(os.ctx);
	if (fSlot[s].state == TAKEN || fSlot[s].state == ENDED) freeSlot(s);
	os.unlock(os.ctx);
}

bool Pvscsi::post(int s, const PvCmd &c)
{
	if (c.cdbLen > 16 || c.target >= PV_TARGETS || c.segments > PV_SG || (c.bytes && !c.segments)) return false;
	os.lock(os.ctx);
	Slot &t = fSlot[s];
	if (((!fUp || fBroken) && !fTries) || t.state != TAKEN) {
		os.unlock(os.ctx);
		return false;
	}
	// There is always room: a command keeps its slot until its answer is read, and both rings hold more than PV_SLOTS.
	// (FreeBSD compares the two rings' counters; one answer too many from the device and that says "full" for ever.)
	static_assert(PV_SLOTS < PV_REQS && PV_SLOTS < PV_CMPS, "");
	struct pvscsi_ring_req_desc *e = &fReq[fReqProd % PV_REQS];
	memset(e, 0, sizeof(*e));
	e->context = context(s);
	e->flags = c.flags;
	if (c.segments == 1) {
		e->data_addr = sg(s)->addr;
	} else if (c.segments) {
		e->flags |= PVSCSI_FLAG_CMD_WITH_SG_LIST;
		e->data_addr = fSlotsPA + (uint64_t)s * PV_SG * sizeof(*fSG);
	}
	e->data_len = c.bytes;
	e->sense_addr = fSlotsPA + PV_SLOTS * PV_SG * sizeof(*fSG) + (uint64_t)s * PV_SENSE_ROOM;
	e->sense_len = PV_SENSE;
	memset(fSense + s * PV_SENSE_ROOM, 0, PV_SENSE_ROOM);
	memcpy(e->cdb, c.cdb, c.cdbLen);
	e->cdb_len = c.cdbLen;
	e->lun[1] = c.lun;
	e->tag = c.tag;
	e->target = (uint8_t)c.target;

	t.bytes = c.bytes; t.target = (uint8_t)c.target; t.op = c.cdb[0];
	t.writes = fWrites[c.target];           // what a flush sent now covers: only writes the disk has finished
	t.state = POSTED;
	__atomic_store_n(&fBusy, fBusy + 1, __ATOMIC_RELAXED);
	count.commands++;
	if (fTries) { os.unlock(os.ctx); return true; } // waits with the others and comes back once the controller runs, to be sent again
	__atomic_store_n(&fState->req_prod_idx, ++fReqProd, __ATOMIC_RELEASE);
	// With the lock: a reset can't come between the ring and the bell.
	os.write(os.ctx, isRW(c.cdb[0]) ? PVSCSI_REG_OFFSET_KICK_RW_IO : PVSCSI_REG_OFFSET_KICK_NON_RW_IO, 0);
	os.unlock(os.ctx);
	return true;
}

// A completion becomes an answer. false: it isn't about anything that is under way.
bool Pvscsi::judge(const struct pvscsi_ring_cmp_desc &e, PvDone &d)
{
	uint32_t s = (uint32_t)e.context - 1;
	if (s >= PV_SLOTS || fSlot[s].state != POSTED || e.context != context((int)s)) return false;
	Slot &t = fSlot[s];
	memset(&d, 0, sizeof(d));
	d.slot = (int)s; d.owner = t.owner; d.scsi = (uint8_t)e.scsi_status; d.host = e.host_status;
	d.sense = fSense + s * PV_SENSE_ROOM;
	d.moved = e.data_len < t.bytes ? e.data_len : t.bytes;

	switch (e.host_status) {
	case BTSTAT_SUCCESS:
	case BTSTAT_LINKED_COMMAND_COMPLETED:
	case BTSTAT_LINKED_COMMAND_COMPLETED_WITH_FLAG:
		d.what = PV_DONE;
		// FreeBSD doesn't believe the count when all went well, and takes it for the whole. A count of its own
		// that says less is believed here: better to read a block again than to miss one.
		if (d.scsi == SCSI_GOOD && !e.data_len) d.moved = t.bytes;
		break;
	case BTSTAT_DATA_UNDERRUN:
		d.what = PV_DONE;
		break;
	case BTSTAT_DATARUN: {
		// The disk refused the command, so no data came, which the controller calls a data error (QEMU does, for a
		// read past the end). The disk's reason says more. Only a real one: keys 0 and 1 would read as success.
		bool fixed = (d.sense[0] & 0x7e) == 0x70, desc = (d.sense[0] & 0x7e) == 0x72;
		uint8_t key = (fixed ? d.sense[2] : d.sense[1]) & 15;
		d.what = d.scsi == SCSI_CHECK && e.sense_len >= 8 && (fixed || desc) && key > 1 ? PV_DONE : PV_ERROR;
		d.moved = 0;
		break;
	}
	case BTSTAT_SELTIMEO: d.what = PV_NO_DEVICE; break;
	case BTSTAT_ABORTQUEUE:
	case BTSTAT_HATIMEOUT:
	case BTSTAT_NORESPONSE:
	case BTSTAT_SENTRST:
	case BTSTAT_RECVRST:
	case BTSTAT_BUSRESET: d.what = PV_RETRY; break;
	default: d.what = PV_ERROR; break;
	}
	if (d.what == PV_DONE && (d.scsi == SCSI_BUSY || d.scsi == SCSI_FULL)) d.what = PV_RETRY;
	if (d.what == PV_DONE && d.scsi == SCSI_CHECK) d.senseLen = e.sense_len < PV_SENSE ? e.sense_len : (uint32_t)PV_SENSE;
	if (d.what != PV_DONE) d.moved = 0;
	if (t.late && d.what != PV_DONE && d.what != PV_NO_DEVICE) d.what = PV_TIMED_OUT;

	if (isWrite(t.op)) fWrites[t.target]++; // failed ones too: a part may be in the cache
	if (d.what == PV_DONE) fHangs[t.target] = 0;
	if ((t.op == OP_SYNC_10 || t.op == OP_SYNC_16) && d.what == PV_DONE && d.scsi == SCSI_GOOD) {
		fFlushed[t.target] = t.writes;
		count.flushes++;
	}
	t.state = ENDED;
	__atomic_store_n(&fBusy, fBusy - 1, __ATOMIC_RELAXED);
	return true;
}

// with the lock
uint32_t Pvscsi::collect(PvDone *out, uint32_t max)
{
	uint32_t n = 0, prod = __atomic_load_n(&fState->cmp_prod_idx, __ATOMIC_ACQUIRE);
	if (prod - fCmpCons > PV_CMPS) {
		if (!fBroken) os.log(os.ctx, "completion ring out of bounds (%u, %u)", prod, fCmpCons);
		fBroken = true;
		return 0;
	}
	while (fCmpCons != prod && n < max) {
		struct pvscsi_ring_cmp_desc e = fCmp[fCmpCons % PV_CMPS];
		fCmpCons++;
		if (judge(e, out[n])) n++;
		else if (++count.strange <= 5)
			os.log(os.ctx, "a completion for nothing that is under way: %llx", (unsigned long long)e.context);
	}
	__atomic_store_n(&fState->cmp_cons_idx, fCmpCons, __ATOMIC_RELEASE);
	return n;
}

// with the lock, after a reset: the device has forgotten these
uint32_t Pvscsi::collectLost(PvDone *out, uint32_t max, bool dead)
{
	uint32_t n = 0;
	for (int s = 0; s < PV_SLOTS && n < max; s++) {
		Slot &t = fSlot[s];
		if (t.state != POSTED) continue;
		PvDone &d = out[n++];
		memset(&d, 0, sizeof(d));
		d.slot = s; d.owner = t.owner; d.what = dead ? PV_NO_DEVICE : t.late ? PV_TIMED_OUT : PV_LOST;
		if (isWrite(t.op)) fWrites[t.target]++;
		t.state = ENDED;
		__atomic_store_n(&fBusy, fBusy - 1, __ATOMIC_RELAXED);
	}
	return n;
}

void Pvscsi::hand(const PvDone *d, uint32_t n)
{
	for (uint32_t i = 0; i < n; i++) {
		if (fSlot[d[i].slot].own) {
			if (d[i].what != PV_LOST && d[i].what != PV_RETRY) fOwnEnd[fSlot[d[i].slot].target] = 1;        // the disk's own answer, or its own silence
			release(d[i].slot);
		} else os.done(os.ctx, d[i]);
	}
}

void Pvscsi::messages()
{
	struct { uint32_t target; bool added; } m[PV_MSGS];
	uint32_t n = 0, all = 0;
	os.lock(os.ctx);
	if (fUp && fMessages) {
		uint32_t prod = __atomic_load_n(&fState->msg_prod_idx, __ATOMIC_ACQUIRE);
		if (prod - fMsgCons > PV_MSGS) {        // messages were lost: go on from here, and look at every place
			fMsgCons = prod; all = fMaxTargets;
			__atomic_store_n(&fState->msg_cons_idx, fMsgCons, __ATOMIC_RELEASE);
		} else {
			for (; fMsgCons != prod; fMsgCons++) {
				struct pvscsi_ring_msg_dev_status_changed e;
				memcpy(&e, &fMsg[fMsgCons % PV_MSGS], sizeof(e));
				if (e.type > PVSCSI_MSG_DEV_REMOVED || e.bus || e.lun[1] || e.target >= fMaxTargets) continue;
				m[n].target = e.target; m[n++].added = e.type == PVSCSI_MSG_DEV_ADDED;
			}
			__atomic_store_n(&fState->msg_cons_idx, fMsgCons, __ATOMIC_RELEASE);
		}
	}
	os.unlock(os.ctx);
	for (uint32_t i = 0; i < n; i++) os.changed(os.ctx, m[i].target, m[i].added);
	for (uint32_t i = 0; i < all; i++) os.changed(os.ctx, i, true);
}

uint32_t Pvscsi::service()
{
	PvDone d[BATCH];
	uint32_t all = 0, n;
	bool broken;
	do {
		os.lock(os.ctx);
		n = fUp ? collect(d, BATCH) : 0;
		broken = fUp && fBroken;
		os.unlock(os.ctx);
		hand(d, n);
		all += n;
	} while (n == BATCH);
	if (broken) (void)restart();
	else messages();
	return all;
}

// With the lock, after silence(): the last answers from before the reset still count, all else is lost. Into fAll.
uint32_t Pvscsi::endAll(bool dead)
{
	uint32_t n = fBroken ? 0 : collect(fAll, PV_SLOTS);
	return n + collectLost(fAll + n, PV_SLOTS - n, dead);
}

// The controller starts anew; if it can't, revive() goes on trying. Nothing is handed back before it runs again: whoever gets a command back sends the next.
bool Pvscsi::restart()
{
	os.lock(os.ctx);
	if (!fUp) { os.unlock(os.ctx); return false; }
	os.log(os.ctx, "controller reset, %u commands under way", fBusy);
	count.resets++;
	silence();
	uint32_t n = fBroken ? 0 : collect(fAll, PV_SLOTS);     // setup() clears the ring
	bool ok = setup();
	for (int i = 0; i < 2 && !ok; i++) { silence(); ok = setup(); }         // one bad try must cost nobody the disks
	__atomic_store_n(&fUp, ok, __ATOMIC_RELAXED);
	if (ok) enableInterrupts();
	else off();
	if (ok) n += collectLost(fAll + n, PV_SLOTS - n, false);
	else if (!absent()) {
		os.log(os.ctx, "the controller doesn't start, %u commands wait for it", fBusy);
		__atomic_store_n(&fTries, 1, __ATOMIC_RELAXED);
		os.down(os.ctx);
	} else {
		n += collectLost(fAll + n, PV_SLOTS - n, true);
		os.lost(os.ctx);
	}
	os.unlock(os.ctx);
	hand(fAll, n);
	return ok;
}

// With the lock. It didn't take the reset, perhaps: keep it from our memory. Its ring's contents mean nothing from here on.
void Pvscsi::off()
{
	silence();
	os.master(os.ctx, false);
	fBroken = true;
}

// Without its start disk macOS is dead, so a controller that still answers is tried again and again, once a second.
// Commands wait meanwhile, those sent now too: an error each would use up the few times the system asks again.
bool Pvscsi::revive()
{
	if (lose()) return false;
	os.lock(os.ctx);
	if (!fTries) { os.unlock(os.ctx); return fUp; }
	silence();
	os.master(os.ctx, true);
	bool ok = setup();
	if (!ok) {
		off();
		__atomic_store_n(&fTries, fTries + 1, __ATOMIC_RELAXED);
		if (fTries <= PV_TRIES || __atomic_load_n(&fKeep, __ATOMIC_RELAXED)) { os.unlock(os.ctx); return false; }
	}
	os.log(os.ctx, ok ? "the controller runs again, %u commands waited" : "the controller never started again, %u commands waited", fBusy);
	__atomic_store_n(&fTries, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&fUp, ok, __ATOMIC_RELAXED);
	if (ok) enableInterrupts();
	else os.lost(os.ctx);
	uint32_t n = collectLost(fAll, PV_SLOTS, !ok);
	os.unlock(os.ctx);
	hand(fAll, n);
	return ok;
}

void Pvscsi::stop()
{
	os.lock(os.ctx);
	bool was = fUp || fTries;
	__atomic_store_n(&fUp, false, __ATOMIC_RELAXED);
	__atomic_store_n(&fTries, 0, __ATOMIC_RELAXED);
	silence();
	os.master(os.ctx, false);
	uint32_t n = was ? endAll() : 0;
	os.unlock(os.ctx);
	hand(fAll, n);
}

bool Pvscsi::gone(int s, uint32_t serial, uint32_t ms)
{
	for (uint32_t t = 0;; t++) {
		(void)service();
		os.lock(os.ctx);
		bool there = fSlot[s].state == POSTED && fSlot[s].serial == serial;
		os.unlock(os.ctx);
		if (!there || lose()) return true;
		if (t >= ms) return false;
		os.sleepMs(os.ctx, 1);
	}
}

// With the lock. Commands sent together run out of time together: only one sent after the last count is a new one.
bool Pvscsi::overdue(uint32_t target, uint32_t serial)
{
	if (fHangs[target] && (int32_t)(serial - fHangSerial[target]) <= 0) return false;
	fHangSerial[target] = fSerial;
	if (fHangs[target] <= PV_HUNG) fHangs[target]++;
	return fHangs[target] == PV_HUNG;
}

// First the one command, then its disk, then the bus, then the controller. Never given back before the device let go.
bool Pvscsi::recover(int s, void *owner)
{
	(void)service();                        // the answer may be there and only its interrupt missing
	if (lose()) return true;
	os.lock(os.ctx);
	Slot &t = fSlot[s];
	if (!fUp || t.state != POSTED || t.owner != owner) { os.unlock(os.ctx); return false; }
	t.late = true;
	uint32_t serial = t.serial, target = t.target;
	bool hung = overdue(target, serial);
	os.log(os.ctx, "target %u: command %02x took too long, taking it back", target, t.op);
	struct pvscsi_cmd_desc_abort_cmd a;
	memset(&a, 0, sizeof(a));
	a.context = context(s); a.target = target;
	count.aborts++;
	command(PVSCSI_CMD_ABORT_CMD, &a, sizeof(a));
	os.unlock(os.ctx);
	if (hung) { os.log(os.ctx, "target %u: answers nothing any more, given up", target); os.hung(os.ctx, target); }
	if (gone(s, serial, 1000)) return true;

	os.lock(os.ctx);
	struct pvscsi_cmd_desc_reset_device r;
	memset(&r, 0, sizeof(r));
	r.target = target;
	count.deviceResets++;
	os.log(os.ctx, "target %u: reset", target);
	command(PVSCSI_CMD_RESET_DEVICE, &r, sizeof(r));
	os.unlock(os.ctx);
	if (gone(s, serial, 2000)) return true;

	os.lock(os.ctx);
	count.busResets++;
	os.log(os.ctx, "bus reset");
	command(PVSCSI_CMD_RESET_BUS, NULL, 0);
	os.unlock(os.ctx);
	if (gone(s, serial, 2000)) return true;
	(void)restart();
	return true;
}

bool Pvscsi::taken(int s, void *owner)
{
	os.lock(os.ctx);
	bool r = s >= 0 && s < PV_SLOTS && fSlot[s].state == TAKEN && fSlot[s].owner == owner;
	os.unlock(os.ctx);
	return r;
}

bool Pvscsi::waitIdle(uint32_t ms)
{
	for (uint32_t t = 0;; t++) {
		(void)service();
		if (trying() && t % 1000 == 0) (void)revive();
		if (!busy() || lose()) return true;
		if (t >= ms) return false;
		os.sleepMs(os.ctx, 1);
	}
}

// All disks at once: before sleep, disks that hang mustn't add up. One that lost its flush to the reset for another is asked again.
bool Pvscsi::flush(uint32_t ms)
{
	if (trying()) (void)revive();
	uint8_t tries[PV_TARGETS] = {};
	for (;;) {
		bool sent = false;
		os.lock(os.ctx);
		memset(fOwnEnd, 0, sizeof(fOwnEnd));
		os.unlock(os.ctx);
		for (uint32_t target = 0; target < PV_TARGETS; target++) {
			if (fWrites[target] == fFlushed[target] || tries[target] >= 2) continue;
			int s = take(NULL);
			if (s < 0) break;               // no more at once; or the controller is off
			PvCmd c;
			memset(&c, 0, sizeof(c));
			c.target = target; c.cdbLen = 10; c.cdb[0] = OP_SYNC_10; c.tag = 0x20; c.flags = PVSCSI_FLAG_CMD_DIR_NONE;
			fSlot[s].own = true;
			if (!post(s, c)) { release(s); break; }
			tries[target]++; sent = true;
		}
		if (!sent) break;
		// one given up is asked too, it may have written data in its cache, but not for long at every sleep
		for (uint32_t t = 0;; t++) {
			(void)service();
			if (ownOut(t < ms / 10) < 0 || lose() || t >= ms) break;
			os.sleepMs(os.ctx, 1);
		}
		for (int s; up() && (s = ownOut(true)) >= 0;) (void)recover(s, NULL);
		for (uint32_t target = 0; target < PV_TARGETS; target++) if (fOwnEnd[target]) tries[target] = 2;
	}
	bool ok = true;
	for (uint32_t target = 0; target < PV_TARGETS; target++)
		if (fWrites[target] != fFlushed[target]) { os.log(os.ctx, "target %u: the last flush failed", target); ok = false; }
	return ok;
}

// a command of our own the device still has, or -1; not all = none of a disk given up
int Pvscsi::ownOut(bool all)
{
	int r = -1;
	os.lock(os.ctx);
	for (int s = 0; s < PV_SLOTS && r < 0; s++) if (fSlot[s].state == POSTED && fSlot[s].own && (all || fHangs[fSlot[s].target] < PV_HUNG)) r = s;
	os.unlock(os.ctx);
	return r;
}
