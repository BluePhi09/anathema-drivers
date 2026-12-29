/*
 * Host test of amfi_rules.c, AnathemaAMFI's answers to the kernel's AMFI interface, against a made-up kernel: the
 * kernel functions it calls are defined here. The cases are the ones the loader's tests ran on its blobs before the
 * rules moved here (crates/anathema-xboot tests/boot_data.rs, answers_come_from_what_the_program_declares,
 * validation_category_is_platform_only_for_platform_code, signatures_without_cms_keep_no_team_id_...), so the answers
 * are the same.
 *   cc -I.. amfi_rules_test.c ../amfi_rules.c && ./a.out
 */
#include "../amfi_rules.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* the made-up kernel. A process: platform byte at 0x10, p_textvp 0x5d8 (the test's "vnode" is the cs_blob), p_textoff
 * 0x5e0. A cs_blob: entitlements blob pointer at 0xc0; for the signature tests platform byte 0x20, size 0x40, superblob
 * 0x50, CD 0xa0, category 0xe0. */
struct cs_blob *ubc_cs_blob_get(void *vp, int cpu, int sub, long long off)
{
	CHECK(cpu == -1 && sub == -1 && off == 0x4000, "ubc_cs_blob_get(%d, %d, %lld)", cpu, sub, off);
	return vp;
}
int csproc_get_platform_binary(struct proc *p) { return ((uint8_t *)p)[0x10]; }
int csblob_get_platform_binary(struct cs_blob *b) { return ((uint8_t *)b)[0x20] != 0; }
static uint64_t rd64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
const uint8_t *csblob_get_addr(struct cs_blob *b) { return (const uint8_t *)rd64((uint8_t *)b + 0x50); }
unsigned long csblob_get_size(struct cs_blob *b) { return rd64((uint8_t *)b + 0x40); }
const uint8_t *csblob_get_code_directory(struct cs_blob *b) { return (const uint8_t *)rd64((uint8_t *)b + 0xa0); }

static int parsed;
static int value; /* the object the "parser" returns */
void *anx_xml_copy_value(const char *xml, size_t n, const char *key)
{
	(void)key;
	CHECK(n >= 8 && memcmp(xml + n - 8, "</plist>", 8) == 0, "copy_value gets the whole dictionary");
	parsed++;
	return &value;
}

/* the entitlements object: what slot 0x1a8 attached */
static struct { int calls, platform; size_t n; const char *xml; struct cs_blob *blob; } attached;
void anx_attach_entitlements(struct cs_blob *blob, const char *xml, size_t n, int platform)
{
	attached.calls++, attached.platform = platform, attached.n = n, attached.xml = xml, attached.blob = blob;
}

static const char XML[] =
	"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
	"<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
	"<plist version=\"1.0\"><dict>\n"
	"\t<!-- <key>commented</key><true/> -->\n"
	"\t<key>yes</key>\n\t<true/>\n"
	"\t<key>no</key><false/>\n"
	"\t<key>text</key><string>one</string>\n"
	"\t<key>list</key><array><string>one</string><string>two</string></array>\n"
	"\t<key>empty</key><dict/>\n"
	"\t<key>nested</key><dict><key>inner</key><true/></dict>\n"
	"\t<key>number</key><integer>1</integer>\n"
	"\t<key>com.apple.private.responsibility.set-to-other</key><true/>\n"
	"\t<key>com.apple.private.responsibility.set-to-self</key><string>one</string>\n"
	"\t<key>com.apple.keystore.lockunlock</key><true/>\n"
	"\t<key>com.apple.applekeystore.selector.keybag_load</key><true/>\n"
	"\t<key>com.apple.keystoreish</key><true/>\n"
	"%s"
	"\t<key>last</key><true/>\n"
	"</dict></plist>";

struct prog {
	uint8_t proc[0x600] __attribute__((aligned(16)));
	uint8_t csb[0x100];
	uint8_t *ents;
};

/* a process whose file has these entitlements (xml 0: a signature without any) */
static struct prog *process(const char *xml, size_t len, int platform)
{
	struct prog *g = calloc(1, sizeof *g);
	if (xml) {
		g->ents = malloc(len + 8);
		uint32_t m = 0x7171defau, n = __builtin_bswap32((uint32_t)len + 8);
		memcpy(g->ents, &m, 4);
		memcpy(g->ents + 4, &n, 4);
		memcpy(g->ents + 8, xml, len);
		uint64_t p = (uint64_t)g->ents;
		memcpy(g->csb + 0xc0, &p, 8);
	}
	uint64_t vp = (uint64_t)g->csb, off = 0x4000;
	memcpy(g->proc + 0x5d8, &vp, 8);
	memcpy(g->proc + 0x5e0, &off, 8);
	g->proc[0x10] = (uint8_t)platform;
	return g;
}
static void done(struct prog *g) { free(g->ents); free(g); }
#define P(g) ((struct proc *)(g)->proc)

