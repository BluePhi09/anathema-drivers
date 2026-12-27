// SPDX-License-Identifier: MIT
// Reading a card's memory. It is not cached, so every load goes to the card and back, however little it asks for, and xnu's
// memcpy is `rep movsb`: one trip a byte, half a second for a small screen while nobody may draw. MOVNTDQA fetches 64 bytes a
// trip from write-combined memory.
#pragma once
#include <stdint.h>
#include <stddef.h>

// `n` a multiple of 16, `from` on 16. Uses xmm0 to xmm3 and puts them back: the compiler does not know of it.
static inline void cardStream(uint8_t *to, const uint8_t *from, size_t n)
{
	uint8_t keep[64];
#ifdef KERNEL
	// The registers belong to whatever program ran last, and xnu lets the kernel trap on them (CR0.TS): nobody may come between.
	uint64_t flags, cr0;
	__asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
	__asm__ volatile("movq %%cr0, %0" : "=r"(cr0));
	if (cr0 & 8) __asm__ volatile("clts");
#endif
	__asm__ volatile(
		"movdqu %%xmm0, (%3); movdqu %%xmm1, 16(%3); movdqu %%xmm2, 32(%3); movdqu %%xmm3, 48(%3)\n"
		"1: cmpq $64, %2; jb 2f\n"
		"movntdqa (%1), %%xmm0; movntdqa 16(%1), %%xmm1; movntdqa 32(%1), %%xmm2; movntdqa 48(%1), %%xmm3\n"
		"movdqu %%xmm0, (%0); movdqu %%xmm1, 16(%0); movdqu %%xmm2, 32(%0); movdqu %%xmm3, 48(%0)\n"
		"addq $64, %0; addq $64, %1; subq $64, %2; jmp 1b\n"
		"2: testq %2, %2; jz 3f\n"
		"movntdqa (%1), %%xmm0; movdqu %%xmm0, (%0)\n"
		"addq $16, %0; addq $16, %1; subq $16, %2; jmp 2b\n"
		"3: movdqu (%3), %%xmm0; movdqu 16(%3), %%xmm1; movdqu 32(%3), %%xmm2; movdqu 48(%3), %%xmm3\n"
		: "+r"(to), "+r"(from), "+r"(n) : "r"(keep) : "memory", "cc");
#ifdef KERNEL
	if (cr0 & 8) __asm__ volatile("movq %0, %%cr0" :: "r"(cr0));
	__asm__ volatile("pushq %0; popfq" :: "r"(flags) : "memory", "cc");
#endif
}

// Whole pixels: `from`, `to` and `n` on 4. `to` must be wired memory: with interrupts off a page fault is a panic. The card's
// pages are touched first for the same reason. In short stretches, interrupts wait for each.
static inline void cardRead(void *dst, const void *src, size_t n)
{
	uint8_t *to = (uint8_t *)dst;
	const uint8_t *from = (const uint8_t *)src;
	__asm__ volatile("mfence" ::: "memory");     // such loads may pass earlier stores
	while (n) {
		size_t part = 1024 - ((uintptr_t)from & 1023);       // never over the end of a page
		if (part > n) part = n;
		*(uint32_t *)to = *(const volatile uint32_t *)from;
		size_t done = 0;
		while (done < part && ((uintptr_t)(from + done) & 15)) { *(uint32_t *)(to + done) = *(const volatile uint32_t *)(from + done); done += 4; }
		const size_t many = (part - done) & ~(size_t)15;
		if (many) cardStream(to + done, from + done, many);
		for (done += many; done < part; done += 4) *(uint32_t *)(to + done) = *(const volatile uint32_t *)(from + done);
		to += part; from += part; n -= part;
	}
}
