// Host memory the device calls cached (RESOURCE_MAP_BLOB's answer), mapped cached for the calling task.
//
// Why page table entries: xnu can't be asked for it. Whatever cache mode IOKit's mapping names (kIOMapCopybackCache and
// all others end in the same place), pmap_enter_options ORs in pmap_get_cache_attributes(), and that is "not cacheable"
// for every page that isn't the kernel's own memory (osfmk/i386/pmap_common.c). The only other way there,
// pmap_set_cache_attributes, does nothing for such pages. On a Radeon host that is real, because KVM leaves the choice to
// the guest there (AMD64 manual volume 2, table 15-19: guest UC with host WB is UC): the processor wrote 7 to 10 MB/s into
// Metal's shared buffers and into Venus' command ring. Guest WB with host WB is WB, the type of the host's own mapping, so
// both sides stay coherent; Linux guests map these blobs the same way. Where KVM ignores the guest's type (Intel hosts)
// the changed bit means nothing.
//
// What is changed: PCD, in the 4 KB entries of the new mapping, before the client knows its address. An entry must be
// exactly what xnu makes for this mapping (present, writable, the program's, the expected page, PCD alone); anything else
// ends it there and stays as it is: slower, still right.
//  - Another thread may unmap the range meanwhile (it can guess the address). The write is a compare-exchange from the
//    entry just judged, so an entry xnu has removed is never put back; one xnu holds locked (bit 52, pmap_x86_common.c
//    PTE_LOCK) is waited for, not touched.
//  - The table itself belongs to the running task and goes with it, but for one case: xnu frees an emptied one when a
//    2 MB page is entered in its place. So each stretch is walked anew from CR3 with interrupts off, and even a table
//    given away in between only loses PCD in a word that equals the whole entry.
//  - The TLB: only this processor's entry is dropped. Another processor could hold an uncached one only if it touched
//    the address before the client was told it; that one reads and writes as every access did before this change
//    (uncached beside the host's cached mapping: coherent, 0 stale words measured), and xnu's unmap drops it everywhere.
//  - An entry xnu makes anew (after mprotect, in a forked child) is uncached again.
#pragma once
#include <stdint.h>

namespace cachedmap {

enum : uint64_t {
	P = 1, W = 2, U = 4, PWT = 8, PCD = 0x10, LARGE = 0x80, PAT = 0x80,       // (bit 7: PAT in a 4 KB entry, large above it)
	LOCKED = 1ull << 52, FRAME = 0x000ffffffffff000ull,
	CR4_LA57 = 1 << 12,
};
enum Step { OK, ABSENT, BUSY, ODD };

struct Result {
	uint32_t pages;                  // from the start of the mapping, cached now
	const char *why;                 // what ended it; nullptr: all done
	uint64_t entry;                  // the entry it ended at
};

// M: cr3(), cr4(), pat(), physical read(addr), cas(addr, old, new), invlpg(va), irqOff()/irqOn(state), touch(va), pause()
// One stretch inside one table, interrupts off: at most `max` pages from va.
template <class M> Step stretch(M &m, uint64_t va, uint64_t pa, uint32_t max, uint32_t *done, uint64_t *entry)
{
	uint64_t t = m.cr3();
	for (int shift = 39; shift > 12; shift -= 9) {
		uint64_t e = *entry = m.read((t & FRAME) + ((va >> shift) & 511) * 8);
		if (!(e & P)) return ABSENT;
		if (e & LARGE) return ODD;
		t = e;
	}
	uint32_t first = (va >> 12) & 511;
	for (uint32_t i = 0; i < max && first + i < 512; i++, (*done)++) {
		uint64_t at = (t & FRAME) + (first + i) * 8;
		for (int tries = 0;; tries++) {
			uint64_t e = *entry = m.read(at);
			if (!(e & P)) return ABSENT;
			if ((e & FRAME) != pa + i * 4096ull || !(e & W) || !(e & U)) return ODD;
			if (e & LOCKED) return BUSY;
			if (!(e & (PWT | PCD | PAT))) break;                    // is cached
			if ((e & (PWT | PCD | PAT)) != PCD) return ODD;
			if (m.cas(at, e, e & ~(uint64_t)PCD)) {
				m.invlpg(va + i * 4096ull);
				break;
			}
			if (tries == 8) return BUSY;                            // (accessed and dirty change by themselves)
		}
	}
	return OK;
}

template <class M> Result make(M &m, uint64_t va, uint64_t pa, uint32_t pages)
{
	Result r = {0, nullptr, 0};
	if (((va | pa) & 4095) || (m.cr4() & CR4_LA57) || (m.pat() & 7) != 6) {          // 6: write-back
		r.why = "page tables or memory types are not as expected";
		return r;
	}
	for (uint32_t tries = 0; r.pages < pages;) {
		uint32_t n = 0, left = pages - r.pages;
		uint64_t at = va + r.pages * 4096ull;
		auto irq = m.irqOff();
		Step s = stretch(m, at, pa + r.pages * 4096ull, left < 64 ? left : 64, &n, &r.entry);
		m.irqOn(irq);
		r.pages += n;
		if (s == OK) { tries = 0; continue; }
		if (n) tries = 0;
		at = va + r.pages * 4096ull;
		if (s == ODD) { r.why = "an entry is not as expected"; return r; }
		if (++tries > 20) { r.why = s == BUSY ? "an entry stayed locked" : "a page didn't stay"; return r; }
		if (s == BUSY) m.pause();
		else if (!m.touch(at)) { r.why = "a page can't be read"; return r; }             // a read brings it in
	}
	return r;
}

}  // namespace cachedmap
