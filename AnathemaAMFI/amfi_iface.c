/*
 * AnathemaAMFI and the kernel's AMFI interface table (the table xnu's `amfi` global points at, libkern/amfi/amfi.c).
 *
 * The loader points `amfi` at its own table before macOS starts. With the loader's call log on (boot arg
 * anx_amfi_trace=1, tools/amfi_trace.c) that table is the log's, and this marks in its header the moment AnathemaAMFI
 * started, so every call is counted as before or after it.
 */
#include <mach/mach_types.h>
#include <libkern/libkern.h>
#include <string.h>

extern const void *amfi;

/* tools/amfi_trace.c's header, 0x800 after the table */
#define TRACE_HDR 0x800
#define TRACE_STARTED 36
#define TRACE_SEQ 40
#define TRACE_START_SEQ 48
#define TRACE_START_TSC 56

static uint64_t anx_rdtsc(void)
{
	uint32_t lo, hi;
	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return (uint64_t)hi << 32 | lo;
}

void anx_amfi_trace_started(void)
{
	unsigned char *h = (unsigned char *)amfi;
	if (!h || memcmp(h + TRACE_HDR, "ANXAMFITRACE1", 14) != 0)
		return;
	h += TRACE_HDR;
	uint64_t seq = __atomic_load_n((uint64_t *)(h + TRACE_SEQ), __ATOMIC_RELAXED);
	*(uint64_t *)(h + TRACE_START_SEQ) = seq;
	*(uint64_t *)(h + TRACE_START_TSC) = anx_rdtsc();
	__atomic_store_n((uint32_t *)(h + TRACE_STARTED), 1, __ATOMIC_RELEASE);
	printf("AnathemaAMFI: amfi call log: started after %llu calls through the interface\n", (unsigned long long)seq);
}
