/* Host test: devid.c (anx_ents_check, at exec) and amfi_rules.c (the kernel's questions) see the same dictionary in a
 * program's XML entitlements: fixed cases, then dictionaries put together at random from tags in every spelling. */
#include "../amfi_rules.h"
#include "../devid.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cs_blob *ubc_cs_blob_get(void *vp, int cpu, int sub, long long off) { (void)cpu; (void)sub; (void)off; return vp; }
int csproc_get_platform_binary(struct proc *p) { (void)p; return 0; }
int csblob_get_platform_binary(struct cs_blob *b) { (void)b; return 0; }
const uint8_t *csblob_get_addr(struct cs_blob *b) { (void)b; return 0; }
unsigned long csblob_get_size(struct cs_blob *b) { (void)b; return 0; }
const uint8_t *csblob_get_code_directory(struct cs_blob *b) { (void)b; return 0; }
void anx_attach_entitlements(struct cs_blob *b, const char *xml, size_t n, int platform) { (void)b; (void)xml; (void)n; (void)platform; }
void *anx_xml_copy_value(const char *xml, size_t n, const char *key) { (void)xml; (void)n; return (void *)(uintptr_t)key; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static void be(uint8_t *p, size_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }

#define CLAIM "com.apple.private.example"
#define OPEN "com.apple.security.example"
static void *work;
enum { RUNS = 1, HELD = 2, OPEN_HELD = 4 };
/* what the two say about a program with this XML and no other entitlements */
static int ask(const char *xml, size_t n)
{
	size_t len = 28 + n;
	uint8_t *sb = malloc(len), proc[0x600] __attribute__((aligned(16))) = {0}, csb[0x100] __attribute__((aligned(16))) = {0};
	struct proc *p = (struct proc *)proc;
	uint64_t e = (uint64_t)(sb + 20), vp = (uint64_t)csb;
	char key[64];
	void *out = 0;
	int r;
	be(sb, 0xfade0cc0), be(sb + 4, len), be(sb + 8, 1), be(sb + 12, 5), be(sb + 16, 20), be(sb + 20, 0xfade7171), be(sb + 24, 8 + n);
	memcpy(sb + 28, xml, n);
	memcpy(csb + 0xc0, &e, 8), memcpy(proc + 0x5d8, &vp, 8);
	r = anx_ents_check(sb, len, work, key) == ANX_DV_OK ? RUNS : 0;
	if (!anx_ent_bool(p, CLAIM) || !anx_ent_string(p, CLAIM, "a") || !anx_ent_object(p, CLAIM, &out))
		r |= HELD;
	if (!anx_ent_bool(p, OPEN) || !anx_ent_string(p, OPEN, "a"))
		r |= OPEN_HELD;
	free(sb);
	return r;
}

#define TOP "<plist version=\"1.0\"><dict>"
#define END "</dict></plist>"
#define YES "<key>" CLAIM "</key><true/>"
#define O "<key>" OPEN "</key>"

int main(void)
{
	static const struct { const char *xml; int want; } c[] = {
		{TOP O "<true/>" END, RUNS | OPEN_HELD},
		{TOP O "<string>a</string>" END, RUNS | OPEN_HELD},
		{TOP O "<array><string>b</string><string>a</string></array>" END, RUNS | OPEN_HELD},
		{TOP O "<array><array><string>a</string></array></array>" END, RUNS},
		{TOP YES END, HELD},
		{TOP O "<dict>" YES "</dict>" END, RUNS},
		/* the spellings a Mac runs too: white space in tags, comments between them */
		{"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
		 TOP "<key >" OPEN "</key ><true />" END "\n", RUNS | OPEN_HELD},
		{TOP "<!-- <dict> -->" O "<!-- c --><true/>" END, RUNS | OPEN_HELD},
		{TOP O "<dict >" YES "</dict>" END, RUNS},
		{TOP O "<dict>" YES "</dict >" O "<true/>" END, RUNS},
		{TOP O "<array ><dict\n>" YES "</dict></array>" END, RUNS},
		{TOP O "<dict><!--> </dict> -->" YES "</dict>" END, RUNS},
		{"\xef\xbb\xbf<dict>" O "<true/></dict>", RUNS | OPEN_HELD},
		/* a key twice (KeePassXC 2.5): the kernel's questions get the first entry, at exec every entry is judged */
		{TOP O "<true/>" O "<false/>" END, RUNS | OPEN_HELD},
		{TOP O "<false/>" O "<true/>" END, RUNS},
		{TOP O "<string>a</string>" O "<string>b</string>" END, RUNS | OPEN_HELD},
		{TOP O "<string>b</string>" O "<string>a</string>" END, RUNS},
		{TOP YES "<key>" CLAIM "</key><false/>" END, HELD},
		{TOP O "<true/>" YES O "<false/>" END, HELD | OPEN_HELD},
		/* never written by codesign: refused */
		{TOP O "<dict a=\"\">" YES "</dict>" END, 0},
		{TOP O "<dict ID=\"1\"/>" END, 0},
		{TOP O "<dict><?x </dict>" YES "</dict>" END, 0},
		{TOP O "<dict><?x </dict>?>" YES "</dict>" END, 0},
		{TOP O "<dict><!x </dict>" YES "</dict>" END, 0},
		{TOP "<?x?>" O "<true/>" END, 0},
		{"<?xml <dict>?>" TOP O "<true/>" END, 0},
		{"<!DOCTYPE plist [<!ENTITY a \"b\">]>" TOP O "<true/>" END, 0},
		{"<plist version=\"<dict>\">" "<dict>" O "<true/>" END, 0},
		{TOP O "<string><![CDATA[a]]></string>" END, 0},
	};
	static const char *const PART[] = {"<dict>", "</dict>", "<dict >", "</dict >", "<dict/>", "<dict />", "<dict a=\"b\">", "<array>", "</array>", "<array >", "</array\t>", "<array/>",
		"<!-- -->", "<!---->", "<!-->", "-->", "<!-- <dict> -->", "<!-- </dict> -->", "<?x?>", "<?x </dict>", "<?x <dict>?>", "<!x </dict>", "<!x <dict>>", "<![CDATA[", "]]>", " ", "x", "&lt;",
		YES, YES, YES, "<key>" CLAIM "</key><string>a</string>", "<key >" CLAIM "</key ><true />", "<key>" CLAIM "</key>", "<key>" CLAIM "&#x2e;</key><true/>",
		O, O, O, O "<true/>", O "<dict>", O "<dict >", O "<array>", O "<array ><dict >", "</dict></array>", "<key>", "</key>", "<true/>", "<string>", "</string>", "<string/>", "<string>a</string>", END, "<plist>", "</plist>", TOP, "<", ">", "/"};
	unsigned long long seed = 1, runs = 0, held = 0, both = 0;
	work = malloc(anx_devid_work_size());
	anx_rules_platform_mark = 1;
	for (size_t i = 0; i < sizeof c / sizeof *c; i++) {
		int r = ask(c[i].xml, strlen(c[i].xml));
		if (c[i].want == 0 && !(r & RUNS)) /* a program that never starts asks nothing */
			r = 0;
		CHECK(r == c[i].want, "case %zu: %d, want %d: %s", i, r, c[i].want, c[i].xml);
	}
	for (int i = 0; i < 400000; i++) {
		char x[2048] = TOP;
		int r, parts;
		seed = seed * 6364136223846793005ull + 1442695040888963407ull;
		parts = 1 + (int)(seed >> 60);
		for (int k = 0; k < parts; k++) {
			seed = seed * 6364136223846793005ull + 1442695040888963407ull;
			strcat(x, PART[(seed >> 33) % (sizeof PART / sizeof *PART)]);
		}
		if (seed >> 63)
			strcat(x, "</dict>");
		strcat(x, END);
		r = ask(x, strlen(x));
		runs += r & RUNS, held += !!(r & HELD), both += (r & (RUNS | HELD)) == (RUNS | HELD);
		CHECK((r & (RUNS | HELD)) != (RUNS | HELD), "the two differ: %s", x);
		if (fails > 10)
			break;
	}
	CHECK(runs > 1000 && held > 1000, "the random cases are of no use: %llu run, %llu held", runs, held);
	free(work);
	printf("ents_readers_test: %llu of the random dictionaries run, %llu hold the claim, %llu both, %d failures\n", runs, held, both, fails);
	return fails != 0;
}