static void entitlements(void)
{
	char xml[8192];
	snprintf(xml, sizeof xml, XML, "");
	struct prog *p = process(xml, strlen(xml), 0), *plat = process(xml, strlen(xml), 1);
	anx_rules_platform_mark = 1;
	CHECK(!anx_ent_bool(P(p), "yes") && !anx_ent_bool(P(p), "last"), "declared true is held");
	const char *not_held[] = { "no", "text", "list", "nested", "inner", "commented", "number", "empty", "ye", "yess", "", "absent" };
	for (size_t i = 0; i < sizeof not_held / sizeof *not_held; i++)
		CHECK(anx_ent_bool(P(p), not_held[i]) == 1, "%s", not_held[i]);
	CHECK(anx_ent_bool(P(p), 0) == 1, "no key");

	CHECK(!anx_ent_string(P(p), "text", "one") && !anx_ent_string(P(p), "list", "one") && !anx_ent_string(P(p), "list", "two"), "strings");
	CHECK(anx_ent_string(P(p), "text", "on") && anx_ent_string(P(p), "text", "ones") && anx_ent_string(P(p), "list", "three") &&
	      anx_ent_string(P(p), "yes", "true") && anx_ent_string(P(p), "absent", "one"), "other strings");

	void *out = (void *)1;
	struct { const char *k; int rc; } obj[] = { { "text", 0 }, { "number", 0 }, { "no", 0 }, { "absent", 1 }, { "inner", 1 } };
	for (size_t i = 0; i < 5; i++) {
		CHECK(anx_ent_object(P(p), obj[i].k, &out) == obj[i].rc, "object %s", obj[i].k);
		CHECK(out == (obj[i].rc ? 0 : (void *)&value), "object %s out", obj[i].k);
	}
	CHECK(parsed == 3, "keys the program lacks never reach the parser (%d)", parsed);
	CHECK(anx_ent_object(P(p), "text", 0) == 1, "no out");

	/* responsibility keys: declared is not enough, the process must be platform code (our trust cache list) */
	const char *other = "com.apple.private.responsibility.set-to-other", *to_self = "com.apple.private.responsibility.set-to-self";
	CHECK(anx_ent_bool(P(p), other) == 1 && anx_ent_string(P(p), to_self, "one") == 1, "responsibility withheld");
	CHECK(anx_ent_object(P(p), other, &out) == 1, "responsibility object withheld");
	CHECK(!anx_ent_bool(P(plat), other) && !anx_ent_bool(P(plat), "yes"), "platform holds them");
	CHECK(!anx_ent_string(P(plat), to_self, "one") && !anx_ent_object(P(plat), other, &out), "platform string/object");
	CHECK(anx_ent_bool(P(plat), "com.apple.private.responsibility.set-arbitrary") == 1, "undeclared");
	CHECK(anx_ent_bool(0, other) == 1, "no process");
	/* the key bag keys (AppleKeyStore's gates) likewise */
	const char *kb[] = { "com.apple.keystore.lockunlock", "com.apple.applekeystore.selector.keybag_load" };
	for (int i = 0; i < 2; i++) {
		CHECK(anx_ent_bool(P(p), kb[i]) == 1 && anx_ent_bool(P(plat), kb[i]) == 0, "%s", kb[i]);
		CHECK(anx_ent_object(P(p), kb[i], &out) == 1, "%s object", kb[i]);
	}
	CHECK(anx_ent_bool(P(p), "com.apple.keystoreish") == 0, "only the key bag families");
	/* without the mark (damaged list, an update onto an install without one) nobody holds the key bag's keys: an
	 * ad-hoc program could otherwise unlock or replace bags through AppleKeyStore */
	anx_rules_platform_mark = 0;
	for (int i = 0; i < 2; i++)
		CHECK(anx_ent_bool(P(p), kb[i]) == 1 && anx_ent_bool(P(plat), kb[i]) == 1 && anx_ent_object(P(p), kb[i], &out) == 1,
		      "%s without the mark", kb[i]);
	CHECK(anx_ent_bool(P(p), "com.apple.keystoreish") == 0, "without the mark: only the key bag families");
	anx_rules_platform_mark = 1;
	done(p);
	done(plat);

	/* the other gated families, one block each: a gated key the ad-hoc program declares is not held, the same key
	 * from platform code is; a neighbour outside the family stays as declared */
	struct { const char *k; int gated; } fam[] = {
		{ "task_for_pid-allow", 1 }, { "com.apple.system-task-ports", 1 }, { "com.apple.system-task-ports.name.safe", 1 },
		{ "com.apple.system-task-ports.control", 1 }, { "com.apple.security.get-task-allow", 0 }, { "task_for_pid", 0 },
		{ "com.apple.private.amfi.can-load-cdhash", 1 }, { "com.apple.private.amfi.can-execute-cdhash", 1 },
		{ "com.apple.private.amfi.can-allow-task-for-pid", 1 }, { "com.apple.private.amfiX", 0 },
		{ "com.apple.rootless.install", 1 }, { "com.apple.rootless.install.heritable", 1 },
		{ "com.apple.rootless.storage.TCC", 1 }, { "com.apple.rootlessX", 0 },
		{ "com.apple.private.security.container-manager", 1 },
		{ "com.apple.private.security.storage.AppDataContainers", 1 },
		{ "com.apple.private.security.disk-device-access", 1 }, { "com.apple.security.app-sandbox", 0 },
	};
	char decl[4096] = "";
	for (size_t i = 0; i < sizeof fam / sizeof *fam; i++)
		snprintf(decl + strlen(decl), sizeof decl - strlen(decl), "\t<key>%s</key><true/>\n", fam[i].k);
	snprintf(xml, sizeof xml, XML, decl);
	struct prog *fp = process(xml, strlen(xml), 0), *fplat = process(xml, strlen(xml), 1);
	for (size_t i = 0; i < sizeof fam / sizeof *fam; i++) {
		CHECK(anx_ent_bool(P(fp), fam[i].k) == fam[i].gated, "%s", fam[i].k);
		CHECK(anx_ent_bool(P(fplat), fam[i].k) == 0, "%s platform", fam[i].k);
	}
	CHECK(!anx_ent_bool(P(fp), "yes") && !anx_ent_bool(P(fp), "last"), "the rest stays");
	/* without the mark nothing is platform, so the table is not applied: everyone holds what they declare (Apple's
	 * daemons keep their keys), as before the mark */
	anx_rules_platform_mark = 0;
	for (size_t i = 0; i < sizeof fam / sizeof *fam; i++)
		CHECK(anx_ent_bool(P(fp), fam[i].k) == 0 && anx_ent_bool(P(fplat), fam[i].k) == 0, "%s without the mark", fam[i].k);
	anx_rules_platform_mark = 1;
	done(fp);
	done(fplat);

	/* no entitlements in the signature; no signature; no file (the kernel) */
	struct prog *plain = process(0, 0, 0);
	CHECK(anx_ent_bool(P(plain), "yes") == 1 && anx_ent_object(P(plain), "yes", &out) == 1, "no entitlements");
	done(plain);
	struct prog *none = calloc(1, sizeof *none);
	CHECK(anx_ent_bool(P(none), "yes") == 1, "no file");
	free(none);
	CHECK(anx_ent_bool(0, "yes") == 1, "no process");
	/* cut off in the middle of a tag, as a damaged blob may be (the sanitizers watch the reads) */
	snprintf(xml, sizeof xml, XML, "");
	for (size_t n = 1; n < strlen(xml); n++) {
		struct prog *cut = process(xml, n, 0);
		anx_ent_bool(P(cut), "absent");
		anx_ent_string(P(cut), "list", "three");
		done(cut);
	}
}

