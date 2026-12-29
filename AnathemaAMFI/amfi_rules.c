/*
 * AnathemaAMFI's answers to the kernel's AMFI interface (amfi_iface.c puts them in the table). They were the loader's
 * (tools/amfi_entitlement.c, tools/amfi_teamid.c and the category setter in boot_data.rs, 2000 bytes of hand-placed
 * code); they live here now, as plain C with host tests (tests/amfi_rules_test.c), and the loader keeps only a table
 * that refuses everything until AnathemaAMFI installs this one (nothing calls it before, the loader's call log shows).
 *
 * Entitlement queries (OSEntitlementsInterface, xnu libkern/libkern/amfi/amfi.h), 0 = held:
 *   0x1c8  queryEntitlementBooleanWithProc(proc, key)         IOTaskHasEntitlement
 *   0x1d8  queryEntitlementStringWithProc(proc, key, value)   IOTaskHasStringEntitlement
 *   0x1e8  copyEntitlementAsOSObjectWithProc(proc, key, &out) IOUserClient::copyClientEntitlement, IOTaskGetEntitlement
 * All three answer from one source, the XML entitlements in the signature of the program's file: what the program does
 * not declare it does not hold. Nothing here verifies that signature (devid.c does, for Developer ID code, elsewhere).
 * Exceptions: the key families in `gated` count only for a platform process (our trust cache list), see there.
 *
 * Slot 0x1a8 (adjustContextWithoutMonitor), called by _ubc_cs_blob_add with the blob it is building: the validation
 * category (PLATFORM only for platform code while the trust cache mark is on, NONE for the rest), the team id rule
 * (no team id for a signature no CMS backs) and the entitlements object, which slot 0x08 (asDict) hands out copies of.
 */
#include "amfi_rules.h"
#include "xml_walk.h"

typedef uint64_t u64;
typedef uint32_t u32;
typedef uint8_t u8;

int anx_rules_platform_mark;

/* the program's XML entitlements, or 0: proc +0x5d8/+0x5e0 are p_textvp and p_textoff, cs_blob +0xc0 is
 * csb_entitlements_blob (27.2 and 27.3). exec asks its questions after it has attached the new file. Not
 * csproc_get_blob: that one answers only for CS_SIGNED processes, and ad-hoc ones declare entitlements too. */
#define PROC_TEXTVP 0x5d8
#define PROC_TEXTOFF 0x5e0
#define CSB_ENTITLEMENTS_BLOB 0xc0
#define CSB_VALIDATION_CATEGORY 0xe0

static const u8 *blob_xml(const u8 *csb, u64 *len)
{
	const u8 *b = csb ? *(const u8 *const *)(csb + CSB_ENTITLEMENTS_BLOB) : 0;
	if (!b || *(const u32 *)b != 0x7171defau) /* CSMAGIC_EMBEDDED_ENTITLEMENTS, big endian */
		return 0;
	u32 n = __builtin_bswap32(*(const u32 *)(b + 4));
	if (n <= 8 || n > 0x100000u)
		return 0;
	*len = n - 8;
	return b + 8;
}

static const u8 *ents_xml(const struct proc *proc, u64 *len)
{
	const u8 *p = (const u8 *)proc;
	void *vp = p ? *(void *const *)(p + PROC_TEXTVP) : 0;
	return blob_xml(vp ? (const u8 *)ubc_cs_blob_get(vp, -1, -1, *(const long long *)(p + PROC_TEXTOFF)) : 0, len);
}

/* past the value that starts at x */
static int over(struct xp *x)
{
	const u8 *name;
	size_t n;
	int kind, depth = 0;
	do {
		while (depth && x->p < x->end && *x->p != '<') /* text */
			x->p++;
		if (xtag(x, &name, &n, &kind) || (!depth && kind == 1))
			return -1;
		depth += kind == 0 ? 1 : kind == 1 ? -1 : 0;
	} while (depth);
	return 0;
}

