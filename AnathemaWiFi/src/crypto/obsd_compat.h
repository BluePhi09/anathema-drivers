/* Anathema: what the OpenBSD crypto files in this directory expect from <sys/systm.h> and friends, for the xnu
 * kernel (KERNEL defined) and for the host tests. The OpenBSD symbols are renamed (anx_ prefix) so they can never
 * clash with anything the kernel exports. Our own file.
 * Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#ifndef ANX_OBSD_COMPAT_H
#define ANX_OBSD_COMPAT_H
#include <sys/types.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#ifdef KERNEL
#include <sys/systm.h>
#else
#include <strings.h>
#endif
#include <sys/cdefs.h>

#ifndef u_int
typedef unsigned int anx_u_int;
#define u_int anx_u_int
#endif
#define __bounded__(...)
#ifndef htobe64
#define htobe64(x) __builtin_bswap64(x)	/* x86: little endian */
#endif
#define explicit_bzero(p, n) memset_s_anx((p), (n))
static inline void memset_s_anx(void *p, size_t n) { volatile unsigned char *q = (volatile unsigned char *)p; while (n--) *q++ = 0; }

static inline int timingsafe_bcmp_anx(const void *a, const void *b, size_t n)
{ const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b; int d = 0; while (n--) d |= *p++ ^ *q++; return d; }
#define timingsafe_bcmp timingsafe_bcmp_anx

#define swap32(x) __builtin_bswap32(x)
#define swap64(x) __builtin_bswap64(x)
#define SHA1Init anx_SHA1Init
#define SHA1Transform anx_SHA1Transform
#define SHA1Update anx_SHA1Update
#define SHA1Final anx_SHA1Final
#define HMAC_SHA1_Init anx_HMAC_SHA1_Init
#define HMAC_SHA1_Update anx_HMAC_SHA1_Update
#define HMAC_SHA1_Final anx_HMAC_SHA1_Final
#define SHA256Init anx_SHA256Init
#define SHA256Transform anx_SHA256Transform
#define SHA256Update anx_SHA256Update
#define SHA256Final anx_SHA256Final
#define HMAC_SHA256_Init anx_HMAC_SHA256_Init
#define HMAC_SHA256_Update anx_HMAC_SHA256_Update
#define HMAC_SHA256_Final anx_HMAC_SHA256_Final
#define AES_Setkey anx_AES_Setkey
#define AES_Encrypt anx_AES_Encrypt
#define AES_Decrypt anx_AES_Decrypt
#define AES_Encrypt_ECB anx_AES_Encrypt_ECB
#define AES_Decrypt_ECB anx_AES_Decrypt_ECB
#define AES_KeySetup_Encrypt anx_AES_KeySetup_Encrypt
#define AES_KeySetup_Decrypt anx_AES_KeySetup_Decrypt
#define aes_key_wrap_set_key anx_aes_key_wrap_set_key
#define aes_key_wrap_set_key_wrap_only anx_aes_key_wrap_set_key_wrap_only
#define aes_key_wrap anx_aes_key_wrap
#define aes_key_unwrap anx_aes_key_unwrap
#define pkcs5_pbkdf2 anx_pkcs5_pbkdf2
#define AES_CMAC_Init anx_AES_CMAC_Init
#define AES_CMAC_SetKey anx_AES_CMAC_SetKey
#define AES_CMAC_Update anx_AES_CMAC_Update
#define AES_CMAC_Final anx_AES_CMAC_Final
#endif
