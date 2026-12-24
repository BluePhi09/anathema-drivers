/* AnathemaAMFI's offline check of Developer ID and Mac App Store signatures (sec-cleanroom spec 13, section 5).
 *
 * On a Mac, AMFI and CoreTrust accept such code only when the CMS signature in slot 0x10000 signs the CodeDirectory
 * (hash agility included) and its certificates form exactly leaf + one intermediate + a built-in Apple root, every link
 * checked, with the Apple policy flags of the three certificates ANDed together. amfid then requires the leaf's subject
 * OU to equal the CodeDirectory's team id. This file does those checks, and classifies the entitlements the signature
 * carries with spec 13's lists (3.1), so that only code a Mac would run with its entitlements gets CS_SIGNED, a category
 * and its team id. No time and no revocation check: 27.3 makes none offline either (spec 13, 1.1 and 5.2).
 * Developer ID code with restricted entitlements needs the provisioning profile its bundle carries (spec 15):
 * anx_devid_check_profile judges it as ConfigurationProfiles does on a Mac, offline.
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
    const uint8_t *der, *tbs, *issuer, *subject, *serial, *spki, *n, *sig, *skid, *akid, *ou, *cn;
    size_t der_len, tbs_len, issuer_len, subject_len, serial_len, spki_len, n_len, sig_len, skid_len, akid_len, ou_len,
        cn_len;
    uint64_t e;         /* RSA public exponent */
    int rsa;            /* the key is RSA (the only kind checked; any other fails closed) */
    int sig_hash;       /* ANX_H_* of its signature algorithm, 0 if not one we check */
    int ca, path_len;   /* basicConstraints (path_len -1: none) */
    int key_cert_sign;  /* keyUsage has keyCertSign */
    int digital_sig;    /* keyUsage has digitalSignature */
    int marks;          /* ANX_MARK_*: Apple markers the profile signer's policy asks for */
    int dates;          /* not_before / not_after parsed */
    int64_t not_before, not_after; /* seconds since 1970, UTC (only the profile check looks at them) */
    int apple_ext;      /* it carries an Apple policy extension */
    uint64_t flags;     /* the policy flags of its Apple extensions (spec 13, table 1.3) */
};

#define ANX_MARK_PROFILE_SIGNER 1 /* 1.2.840.113635.100.4.11 */
#define ANX_MARK_WWDR 2           /* 1.2.840.113635.100.6.2.1 */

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
    ANX_DV_ENT_PROFILE,     /* a restricted entitlement that no provisioning profile allows */
};

/* What became of the provisioning profile (spec 15), in anx_devid_result.profile. Below ANX_PF_LEAF the profile itself
 * was refused, so the next place it may be is worth a look; from ANX_PF_LEAF on it was valid but does not cover this code. */
enum anx_pf_status {
    ANX_PF_OK = 0,
    ANX_PF_NOT_ASKED,       /* no restricted or soft-restricted entitlement: no profile needed */
    ANX_PF_NONE,            /* none in the bundle */
    ANX_PF_CMS,             /* not a SignedData with the plist attached, one signer, its messageDigest right */
    ANX_PF_SIGNATURE,       /* the signer's signature does not verify */
    ANX_PF_CHAIN,           /* not profile signer (4.11, digitalSignature) <- WWDR (6.2.1) <- an Apple root */
    ANX_PF_TIME,            /* a certificate of that chain was not valid at the profile's signing time */
    ANX_PF_PLIST,           /* the content is not a plist dict we read, or a key has the wrong type */
    ANX_PF_NO_APPID,        /* no Entitlements dict with com.apple.application-identifier */
    ANX_PF_EXPIRED,         /* ExpirationDate not after now */
    ANX_PF_DEVICE,          /* ProvisionedDevices does not list this machine */
    ANX_PF_NO_DEVICES,      /* no device list and ProvisionsAllDevices not true */
    ANX_PF_LEAF,            /* DeveloperCertificates does not hold the code's leaf certificate */
    ANX_PF_ENTITLEMENT,     /* an entitlement of the code that the profile does not allow (key in out->key) */
};
const char *anx_pf_reason(int status);
const char *anx_devid_reason(int status);

