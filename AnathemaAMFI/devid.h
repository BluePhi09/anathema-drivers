/* AnathemaAMFI's offline check of Developer ID and Mac App Store signatures (sec-cleanroom spec 13, section 5).
 *
 * On a Mac, AMFI and CoreTrust accept such code only when the CMS signature in slot 0x10000 signs the CodeDirectory
 * (hash agility included) and its certificates form exactly leaf + one intermediate + a built-in Apple root, every link
 * checked, with the Apple policy flags of the three certificates ANDed together. amfid then requires the leaf's subject
 * OU to equal the CodeDirectory's team id. This file does those checks, and classifies the entitlements the signature
 * carries with spec 13's lists (3.1), so that only code a Mac would run with its entitlements gets CS_SIGNED, a category
 * and its team id. No time and no revocation check: 27.3 makes none offline either (spec 13, 1.1 and 5.2).
 *
 * Plain C with no kernel headers and no libc, like trustcache.c: the kext and the host test (tests/devid_test.c) build
 * the same file. All input is untrusted (it comes from the file being executed): every read is bounds-checked.
 * The roots are not in this file or in git: build.sh fetches Apple's public roots and pins them by SHA-256. */
#ifndef ANX_DEVID_H
#define ANX_DEVID_H
#include <stdint.h>
#include <stddef.h>

#define ANX_DEVID_MAX_ROOTS 8

/* a parsed certificate: pointers into the DER it was parsed from, which must outlive it */
struct anx_cert {
    const uint8_t *tbs, *issuer, *subject, *serial, *spki, *n, *sig, *skid, *akid, *ou, *cn;
    size_t tbs_len, issuer_len, subject_len, serial_len, spki_len, n_len, sig_len, skid_len, akid_len, ou_len, cn_len;
    uint64_t e;         /* RSA public exponent */
    int rsa;            /* the key is RSA (the only kind checked; any other fails closed) */
    int sig_hash;       /* ANX_H_* of its signature algorithm, 0 if not one we check */
    int ca, path_len;   /* basicConstraints (path_len -1: none) */
    int key_cert_sign;  /* keyUsage has keyCertSign */
    int apple_ext;      /* it carries an Apple policy extension */
    uint64_t flags;     /* the policy flags of its Apple extensions (spec 13, table 1.3) */
};

struct anx_roots {
    struct anx_cert cert[ANX_DEVID_MAX_ROOTS];
    int count;
};

/* Parses `len` bytes of concatenated DER certificates into `r` (the anchors: matched by SubjectPublicKeyInfo, never
 * trusted for being in a CMS). Returns the number parsed, or -1 if any of them does not parse (then r->count is 0). */
int anx_roots_load(struct anx_roots *r, const uint8_t *der, size_t len);

enum anx_devid_kind { ANX_DEVID_NONE = 0, ANX_DEVID_DEVELOPER_ID, ANX_DEVID_APP_STORE };

enum anx_devid_status {
    ANX_DV_OK = 0,
    ANX_DV_NO_CMS,          /* no CMS of content: ad hoc, linker-signed or unsigned (not ours to decide) */
    ANX_DV_SUPERBLOB,       /* superblob or CodeDirectory not of the shape the kernel accepts */
    ANX_DV_CMS,             /* the CMS does not parse as a detached SignedData with one signer */
    ANX_DV_DIGEST,          /* its messageDigest is not the hash of the first CodeDirectory */
    ANX_DV_AGILITY,         /* the CodeDirectory the kernel uses is not the one the CMS signs */
    ANX_DV_SIGNATURE,       /* the signer's signature over the signed attributes does not verify */
    ANX_DV_ALGORITHM,       /* a key or hash this checks nothing with (EC keys, MD5, ...) */
    ANX_DV_CHAIN,           /* not leaf + one intermediate + root */
    ANX_DV_ANCHOR,          /* the intermediate's issuer is none of the built-in roots */
    ANX_DV_LINK,            /* a link's issuer/subject or key identifiers differ, or its signature fails */
    ANX_DV_CA,              /* an issuing certificate is no CA, may not sign certificates, or its path length is short */
    ANX_DV_EXTENSION,       /* unknown critical extension, or an Apple extension twice */
    ANX_DV_POLICY,          /* the chain's flags miss the code signing policy mask */
    ANX_DV_KIND,            /* a valid Apple chain, but neither Developer ID nor Mac App Store (left as before) */
    ANX_DV_TEAM,            /* the CodeDirectory's team id is not the leaf's OU */
    ANX_DV_ENT_FORMAT,      /* the entitlements do not parse */
    ANX_DV_ENT_PLATFORM,    /* an entitlement only platform code may hold */
    ANX_DV_ENT_PROFILE,     /* a restricted entitlement that needs a provisioning profile (not checked here) */
};
const char *anx_devid_reason(int status);

/* CS flags (xnu osfmk/kern/cs_blobs.h) */
#define ANX_DV_CS_GET_TASK_ALLOW 0x00000004u
#define ANX_DV_CS_KILL 0x00000200u
#define ANX_DV_CS_RESTRICT 0x00000800u
#define ANX_DV_CS_SIGNED 0x20000000u
#define ANX_DV_CATEGORY_APP_STORE 4u
#define ANX_DV_CATEGORY_DEVELOPER_ID 6u
#define ANX_DV_SIGNER_TYPE_MAC_APP_STORE 6u

struct anx_devid_result {
    int kind;               /* enum anx_devid_kind: NONE unless everything passed */
    int status;             /* enum anx_devid_status */
    uint64_t chain_flags;   /* AND of the three certificates' flags, once the chain verified */
    uint32_t cs_add;        /* CS flags to add (CS_SIGNED and the entitlement bits) when kind != NONE */
    uint32_t category;      /* validation category when kind != NONE */
    uint32_t signer_type;   /* 0 = leave it */
    char team[32];          /* the leaf's OU, NUL-terminated (empty if none or too long) */
    char key[64];           /* the entitlement that stopped it, for the log */
};

/* Bytes of scratch memory anx_devid_check needs (the caller allocates it: the kernel stack is too small for it). */
size_t anx_devid_work_size(void);

/* 1 when the superblob of `len` bytes at `sb` has a CMS blob of content in slot 0x10000, else 0 (cheap; nothing else
 * needs checking without one). */
int anx_devid_has_cms(const uint8_t *sb, size_t len);

/* Checks the signature: `sb` the superblob (`len` bytes), `cd` the CodeDirectory the kernel uses (inside sb), `roots`
 * the anchors, `work` anx_devid_work_size() bytes. Fills `out`; returns out->status. kind is set only when the chain is
 * Developer ID or Mac App Store, the team id matches and the entitlements are ones such code may hold without a
 * provisioning profile (Developer ID: unrestricted and app-sandbox keys only; App Store: also restricted ones). */
int anx_devid_check(const uint8_t *sb, size_t len, const uint8_t *cd, const struct anx_roots *roots, void *work,
                    struct anx_devid_result *out);

/* hashes (SHA-256 is trustcache.c's anx_sha256) */
enum { ANX_H_SHA1 = 1, ANX_H_SHA256, ANX_H_SHA384, ANX_H_SHA512 };
void anx_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void anx_sha512_family(const uint8_t *data, size_t len, uint8_t *out, int bits384);

/* RSA PKCS#1 v1.5 verification of `sig` over the digest `h` of hash `halg` with the key (n, e). 1 = valid. */
int anx_rsa_verify(const uint8_t *n, size_t n_len, uint64_t e, const uint8_t *sig, size_t sig_len, int halg,
                   const uint8_t *h, void *work);

#endif