/* the text of an element whose open tag was just read is w, up to its closing tag */
static int text_is(struct xp *x, const char *w)
{
	const u8 *b = x->p;
	while (x->p < x->end && *x->p != '<')
		x->p++;
	return xis(b, (size_t)(x->p - b), w);
}

/*
 * *x at the value of `key` in the top level dictionary (n bytes at p): 1, or 0. A walk over the tags instead of
 * OSUnserializeXML: exec and file system paths ask many times a second (the call log counted 16000 boolean queries by the
 * desktop), mostly for keys the program lacks, and this allocates nothing and takes no lock. Keys of nested dictionaries do
 * not count. The tags are read by the walker devid.c uses too (xml_walk.h).
 */
static int find(struct xp *x, const u8 *p, u64 n, const char *key)
{
	const u8 *name;
	size_t nl;
	int kind, hit;
	struct xp at = {p, p + n, 0, 0, 0};
	*x = at;
	if (n >= 3 && p[0] == 0xef && p[1] == 0xbb && p[2] == 0xbf) /* a byte order mark, as in devid.c */
		x->p += 3;
	if (xtag(x, &name, &nl, &kind) || (xis(name, nl, "plist") && !kind && xtag(x, &name, &nl, &kind)) || kind ||
	    !xis(name, nl, "dict"))
		return 0;
	for (;;) {
		if (xtag(x, &name, &nl, &kind) || kind || !xis(name, nl, "key"))
			return 0; /* </dict>, or not what a dictionary holds */
		hit = text_is(x, key);
		if (xtag(x, &name, &nl, &kind) || kind != 1 || !xis(name, nl, "key"))
			return 0;
		if (hit)
			return 1;
		if (over(x))
			return 0;
	}
}

/* The families, as key prefixes, each ended by a NUL; an empty one ends the list. One block per family, so a family is
 * added or removed on its own lines. Each lets the holder reach past a check meant for the system itself, so a program
 * that signs itself ad hoc with one must not get it. With the trust cache mark "platform" means the program's cdhash
 * is in our build's list. Without the mark (anx_tc_platform=0, or no usable list) no process is platform, so the table
 * is not applied at all: Apple's own daemons would lose these keys too, and every program holds what it declares, as
 * before the mark existed. */
static const char gated[] =
	/* responsibility (62a9996a): choose which process the system blames for another's actions (Quarantine calls
	 * 181-185: who TCC asks, whose quarantine a download gets) */
	"com.apple.private.responsibility.\0"
	/* task ports */
	/* another process's task port: read and write its memory, run code in it (task_for_pid). get-task-allow is not
	 * here: it is the target's own "I may be debugged", Apple gives it to ad-hoc builds, and without these keys it
	 * reaches no further than the uid and developer-mode checks */
	"task_for_pid-allow\0"
	"com.apple.system-task-ports\0"
	/* amfi */
	/* AMFI's own: which code it trusts and whose task ports it hands out (can-load-cdhash, can-execute-cdhash, ...) */
	"com.apple.private.amfi.\0"
	/* rootless */
	/* SIP: write protected locations and storage, pass the protection on to children (install.heritable, storage.*) */
	"com.apple.rootless.\0"
	/* security */
	/* reserved storage, raw devices, containers, kext and nvram management (storage.*, container-manager, ...) */
	"com.apple.private.security.\0"
	"";

/* key bag: AppleKeyStore's user client gates (lock/unlock, keybag create/load, its configuration) unlock or replace the
 * keys that protect every user's data. Gated like the table above with the mark; without it no process can be told
 * apart as platform, so nobody holds them (main, before the key bag, never answered them for anyone either). */
static const char keybag[] =
	"com.apple.keystore.\0"
	"com.apple.applekeystore.\0"
	"";

