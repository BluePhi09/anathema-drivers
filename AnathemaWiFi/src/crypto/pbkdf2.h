/* Anathema: the prototype of OpenBSD's pkcs5_pbkdf2() (lib/libutil, ISC licence), from <util.h>.
 * SPDX-License-Identifier: ISC (the prototype is OpenBSD's; see pkcs5_pbkdf2.c for its notice) */
#ifndef ANX_PBKDF2_H
#define ANX_PBKDF2_H
#define ANX_PBKDF2_MAX_SALT 32	/* the salt is an SSID: at most 32 bytes */
__BEGIN_DECLS
int pkcs5_pbkdf2(const char *pass, size_t pass_len, const uint8_t *salt, size_t salt_len, uint8_t *key,
    size_t key_len, unsigned int rounds);
__END_DECLS
#endif
