/* os_host.h: SPDX-License-Identifier: BSD-3-Clause */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
extern size_t host_mem; extern int host_quiet; extern uint8_t host_cfg[4096]; extern const char *host_fw_dir;
extern unsigned host_logs; extern char host_last[512];	/* messages of the driver, and the last one */
extern const char *host_awaits; extern unsigned host_heard;	/* how many held this text */
void host_threads(void);
void host_settle(void);
extern volatile unsigned host_worker_nap;	/* us the driver's threads get no processor for after each wake-up */
/* the made-up card (test_pci.c): its registers are functions, and it finds the driver's memory by bus address only */
extern char host_bar[1 << 20]; extern volatile int host_kicked; extern int host_dma_fail; extern int host_mem_fail; extern __thread bool host_mem_spare; extern unsigned host_dma_blocks;
extern int host_master; extern void (*host_on_master)(int on);	/* may the card use the bus; called at each change */
int host_locked(void);					/* does this thread hold the card lock */
void *host_dma(uint64_t bus, size_t n);		/* NULL if any of it isn't memory the driver has now */
extern __thread void (*host_on_sleep)(void);	/* called when this thread sleeps, without the card lock */