static int in_families(const char *t, const char *key)
{
	for (const char *g = t; *g;) {
		const char *k = key;
		while (*g && *g == *k)
			g++, k++;
		if (!*g)
			return 1;
		while (*g++)
			;
	}
	return 0;
}

/* a gated key of code that is not platform code: not held, whatever its signature says */
int anx_ent_withheld(const char *key, int platform)
{
	if (!anx_rules_platform_mark)
		return in_families(keybag, key);
	return !platform && (in_families(gated, key) || in_families(keybag, key));
}

static int withheld(struct proc *proc, const char *key)
{
	return anx_ent_withheld(key, proc && csproc_get_platform_binary(proc));
}

int anx_ent_bool(struct proc *proc, const char *key)
{
	u64 n = 0;
	const u8 *b = key && !withheld(proc, key) ? ents_xml(proc, &n) : 0, *name;
	size_t nl;
	int kind;
	struct xp x;
	return !(b && find(&x, b, n, key) && !xtag(&x, &name, &nl, &kind) && kind != 1 && xis(name, nl, "true"));
}

/* a string equal to value, or an array that has it */
int anx_ent_string(struct proc *proc, const char *key, const char *value)
{
	u64 n = 0;
	const u8 *b = key && value && !withheld(proc, key) ? ents_xml(proc, &n) : 0, *name;
	size_t nl;
	int kind;
	struct xp x, item;
	if (!b || !find(&x, b, n, key))
		return 1;
	if (xtag(&x, &name, &nl, &kind) || kind)
		return 1;
	if (xis(name, nl, "string"))
		return !text_is(&x, value);
	if (!xis(name, nl, "array"))
		return 1;
	for (;;) {
		item = x;
		if (xtag(&x, &name, &nl, &kind) || kind == 1)
			return 1;
		if (!kind && xis(name, nl, "string") && text_is(&x, value))
			return 0;
		x = item;
		if (over(&x))
			return 1;
	}
}

/* any value, as the object OSUnserializeXML makes of it, retained for the caller; keys the program lacks never reach
 * the parser */
int anx_ent_object(struct proc *proc, const char *key, void **out)
{
	if (!out)
		return 1;
	*out = 0;
	u64 n = 0;
	const u8 *x = key && !withheld(proc, key) ? ents_xml(proc, &n) : 0;
	struct xp at;
	if (!x || !find(&at, x, n, key))
		return 1;
	*out = anx_xml_copy_value((const char *)x, n, key);
	return !*out;
}

/* xnu osfmk/kern/cs_blobs.h */
#define CSMAGIC_EMBEDDED_SIGNATURE 0xfade0cc0u
#define CSMAGIC_CODEDIRECTORY 0xfade0c02u
#define CSMAGIC_BLOBWRAPPER 0xfade0b01u
#define CSSLOT_SIGNATURESLOT 0x10000u
#define CS_SUPPORTSTEAMID 0x20200u
#define CD_TEAM_OFFSET 0x30 /* teamOffset in CS_CodeDirectory */