/* An embedded signature: one CodeDirectory (version, team id `team`), then, if cms >= 0, the CMS slot with that many
 * bytes of content (0: the empty wrapper of an ad-hoc signature). Returns its length; *cd_at the CD's offset. */
static size_t signature(uint8_t *sb, const char *team, int cms, uint32_t version, size_t *cd_at)
{
#define BE(p, o, x) do { uint32_t v_ = __builtin_bswap32(x); memcpy((p) + (o), &v_, 4); } while (0)
	uint8_t cd[0x100] = { 0 };
	size_t n = 0x58;
	BE(cd, 0, 0xfade0c02u);
	BE(cd, 8, version);
	BE(cd, 0xc, 2);
	BE(cd, 0x14, 0x58);
	memcpy(cd + n, "com.anathema.csprobe", 21);
	n += 21;
	if (team) {
		BE(cd, 0x30, (uint32_t)n);
		memcpy(cd + n, team, strlen(team) + 1);
		n += strlen(team) + 1;
	}
	BE(cd, 4, (uint32_t)n);
	uint32_t count = 1 + (cms >= 0);
	size_t len = 12 + 8 * count;
	memset(sb, 0, len);
	BE(sb, 0, 0xfade0cc0u);
	BE(sb, 8, count);
	*cd_at = len;
	BE(sb, 16, (uint32_t)len);
	memcpy(sb + len, cd, n);
	len += n;
	if (cms >= 0) {
		BE(sb, 20, 0x10000u);
		BE(sb, 24, (uint32_t)len);
		BE(sb, len, 0xfade0b01u);
		BE(sb, len + 4, 8 + (uint32_t)cms);
		memset(sb + len + 8, 0x30, (size_t)cms);
		len += 8 + (size_t)cms;
	}
	BE(sb, 4, (uint32_t)len);
	return len;
}