/* CS flags (xnu osfmk/kern/cs_blobs.h) */
#define ANX_DV_CS_GET_TASK_ALLOW 0x00000004u
#define ANX_DV_CS_KILL 0x00000200u
#define ANX_DV_CS_ENTITLEMENTS_VALIDATED 0x00004000u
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
    int want_profile;       /* Developer ID with restricted or soft-restricted keys: call anx_devid_check_profile */
    int profile;            /* enum anx_pf_status */
    int refuse;             /* restricted keys no profile allows: a Mac refuses the exec (spec 15, 2) */
    int apple_tool;         /* status ANX_DV_KIND: Apple's own signature (Software Signing), on code that is not part of an
                             * OS (CodeDirectory platform 0): Xcode and the Command Line Tools */
};

/* A provisioning profile to judge the code by: `data`/`len` the file (data 0: there is none), `now` the local clock
 * (seconds since 1970, UTC, for ExpirationDate), `device` this machine's provisioning id or 0 (then a profile with a
 * device list is refused: we have no source for that id yet). */
struct anx_devid_profile {
    const uint8_t *data;
    size_t len;
    int64_t now;
    const char *device;
};

/* Bytes of scratch memory anx_devid_check needs (the caller allocates it: the kernel stack is too small for it). */
size_t anx_devid_work_size(void);

/* 1 when the superblob of `len` bytes at `sb` has a CMS blob of content in slot 0x10000, else 0 (cheap; nothing else
 * needs checking without one). */
int anx_devid_has_cms(const uint8_t *sb, size_t len);
/* 1 if the signature's CMS names an Apple certificate extension (OID 1.2.840.113635.100.*): what could be Developer ID
 * or App Store code. Needs no memory, for deciding what to do when the full check cannot run. */
int anx_devid_cms_names_apple(const uint8_t *sb, size_t len);

/* What the exec hook (policy.c, vnode_check_signature) answers, decided here so the host tests see it. A refusal is an
 * errno AND a fatal description: with the errno alone xnu runs the program on as unsigned code, because it ignores a
 * failed load_code_signature unless code signing is enforced globally (bsd/kern/mach_loader.c), which it is not on
 * x86_64 macOS; the description is what makes mac_vnode_check_signature (security/mac_vfs.c) set ip_cs_error, so
 * process_signature (bsd/kern/kern_exec.c) fails the exec, as with AMFI on a Mac. Booted (#415's first try, #269 review
 * 3): EPERM alone ran the refused program with csflags 0x20000000.
 * Each returns 0 (runs) or ANX_EPERM / ANX_ENOMEM, and on a refusal writes the description into `desc` (`cap` bytes,
 * NUL-terminated, cut to fit; cap ANX_REFUSAL_MAX holds every text these make with a 64-byte identifier). `refuse` 0
 * (boot argument anx_devid_refuse=0) answers 0 for everything. `id` is the signing identifier (0: none). */
#define ANX_EPERM 1
#define ANX_ENOMEM 12
#define ANX_REFUSAL_MAX 256
/* a checked signature: refused when the check says a Mac refuses it (out->refuse: Developer ID code with restricted
 * entitlements no provisioning profile allows, or platform-only ones) */
int anx_devid_exec_verdict(const struct anx_devid_result *r, int refuse, const char *id, char *desc, size_t cap);
/* no memory for the check: refused when the CMS names Apple's extensions (anx_devid_cms_names_apple: what could be
 * Developer ID or App Store code, which the check can refuse), so nothing runs with entitlements nobody judged; any
 * other CMS signature (self-signed) runs unverified, as it would after the check */
int anx_devid_oom_verdict(const uint8_t *sb, size_t len, int refuse, const char *id, char *desc, size_t cap);
/* "AnathemaAMFI: " id ": " what key, into `desc` (cap bytes, NUL-terminated, cut to fit); returns the length written */
size_t anx_refusal_text(char *desc, size_t cap, const char *id, const char *what, const char *key);