static u32 be32(const u8 *p)
{
	return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

/* 1: the superblob of len bytes at sb holds a CMS blob of content; 0: it has none (an ad-hoc signature has the slot with an
 * empty wrapper, a linker-signed one has no slot); -1: not the shape the kernel accepts, so nothing is decided */
static int has_cms(const u8 *sb, u64 len)
{
	u64 count = be32(sb + 8);
	if (count > (len - 12) / 8)
		return -1;
	for (u64 i = 0; i < count; i++) {
		const u8 *e = sb + 12 + i * 8;
		if (be32(e) != CSSLOT_SIGNATURESLOT)
			continue;
		u64 off = be32(e + 4);
		if (off > len - 8 || be32(sb + off) != CSMAGIC_BLOBWRAPPER || be32(sb + off + 4) > len - off)
			return -1;
		return be32(sb + off + 4) > 8;
	}
	return 0;
}

/*
 * The kernel stores, for every accepted signature that is not platform code, the team id string the program wrote into
 * its own CodeDirectory, and csops CS_OPS_TEAMID / SecTaskCopyTeamIdentifier hand it out. On a Mac that string is only
 * believed when a CMS chain whose leaf certificate carries the same team id signs the CodeDirectory (sec-cleanroom
 * spec 12, 1.2). _ubc_cs_blob_add reads the team id out of the blob's CodeDirectory right after slot 0x1a8 returns
 * (xnu-12377 ubc_subr.c, csblob_parse_teamid), so the rule clears teamOffset in the kernel's own copy of the
 * CodeDirectory: the read then finds none. The cdhash was computed before and the hash slots are not touched.
 * Whatever this cannot read (a superblob or CodeDirectory not of the expected shape) is left alone.
 */
int anx_drop_unbacked_team_id(const u8 *sb, u64 n, u8 *cd)
{
	if (!sb || !cd || n < 12 || be32(sb) != CSMAGIC_EMBEDDED_SIGNATURE)
		return 0;
	u64 len = be32(sb + 4);
	if (len < 12 || len > n || has_cms(sb, len) != 0 || cd < sb || (u64)(cd - sb) > len)
		return 0;
	u64 room = len - (u64)(cd - sb);
	if (room < CD_TEAM_OFFSET + 4 || be32(cd) != CSMAGIC_CODEDIRECTORY || be32(cd + 4) > room ||
	    be32(cd + 4) < CD_TEAM_OFFSET + 4 || be32(cd + 8) < CS_SUPPORTSTEAMID)
		return 0;
	u32 team = be32(cd + CD_TEAM_OFFSET);
	if (team == 0 || team >= be32(cd + 4))
		return 0;
	cd[CD_TEAM_OFFSET] = cd[CD_TEAM_OFFSET + 1] = cd[CD_TEAM_OFFSET + 2] = cd[CD_TEAM_OFFSET + 3] = 0;
	return 1;
}

/*
 * Slot 0x1a8. With the mark on: platform code (CS_PLATFORM_BINARY, which our trust cache mark set in
 * vnode_check_signature before _ubc_cs_blob_add copied the flags into the blob) gets PLATFORM; any other signature
 * loses an unbacked team id and gets NONE ("matches no other category"), unless vnode_check_signature already gave it
 * one (devid.c: Developer ID 6, App Store 4, for a CMS chain it verified), as AMFI only fills the category while it is
 * still 0 (spec 12, 2). TIGHTENS. With the mark off nothing is platform, so every signature keeps PLATFORM and its
 * team id, as without the mark. The category is written into the caller's local blob directly, as the loader's setter
 * did: the blob is not in its read-only zone yet.
 *
 * It also gives the blob its entitlements object (ents: the one it has, 0 as nothing else sets it), as AMFI does on a
 * Mac. csblob_entitlements_dictionary_copy reads only that. Apple's Quarantine.kext takes from it what a responsible
 * process holds, for tccd: without it every screenshot was refused, although SystemUIServer, which starts
 * screencapture, may take them. The kernel releases the object with the blob, also when it drops this one.
 */
int anx_adjust_context(void *ents, struct cs_blob *blob)
{
	if (!blob)
		return 0;
	u64 n = 0;
	const u8 *xml = ents ? 0 : blob_xml((const u8 *)blob, &n);
	if (xml)
		anx_attach_entitlements(blob, (const char *)xml, n, csblob_get_platform_binary(blob));
	volatile u32 *cat = (volatile u32 *)((u8 *)blob + CSB_VALIDATION_CATEGORY);
	if (!anx_rules_platform_mark || csblob_get_platform_binary(blob)) {
		*cat = ANX_CAT_PLATFORM;
		return 0;
	}
	anx_drop_unbacked_team_id(csblob_get_addr(blob), csblob_get_size(blob), (u8 *)csblob_get_code_directory(blob));
	if (!*cat)
		*cat = ANX_CAT_NONE;
	return 0;
}