/* what the kernel keeps as the blob's team id after the slot (xnu-12377 csblob_parse_teamid; none for platform) */
static const char *kernel_team_id(const uint8_t *cd, int platform)
{
	uint32_t ver = __builtin_bswap32(rd32(cd + 8)), off = __builtin_bswap32(rd32(cd + 0x30));
	return platform || ver < 0x20200 || !off ? 0 : (const char *)cd + off;
}

/* slot 0x1a8 on a blob of sig (size bytes readable, CD at cd_at) with category cat: returns the category after it,
 * *team the team id the kernel then keeps; sig is changed in place */
static uint32_t attach(uint8_t *sig, size_t cd_at, size_t size, int plat, uint32_t cat, const char **team, int *rc)
{
	uint8_t blob[0x100] = { 0 };
	uint64_t a = (uint64_t)sig, c = (uint64_t)(sig + cd_at), s = size;
	blob[0x20] = (uint8_t)plat;
	memcpy(blob + 0xe0, &cat, 4);
	memcpy(blob + 0x40, &s, 8);
	memcpy(blob + 0x50, &a, 8);
	memcpy(blob + 0xa0, &c, 8);
	*rc = anx_adjust_context(0, (struct cs_blob *)blob);
	*team = kernel_team_id(sig + cd_at, plat);
	for (int i = 0; i < 0x100; i++)
		if (blob[i] && !(i >= 0xe0 && i < 0xe4) && i != 0x20 && !(i >= 0x40 && i < 0x58) && !(i >= 0xa0 && i < 0xa8))
			CHECK(0, "byte %#x of the blob changed", i);
	return rd32(blob + 0xe0);
}

