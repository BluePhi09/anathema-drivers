/*
 * nvos.h: shared by the files that implement NVIDIA's OS interface on macOS (built with NVIDIA's headers).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef NVCLEAN_NVOS_H
#define NVCLEAN_NVOS_H

#include "nvtypes.h"
#include "nvstatus.h"
#include "os-interface.h"
#include "nv.h"
#include "nv-firmware.h"
#include "../mk.h"

/* The per-GPU state; nv_state_t comes first so RM's nv_state_t * is also ours. */
typedef struct nvc_dev {
    nv_state_t nv;
    nvc_gpu_desc desc;
    struct os_work_queue *queue;    /* nv->queue: RM's per-GPU work items */
    mk_timer *rc_timer;             /* robust-channel watchdog, 1 s */
    int rc_running;
    NvU32 dma_bits;
    int started;                    /* rm_init_adapter succeeded */
    int private_state;              /* rm_init_private_state succeeded */
    int dynamic_power;              /* rm_init_dynamic_power_management was called */
    int event_locks;
    int bar1_ok;                    /* check.c: CPU writes to video memory through BAR1 read back (or untested) */
} nvc_dev;

extern nvc_dev *nvc_the_dev;        /* the one GPU this version drives */
extern struct os_work_queue *nvc_global_queue;
extern NvU32 nvc_rm_debug_level;

struct os_work_queue *nvc_work_queue_create(const char *name);
int nvc_work_queue_destroy(struct os_work_queue *q);    /* -1: an item never ended; queue and thread stay */

/* check.c */
void nvc_rmapi_op(void *ops);                       /* the RM API for kernel clients, traced op by op */
void nvc_note_map(NvU64 phys, NvU64 size, void *va); /* os_map_kernel_space: RM mapped part of BAR1/BAR3 */
void nvc_note_unmap(void *va);
void nvc_check_before_start(nvc_dev *d);            /* BAR1 binding and fault registers; clears an old fault */
void nvc_check_adapter_done(nvc_dev *d);            /* the same registers right after rm_init_adapter */
void nvc_check_after_start(nvc_dev *d);             /* registers, RM's BAR mappings and the BAR1 test */
int nvc_boot_screen_mapped(const nvc_dev *d);       /* BAR1 as RM maps it still reaches the boot screen */
void nvc_console_access(int on);                    /* os_disable_console_access / os_enable_console_access */

/* check.c: numbered steps of the display start */
void nvc_steps_begin(void);                         /* reads nvc_pause and nvc_stop; numbering starts at the VT save */
void nvc_steps_end(void);                           /* no more pauses and no more refusals */
int nvc_steps_stage(const char *name);              /* a stage as a step; 1: stop here (nvc_stop was reached) */

void nvc_steps_on(void);                            /* nvc_mock: numbering from now, without RM's VT switch */
int nvc_pramin_open(const nvc_gpu_desc *g);         /* video memory through BAR0's PRAMIN window, for mock.c */
NvU32 nvc_pramin_rd32(NvU64 fb);
void nvc_pramin_close(void);

/* mock.c: nvc_mock=1, the test hook for a mock PCI device without GSP or display engine; off by default */
int nvc_mock(void);
int nvc_mock_injected(const char *stage);           /* that stage was named for injection (no log line) */
int nvc_mock_at(const char *stage);                 /* nvc_mock_fail / nvc_mock_hang: 1 = this stage fails */
unsigned nvc_mock_offsets(NvU64 size, NvU64 extra, NvU64 *out, unsigned max);
void nvc_mock_bar1_test(nvc_dev *d);                /* sets d->bar1_ok */
int nvc_mock_display_start(nvc_display *out);       /* kms.c */

/* gpu.c: the start's time limit, and the way back to the boot screen */
int nvc_card_gone(const nvc_gpu_desc *desc);       /* PMC_BOOT_0 reads all-ones: recorded once */
/* card.c: a register read that gets no answer, and whether the card is still there */
void nvc_card_watch_begin(const nvc_gpu_desc *desc);
int nvc_card_here(void);                            /* before an access; waits while the card is in doubt; 0: it is gone */
NvU32 nvc_card_read(volatile void *p, int bytes, NvU32 reg);
NvU32 nvc_card_ask(void);                           /* PMC_BOOT_0 now; all ones only when the card is gone */
NvU32 nvc_card_id(void);                            /* PMC_BOOT_0 at the start; 0: not known */
void nvc_card_figures(int at_once);
NvU32 nvc_gsp_answers(void);                        /* perf.c: 0, or RM's word for "no answer" */
int nvc_sync_lines(void);                           /* MK_SYNC_*: which trace lines the start waits for */
int nvc_start_late(void);                           /* 1: the limit passed; drawing was released without us */
/* perf.c: 1 on mains power, 0 on battery; notes that RM wants to know, so that nvc_power_watch follows it */
NvU32 nvc_power_asked(void);
int nvc_bar1_taken(void);                           /* 1: BAR1 went back to physical mode under a running RM */
int nvc_start_done(void);                           /* stops the limit; 0 if it already passed */
void nvc_display_failed(void);                      /* after nvc_display_stop: BAR1 physical, drawing released */

/* pm.c: a system sleep that keeps RM and its clients. Everybody else's way into RM leads through this gate (it lies in accel.c) */
#include "cardgate.h"
extern struct nvc_gate nvc_card_gate;
static inline void nvc_gate_nap(unsigned ms) { mk_sleep_ms(ms); }
#define nvc_card_enter() nvc_gate_enter(&nvc_card_gate, 1, nvc_gate_nap)
#define nvc_card_leave() nvc_gate_leave(&nvc_card_gate)
int nvc_accel_drain(NvU32 ms);                      /* accel.c: how many channels still had work after so long; the gate is shut */
int nvc_display_rest(void);                         /* kms.c. 0: NVKMS has given its channels back */
int nvc_display_wake(void);                         /* 0: NVKMS runs again; a screen that can't be lit is looked for by plugWatch */
void nvc_display_lost(void);
int nvc_gpu_quiet(void);                            /* gpu.c: no interrupt, timer or work item. 0: none is left */
void nvc_gpu_listen(void);
NvU32 nvc_gsp_ask(void);                            /* perf.c: nvc_gsp_answers without the gate */
int nvc_gpu_save(void);                             /* gpu.c: RM's STANDBY. 0: done */
int nvc_gpu_restore(void);                          /* its RESUME; 0: and the card's own processor answers */
int nvc_vram_used(NvU64 *bytes);                    /* perf.c */
NvU64 nvc_mock_used(void);                          /* kms.c: the made-up screens' pictures, saved and put back as RM does it with all of it */
int nvc_mock_save(void);
int nvc_mock_restore(void);

/* firmware.c */
int nvc_fw_get(nv_firmware_type_t type, nv_firmware_chip_family_t family, const void **data, NvU32 *size);
void nvc_fw_release_all(void);

#include "regs.h"

/* accel.c -> nv.c: wired pages handed to RM as an OS page array (nv_register_user_pages) */
typedef struct nvc_pagelist { NvU64 count; const NvU64 *phys; } nvc_pagelist;

/* firmware.c: images too large for the kext, read from the Data volume before rm_init_adapter */
int nvc_fw_preload(int family);
int nvc_fw_needs_files(int family);                 /* 1: some image of the family is not built into the kext */

/* stage reporting (gpu.c): the last stage reached goes to the log, the console and the breadcrumb */
void nvc_stage(const char *stage);

#endif
