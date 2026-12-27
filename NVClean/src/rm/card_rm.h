/* card_rm.h: src/nvos/card.c for the files built with NVIDIA's own headers.
 * SPDX-License-Identifier: MIT */
#ifndef NVCLEAN_CARD_RM_H
#define NVCLEAN_CARD_RM_H
int nvc_card_here(void);            /* waits while the card is in doubt; 0: it is gone, no access */
unsigned nvc_card_read(volatile void *p, int bytes, unsigned reg);
unsigned nvc_card_ask(void);        /* PMC_BOOT_0; all ones only when the card is gone */
unsigned nvc_card_id(void);         /* what it was at the start; 0: not known */
#endif