static void signatures(void)
{
	const char *T = "ANXTEST001", *team;
	uint8_t adhoc[512], linker[512], cms[2048], work[2048];
	size_t ad_at, li_at, cm_at;
	size_t ad = signature(adhoc, T, 0, 0x20400, &ad_at), li = signature(linker, T, -1, 0x20400, &li_at),
	       cm = signature(cms, T, 0x400, 0x20400, &cm_at);
	int rc;
#define RUN(sig, n, at, plat, cat) (memcpy(work, sig, n), attach(work, at, n, plat, cat, &team, &rc))

	/* mark off: every signature PLATFORM, an ad-hoc program keeps the team id it wrote */
	anx_rules_platform_mark = 0;
	CHECK(RUN(adhoc, ad, ad_at, 0, 0) == 1 && rc == 0 && team && !strcmp(team, T) && !memcmp(work, adhoc, ad), "off: ad hoc");
	CHECK(RUN(adhoc, ad, ad_at, 1, 0) == 1, "off: platform");

	anx_rules_platform_mark = 1;
	/* platform code PLATFORM, ad-hoc code NONE */
	CHECK(RUN(adhoc, ad, ad_at, 1, 0) == ANX_CAT_PLATFORM && rc == 0 && !team && !memcmp(work, adhoc, ad), "on: platform");
	/* ad hoc and linker-signed: no team id; only the low byte of the CD's teamOffset changed */
	uint8_t *sigs[] = { adhoc, linker };
	size_t lens[] = { ad, li }, ats[] = { ad_at, li_at };
	for (int i = 0; i < 2; i++) {
		CHECK(RUN(sigs[i], lens[i], ats[i], 0, 0) == ANX_CAT_NONE && rc == 0 && !team, "on: %s", i ? "linker" : "ad hoc");
		int changed = 0, where = -1;
		for (size_t j = 0; j < lens[i]; j++)
			if (work[j] != sigs[i][j])
				changed++, where = (int)j;
		CHECK(changed == 1 && where == (int)(ats[i] + 0x33), "only teamOffset changed (%d at %d)", changed, where);
	}
	/* a CMS signature keeps its team id (not verified here) and gets NONE, or keeps the category the kext gave */
	CHECK(RUN(cms, cm, cm_at, 0, 0) == ANX_CAT_NONE && team && !strcmp(team, T) && !memcmp(work, cms, cm), "cms");
	for (uint32_t cat = 4; cat <= 6; cat += 2)
		CHECK(RUN(cms, cm, cm_at, 0, cat) == cat && team && !strcmp(team, T), "cms keeps category %u", cat);
	/* no team id to begin with, or a CD too old to have one: nothing to change */
	uint8_t s2[512];
	size_t at2, n2 = signature(s2, 0, 0, 0x20400, &at2);
	CHECK((RUN(s2, n2, at2, 0, 0), !team && !memcmp(work, s2, n2)), "no team id");
	n2 = signature(s2, T, 0, 0x20100, &at2);
	CHECK((RUN(s2, n2, at2, 0, 0), !team && !memcmp(work, s2, n2)), "old CD");
	/* what it cannot read it leaves alone: a superblob longer than the blob, a CD outside it, damaged magics */
	for (size_t n = 0; n < ad; n++) {
		memcpy(work, adhoc, ad);
		attach(work, ad_at, n, 0, 0, &team, &rc);
		CHECK(!memcmp(work, adhoc, ad), "size %zu", n);
	}
	memcpy(work, adhoc, ad);
	attach(work, ad - 8, ad, 0, 0, &team, &rc);
	CHECK(!memcmp(work, adhoc, ad), "CD outside");
	size_t bad_at[] = { 0, ad_at };
	for (int i = 0; i < 2; i++) {
		memcpy(work, adhoc, ad);
		work[bad_at[i]] ^= 1;
		uint8_t keep[512];
		memcpy(keep, work, ad);
		attach(work, ad_at, ad, 0, 0, &team, &rc);
		CHECK(!memcmp(work, keep, ad), "bad magic at %zu", bad_at[i]);
	}
	CHECK(anx_adjust_context(0, 0) == 0, "no blob");
}

/* slot 0x1a8 gives a blob its entitlements once, and says whether it is platform code */
static void entitlements_object(void)
{
	const char *x = "<plist><dict><key>a</key><true/></dict></plist>";
	struct prog *g = process(x, strlen(x), 0), *plain = process(0, 0, 0);
	struct cs_blob *b = (struct cs_blob *)g->csb;
	int have;
	anx_rules_platform_mark = 1;
	for (int plat = 0; plat < 2; plat++) {
		g->csb[0x20] = (uint8_t)plat;
		attached.calls = 0;
		CHECK(anx_adjust_context(0, b) == 0 && attached.calls == 1 && attached.blob == b && attached.platform == plat &&
		      attached.n == strlen(x) && !memcmp(attached.xml, x, attached.n), "attached, platform %d", plat);
	}
	attached.calls = 0;
	anx_adjust_context(&have, b);
	CHECK(!attached.calls, "a blob that has one keeps it");
	anx_adjust_context(0, (struct cs_blob *)plain->csb);
	CHECK(!attached.calls, "no entitlements, no object");
	g->ents[0] ^= 1;
	anx_adjust_context(0, b);
	CHECK(!attached.calls, "not an entitlements blob");
	const char *key = "com.apple.private.security.storage.TCC", *kb = "com.apple.keystore.lockunlock";
	CHECK(anx_ent_withheld(key, 0) && !anx_ent_withheld(key, 1) && !anx_ent_withheld("com.apple.private.tcc.allow", 0), "withheld");
	anx_rules_platform_mark = 0;
	CHECK(!anx_ent_withheld(key, 0) && anx_ent_withheld(kb, 0) && anx_ent_withheld(kb, 1), "withheld without the mark");
	anx_rules_platform_mark = 1;
	done(g);
	done(plain);
}

int main(void)
{
	entitlements();
	entitlements_object();
	signatures();
	printf("amfi_rules_test: %d failures\n", fails);
	return fails != 0;
}
