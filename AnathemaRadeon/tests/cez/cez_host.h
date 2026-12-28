/* SPDX-License-Identifier: MIT */
#ifndef CEZ_HOST_H
#define CEZ_HOST_H
#include "cez.h"

/* brings the pretend machine up: memory, the chip behind its BARs, its interrupt */
void cez_host_start(void);
struct cez *cez_host_chip(void);
void cez_host_lock(void);
void cez_host_unlock(void);
void *cez_host_pci(void);
unsigned int cez_host_errors(void);
int cez_host_software(void);		/* 1: the desktop was sent back to software drawing */
uint64_t cez_host_vram(void);		/* where the processor sees the chip's memory */
uint64_t cez_host_mem(void);		/* the machine's memory, in MiB */
unsigned long cez_host_pages(void);	/* pages the driver holds now */

/* a second mapping a program makes of one it was given (mach_vm_remap); it stays when the driver takes the first away */
void *cez_prog_remap(void *addr, size_t len);
void cez_prog_unmap(void *addr, size_t len);
void cez_prog_exit(void);		/* the program's own mappings go */
void cez_prog_memory(void *p, size_t len);	/* memory of the program's besides its stack */
extern int cez_host_expect_panic;	/* the next panic is what the test wants: exit status 42 */
#endif
