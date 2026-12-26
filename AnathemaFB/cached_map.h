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
//  - Tables freed under the walk: xnu frees an emptied table when a 2 MB page is entered in its place, and tells no other
//    processor (pmap_x86_common.c, the superpage part of pmap_enter_options), so interrupts off here would not be enough:
//    the host can hold this processor between the look and the write for as long as it likes, and by then the page may be
//    anybody's. So the walk runs with every other processor stopped (mp_rendezvous_no_intrs). One stopped before xnu
//    cleared the upper entry has not freed the table yet, one stopped after it leaves a walk that finds nothing there.
//    The rendezvous gives up (panic) after four lock timeouts, 128 s with our loader's slto_us; xnu's own TLB flushes
//    have 32 s in the same VM.
//  - Another thread may unmap the range between two stretches (it can guess the address): each stretch walks anew from
//    CR3. The write is a compare-exchange from the entry just judged, because the processor's page walkers set accessed
//    and dirty whenever they like. An entry xnu holds locked (bit 52, PTE_LOCK) is waited for, not touched.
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

// M: cr3(), cr4(), pat(), physical read(addr), cas(addr, old, new), invlpg(va), touch(va), pause(), and alone(f): runs f
// once, here, while no other processor runs anything.
// One stretch inside one table, only inside alone(): at most `max` pages from va.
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
	// A new mapping takes one or two stops a table. A program that takes its pages away and gives them back meanwhile could
	// ask for one a page (262144 for 1 GB) in a call that can't be interrupted: it gets no more than this.
	uint32_t stops = 64 + 4 * (pages / 512 + 2);
	for (uint32_t tries = 0; r.pages < pages;) {
		uint32_t n = 0, left = pages - r.pages;
		uint64_t at = va + r.pages * 4096ull;
		uint32_t room = 512 - ((at >> 12) & 511);                                        // to the end of the table
		if (left > room) left = room;
		Step s = ODD;
		if (!stops--) { r.why = "it kept changing"; return r; }
		m.alone([&] { s = stretch(m, at, pa + r.pages * 4096ull, left, &n, &r.entry); });
		r.pages += n;
		if (s == OK) { tries = 0; continue; }
		if (n) tries = 0;
		if (s == ODD) { r.why = "an entry is not as expected"; return r; }
		if (++tries > 20) { r.why = s == BUSY ? "an entry stayed locked" : "a page didn't stay"; return r; }
		if (s == BUSY) { m.pause(); continue; }
		for (uint32_t i = n; i < left; i++)              // a read brings a page in; all at once, stopping everybody is dear
			if (!m.touch(at + i * 4096ull)) {
				if (i > n) break;                        // (the pages before it still get their turn)
				r.why = "a page can't be read";
				return r;
			}
	}
	return r;
}

}  // namespace cachedmap
