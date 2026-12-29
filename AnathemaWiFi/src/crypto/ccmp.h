/*
 * CCMP for single management frames (IEEE 802.11-2020 12.5.2), for the cards that leave those to the driver. Data frames never come
 * here: the cards do them. CCM itself is RFC 3610 with M = 8 and L = 2. Written from the two documents.
 *
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause
 */
#ifndef ANX_CCMP_H
#define ANX_CCMP_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ANX_CCMP_HDR = 8, ANX_CCMP_MIC = 8, ANX_CCMP_MORE = 16 };

/* F: a management frame, 24 bytes of header and its body, LEN in all, with room for ANX_CCMP_MORE bytes behind. It gets the
 * protected bit, the CCMP header with PN (key number 0) and the MIC. The new length, 0 if it is no such frame. The sequence
 * number may still be changed afterwards, the fragment number not */
size_t anx_ccmp_mgmt_seal(const uint8_t key[16], uint64_t pn, uint8_t *f, size_t len);
/* only the protected bit and the CCMP header, for a card that does the rest: 8 bytes more, and none for the MIC */
size_t anx_ccmp_mgmt_number(uint64_t pn, uint8_t *f, size_t len);
/* the other way: 1 if the MIC is right; the body is then readable where it lies (behind the CCMP header, before the MIC).
 * 0: not genuine, and the body is wiped. The packet number is the caller's to check */
int anx_ccmp_mgmt_open(const uint8_t key[16], uint8_t *f, size_t len);

/* exposed for the test: CCM over P in place; SEAL writes the MIC, otherwise 1 if it fits */
int anx_ccm(const uint8_t key[16], const uint8_t nonce[13], const uint8_t *aad, size_t aad_len, uint8_t *p, size_t n,
    uint8_t mic[8], int seal);

#ifdef __cplusplus
}
#endif
#endif