/* Checks the signature: `sb` the superblob (`len` bytes), `cd` the CodeDirectory the kernel uses (inside sb), `roots`
 * the anchors, `work` anx_devid_work_size() bytes. Fills `out`; returns out->status. kind is set only when the chain is
 * Developer ID or Mac App Store, the team id matches and the entitlements are ones such code may hold without a
 * provisioning profile (Developer ID: unrestricted and app-sandbox keys only; App Store: also restricted ones). When
 * only a profile could allow its keys, want_profile is set (see anx_devid_check_profile). */
int anx_devid_check(const uint8_t *sb, size_t len, const uint8_t *cd, const struct anx_roots *roots, void *work,
                    struct anx_devid_result *out);

/* The same check, then for Developer ID code that carries restricted or soft-restricted keys the profile `pf`
 * (spec 15, 5): it must verify, chain to an Apple root through the profile signer and WWDR (dates at its signing time),
 * be unexpired with a device rule that holds, list the code's leaf certificate, and allow every such key. Then kind is
 * set and cs_add has CS_ENTITLEMENTS_VALIDATED | CS_KILL too. When it allows the restricted keys but not every
 * soft-restricted one (or there are only soft ones and no profile allows them): kind set, no CS_ENTITLEMENTS_VALIDATED.
 * When a restricted key stays unallowed: status ANX_DV_ENT_PROFILE and refuse = 1. Platform-only keys are never
 * allowed by a profile. With pf 0 this is anx_devid_check. */
int anx_devid_check_profile(const uint8_t *sb, size_t len, const uint8_t *cd, const struct anx_roots *roots, void *work,
                            const struct anx_devid_profile *pf, struct anx_devid_result *out);

/* Entitlements on code that is not platform code. On a Mac AMFI kills a program whose signature fails validation while it
 * claims a restricted entitlement (sec-cleanroom spec 13, 3.1; spec 12, 1.2). Restricted is every key that is not on
 * AMFI's short lists of open ones, unknown keys included, so this is a list of what is allowed: com.apple.security.*,
 * com.apple.developer.hardened-process(.*), com.apple.private.signing-identifier, and the soft-restricted
 * com.apple.application-identifier, which a Mac lets any program claim and its readers then ignore, because the kernel
 * does not say CS_ENTITLEMENTS_VALIDATED. Checked against genuine 27.3 (26C62) with 61 keys on ad-hoc code and seven
 * cases with a certificate of our own (tests/mkdevid.py, GENUINE).
 * Platform-only keys (com.apple.private.*, com.apple.rootless.*, task ports, the key bag) pass only under Apple's own
 * signature. The other restricted ones also pass for App Store code and for Developer ID code whose profile allows them,
 * which anx_devid_check decides.
 * anx_devid_has_ents: the superblob has an entitlements slot at all (cheap, no memory).
 * anx_ents_check: reads every XML and DER entitlements blob of the superblob (`len` bytes at `sb`) with
 * anx_devid_work_size() bytes of `work`; ANX_DV_OK when all keys are open to any program, ANX_DV_ENT_PLATFORM when one
 * is platform-only, ANX_DV_ENT_PROFILE when one is restricted otherwise (the key in `key`, NUL-terminated),
 * ANX_DV_ENT_FORMAT when a blob does not parse, ANX_DV_SUPERBLOB when the superblob is not of the shape the kernel
 * accepts. ANX_DV_ENT_PROFILE: the caller refuses the exec unless the signature verifies as one that may hold it;
 * anything else but ANX_DV_OK: it refuses. */
int anx_devid_has_ents(const uint8_t *sb, size_t len);
int anx_ents_check(const uint8_t *sb, size_t len, void *work, char key[64]);
/* hashes (SHA-256 is trustcache.c's anx_sha256) */
enum { ANX_H_SHA1 = 1, ANX_H_SHA256, ANX_H_SHA384, ANX_H_SHA512 };
void anx_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void anx_sha512_family(const uint8_t *data, size_t len, uint8_t *out, int bits384);

/* RSA PKCS#1 v1.5 verification of `sig` over the digest `h` of hash `halg` with the key (n, e). 1 = valid. */
int anx_rsa_verify(const uint8_t *n, size_t n_len, uint64_t e, const uint8_t *sig, size_t sig_len, int halg,
                   const uint8_t *h, void *work);

#endif
