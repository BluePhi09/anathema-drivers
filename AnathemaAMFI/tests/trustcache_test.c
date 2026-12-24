/* Host test of AnathemaAMFI's trust cache (trustcache.c): table checks, lookup, and AMFI call 95's argument
 * handling against a simulated user address space. tests/run.sh builds and runs it.
 *
 *   trustcache_test                         the built-in cases
 *   trustcache_test FILE [HEX | !HEX ...]   also load FILE (as written by anathema-media) and check that each HEX
 *                                           cdhash is answered 1 and each !HEX is answered 0, through call 95 */
#include "../trustcache.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------------------------------------------------------- a fake user address space */

#define UBASE 0x7ff000000000ull
#define USIZE 4096
static uint8_t umem[USIZE];
static int copies_out;

static int fake_in(uint64_t ua, void *k, size_t n, void *ctx) {
    (void)ctx;
    if (ua < UBASE || ua - UBASE > USIZE || n > USIZE - (ua - UBASE)) return ANX_EFAULT;
    memcpy(k, umem + (ua - UBASE), n);
    return 0;
}
static int fake_out(const void *k, uint64_t ua, size_t n, void *ctx) {
    (void)ctx;
    if (ua < UBASE || ua - UBASE > USIZE || n > USIZE - (ua - UBASE)) return ANX_EFAULT;
    memcpy(umem + (ua - UBASE), k, n);
    copies_out++;
    return 0;
}

static void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint64_t get64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }

/* lay out a call as 27.3's library does: block at `at`, hash buffer (64 bytes, zero padded) at `hat` */
static uint64_t setup(size_t at, size_t hat, const uint8_t *hash, uint32_t len) {
    memset(umem, 0x5a, sizeof umem);
    memset(umem + hat, 0, 64);
    memcpy(umem + hat, hash, 20);
    put64(umem + at, UBASE + hat);
    put32(umem + at + 8, len);
    memset(umem + at + 12, 0xaa, 4);
    put64(umem + at + 16, 0);
    return UBASE + at;
}

/* ---------------------------------------------------------------- building tables */

static uint8_t *table(const uint8_t (*h)[20], uint32_t n, size_t *len) {
    size_t l = ANX_TC_HEADER + (size_t)n * ANX_TC_ENTRY + ANX_TC_TRAILER;
    uint8_t *b = calloc(1, l);
    memcpy(b, "ANTC", 4);
    put32(b + 4, 1);
    for (int i = 0; i < 16; i++) b[8 + i] = (uint8_t)(0xc0 + i);
    put32(b + 24, n);
    for (uint32_t i = 0; i < n; i++) {
        memcpy(b + ANX_TC_HEADER + i * ANX_TC_ENTRY, h[i], 20);
        b[ANX_TC_HEADER + i * ANX_TC_ENTRY + 20] = 2;
        b[ANX_TC_HEADER + i * ANX_TC_ENTRY + 21] = 1;
    }
    anx_sha256(b, l - ANX_TC_TRAILER, b + l - ANX_TC_TRAILER);
    *len = l;
    return b;
}

static void hexs(const uint8_t *d, size_t n, char *o) { for (size_t i = 0; i < n; i++) snprintf(o + 2 * i, 3, "%02x", d[i]); }

static void test_sha256(void) {
    uint8_t d[32];
    char s[65];
    anx_sha256((const uint8_t *)"", 0, d);
    hexs(d, 32, s);
    assert(!strcmp(s, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"));
    anx_sha256((const uint8_t *)"abc", 3, d);
    hexs(d, 32, s);
    assert(!strcmp(s, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    /* 56 bytes: the length no longer fits the first padding block */
    const char *m = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    anx_sha256((const uint8_t *)m, strlen(m), d);
    hexs(d, 32, s);
    assert(!strcmp(s, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
}

static uint8_t H[300][20];

static void make_hashes(void) {
    /* ascending: first byte i/2, the rest varies; with neighbours that differ only in the last byte */
    for (int i = 0; i < 300; i++) {
        memset(H[i], 0x11 * (i % 3), 20);
        H[i][0] = (uint8_t)(i / 2);
        H[i][1] = (uint8_t)(i % 2);
        H[i][19] = (uint8_t)(0x40 + (i & 0x3f)); /* never all-zero or all-0xff */
    }
}

static void test_load_and_lookup(void) {
    struct anx_tc t;
    size_t l;
    uint8_t *b = table(H, 300, &l);
    assert(anx_tc_load(&t, b, l) == ANX_TC_OK && t.count == 300 && t.uuid[0] == 0xc0 && t.uuid[15] == 0xcf);
    for (int i = 0; i < 300; i++) assert(anx_tc_contains(&t, H[i]));
    uint8_t x[20];
    for (int i = 0; i < 300; i++) {
        memcpy(x, H[i], 20);
        x[19] ^= 0x80; /* a near miss on every entry */
        assert(!anx_tc_contains(&t, x));
    }
    memset(x, 0, 20);
    assert(!anx_tc_contains(&t, x));
    memset(x, 0xff, 20);
    assert(!anx_tc_contains(&t, x));

    /* fail closed: a flipped bit in any byte (a different bit position each byte) gives no table */
    for (size_t i = 0; i < l; i++) {
        uint8_t bit = (uint8_t)(1 << (i % 8));
        b[i] ^= bit;
        assert(anx_tc_load(&t, b, l) != ANX_TC_OK && t.count == 0 && t.entries == 0);
        assert(!anx_tc_contains(&t, H[0]));
        b[i] ^= bit;
    }
    assert(anx_tc_load(&t, b, l - 1) == ANX_TC_SIZE);
    assert(anx_tc_load(&t, b, 10) == ANX_TC_SHORT);
    assert(anx_tc_load(&t, 0, 0) == ANX_TC_ABSENT && t.count == 0);
    free(b);

    /* a duplicate and an out-of-order pair, each with a correct checksum */
    uint8_t d[3][20];
    memcpy(d[0], H[0], 20); memcpy(d[1], H[5], 20); memcpy(d[2], H[5], 20);
    b = table(d, 3, &l);
    assert(anx_tc_load(&t, b, l) == ANX_TC_ORDER && t.count == 0);
    free(b);
    memcpy(d[2], H[1], 20);
    b = table(d, 3, &l);
    assert(anx_tc_load(&t, b, l) == ANX_TC_ORDER);
    free(b);
    /* an entry count past the limit (checked before the size) */
    b = table(H, 1, &l);
    put32(b + 24, ANX_TC_MAX_ENTRIES + 1);
    assert(anx_tc_load(&t, b, l) == ANX_TC_TOO_MANY);
    /* version and reserved are checked even though the checksum would catch them */
    b[24] = 1; b[25] = b[26] = b[27] = 0;
    put32(b + 4, 2);
    assert(anx_tc_load(&t, b, l) == ANX_TC_VERSION);
    put32(b + 4, 1); put32(b + 28, 1);
    assert(anx_tc_load(&t, b, l) == ANX_TC_RESERVED);
    free(b);
    /* the empty table is valid and finds nothing */
    b = table(H, 0, &l);
    assert(anx_tc_load(&t, b, l) == ANX_TC_OK && t.count == 0 && !anx_tc_contains(&t, H[0]));
    free(b);
}

static void test_call95(void) {
    struct anx_tc t;
    size_t l;
    uint8_t *b = table(H, 300, &l), got[20];
    int found;
    assert(anx_tc_load(&t, b, l) == ANX_TC_OK);

    /* found: result 1, return 0, nothing else in the block or around it changed */
    uint64_t a = setup(64, 512, H[123], 20);
    uint8_t before[USIZE];
    memcpy(before, umem, USIZE);
    copies_out = 0;
    assert(anx_tc_call95(&t, a, fake_in, fake_out, 0, got, &found) == 0 && found == 1 && copies_out == 1);
    assert(get64(umem + 64 + 16) == 1 && !memcmp(got, H[123], 20));
    memcpy(before + 64 + 16, umem + 64 + 16, 8);
    assert(!memcmp(before, umem, USIZE));

    /* not found: result 0 written over whatever the caller left there */
    uint8_t miss[20];
    memcpy(miss, H[7], 20);
    miss[10] ^= 1;
    a = setup(64, 512, miss, 20);
    put64(umem + 64 + 16, 0xdeadbeefcafef00dull);
    assert(anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, &found) == 0 && found == 0);
    assert(get64(umem + 64 + 16) == 0);

    /* lengths 20..64 are taken, only the first 20 bytes count */
    for (uint32_t len = 0; len < 80; len++) {
        a = setup(200, 1000, H[0], len);
        umem[1000 + 20] = 0x77; /* past the cdhash: ignored */
        int e = anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, &found);
        if (len < 20 || len > 64) assert(e == ANX_EINVAL && get64(umem + 200 + 16) == 0);
        else assert(e == 0 && get64(umem + 200 + 16) == 1);
    }

    /* an unaligned block works (the kernel copies bytes) */
    a = setup(33, 700, H[299], 20);
    assert(anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, &found) == 0 && get64(umem + 33 + 16) == 1);

    /* faults: block unreadable, hash unreadable, result unwritable -> EFAULT */
    assert(anx_tc_call95(&t, 0, fake_in, fake_out, 0, 0, 0) == ANX_EFAULT);
    assert(anx_tc_call95(&t, UBASE + USIZE - 8, fake_in, fake_out, 0, 0, 0) == ANX_EFAULT);
    a = setup(64, 512, H[1], 20);
    put64(umem + 64, 0x1000);
    assert(anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, 0) == ANX_EFAULT);
    put64(umem + 64, UBASE + USIZE - 10); /* hash runs off the end */
    assert(anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, 0) == ANX_EFAULT);
    /* a block that ends 4 bytes before the result field: readable 24 bytes need the whole block */
    a = setup(USIZE - 24, 512, H[1], 20);
    assert(anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, &found) == 0 && found == 1);
    assert(anx_tc_call95(&t, a + 4, fake_in, fake_out, 0, 0, 0) == ANX_EFAULT);

    /* no table: every query answers 0 (and still returns 0) */
    struct anx_tc none;
    anx_tc_load(&none, 0, 0);
    a = setup(64, 512, H[123], 20);
    put64(umem + 64 + 16, 5);
    assert(anx_tc_call95(&none, a, fake_in, fake_out, 0, 0, &found) == 0 && found == 0 && get64(umem + 64 + 16) == 0);
    free(b);
}

/* P4: which listed signatures get CS_PLATFORM_BINARY, and that nothing else changes */
/* the marking is on unless the boot argument says 0 (owner, 2026-12-21) */
static void test_platform_on(void) {
    assert(anx_tc_platform_on(0, 0) == 1);  /* no boot argument: on */
    assert(anx_tc_platform_on(1, 1) == 1);
    assert(anx_tc_platform_on(1, 2) == 1);
    assert(anx_tc_platform_on(1, 0) == 0);  /* anx_tc_platform=0: off */
}

static void test_platform_mark(void) {
    static const uint8_t kinds[] = { ANX_TC_FLAG_M27AOT, ANX_TC_FLAG_APPLE, ANX_TC_FLAG_APPLE_PATCHED,
                                     ANX_TC_FLAG_APPLE | ANX_TC_FLAG_NO_PLATFORM, ANX_TC_FLAG_M27AOT | ANX_TC_FLAG_NO_PLATFORM,
                                     0, 0x10, ANX_TC_FLAG_M27AOT | ANX_TC_FLAG_APPLE_PATCHED };
    static const int marks[] = { 1, 1, 1, 0, 0, 0, 0, 1 };
    enum { N = sizeof kinds };
    struct anx_tc t;
    size_t l;
    uint8_t *b = table(H, N, &l);
    for (int i = 0; i < N; i++) b[ANX_TC_HEADER + i * ANX_TC_ENTRY + 21] = kinds[i];
    anx_sha256(b, l - ANX_TC_TRAILER, b + l - ANX_TC_TRAILER);
    assert(anx_tc_load(&t, b, l) == ANX_TC_OK && t.count == N);
    const uint32_t before = 0x1 | 0x2 | 0x200 | 0x300000; /* valid, adhoc, ... : whatever the kernel set stays */
    for (int i = 0; i < N; i++) {
        uint32_t f = before;
        assert(anx_tc_flags(&t, H[i]) == kinds[i]);
        assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[i], &f) == marks[i]);
        assert(f == (marks[i] ? (before | ANX_CS_PLATFORM_BINARY | ANX_CS_SIGNED | ANX_CS_HARD | ANX_CS_KILL) : before));
        /* a mapping without an exec (CPU_TYPE_ANY) is decided the same way */
        f = before;
        assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_ANY, H[i], &f) == marks[i]);
        /* any other cpu type is not the call this expects: left alone */
        f = before;
        assert(anx_tc_platform_mark(&t, 0x0100000c, H[i], &f) == 0 && f == before);
        assert(anx_tc_platform_mark(&t, 7, H[i], &f) == 0 && f == before);
    }
    /* already platform stays platform, nothing is cleared */
    /* a marked program is killed on its first page that does not match the signature (CS_KILL) and never gets that
     * page (CS_HARD): a changed copy that keeps the original signature keeps the cdhash, so the mark alone would let
     * it run on as a platform binary after cs_invalid_page took only CS_VALID away */
    uint32_t f = 0x1;
    assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[0], &f) == 1 && (f & ANX_CS_KILL) && (f & ANX_CS_HARD));
    f = ANX_CS_PLATFORM_BINARY | 1;
    assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[3], &f) == 0 && f == (ANX_CS_PLATFORM_BINARY | 1));
    /* not listed: a near miss of a marked entry (a tampered and re-signed copy has another cdhash) */
    uint8_t x[20];
    memcpy(x, H[0], 20);
    x[19] ^= 1;
    f = before;
    assert(anx_tc_flags(&t, x) == -1 && anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, x, &f) == 0 && f == before);
    assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, 0, &f) == 0 && f == before);
    assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[0], 0) == 0);
    /* a rejected table marks nothing */
    b[ANX_TC_HEADER + 21] ^= 0x40;
    assert(anx_tc_load(&t, b, l) == ANX_TC_CHECKSUM);
    f = before;
    assert(anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[0], &f) == 0 && f == before);
    free(b);
}

static int unhex(const char *s, uint8_t *o) {
    if (strlen(s) != 40) return -1;
    for (int i = 0; i < 20; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        o[i] = (uint8_t)v;
    }
    return 0;
}

static int test_file(int argc, char **argv) {
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 1; }
    static uint8_t buf[64 << 20];
    size_t l = fread(buf, 1, sizeof buf, f);
    fclose(f);
    struct anx_tc t;
    int s = anx_tc_load(&t, buf, l);
    char u[33];
    hexs(t.uuid, 16, u);
    printf("%s: %s, %u entries, uuid %s\n", argv[1], anx_tc_reason(s), t.count, u);
    if (s != ANX_TC_OK) return 1;
    for (int i = 2; i < argc; i++) {
        int want = argv[i][0] != '!';
        uint8_t h[20];
        int found = -1;
        if (unhex(argv[i] + !want, h)) { fprintf(stderr, "bad cdhash %s\n", argv[i]); return 1; }
        uint64_t a = setup(64, 512, h, 20);
        if (anx_tc_call95(&t, a, fake_in, fake_out, 0, 0, &found) || found != want || get64(umem + 80) != (uint64_t)want) {
            fprintf(stderr, "%s: answered %d, want %d\n", argv[i], found, want);
            return 1;
        }
    }
    return 0;
}

/* the kext's slot: empty, with a list, and sizes that do not fit. Nothing is marked unless the list is good. */
static void test_slot(void) {
    static uint8_t slot[ANX_TC_SLOT_HEADER + 4096];
    size_t len;
    uint8_t *b = table((const uint8_t (*)[20])H, 9, &len);
    struct anx_tc t;
    uint32_t room = 4096, n = (uint32_t)len, big = 4097, fl = 0;
    memcpy(slot + 16, &room, 4);
    assert(anx_tc_load_slot(&t, slot, sizeof slot) == ANX_TC_ABSENT && t.count == 0);
    assert(!anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[0], &fl) && fl == 0);
    memcpy(slot + 20, &n, 4);
    memcpy(slot + ANX_TC_SLOT_HEADER, b, len);
    assert(anx_tc_load_slot(&t, slot, sizeof slot) == ANX_TC_OK && t.count == 9 && anx_tc_contains(&t, H[0]));
    slot[ANX_TC_SLOT_HEADER + 40] ^= 1;
    assert(anx_tc_load_slot(&t, slot, sizeof slot) != ANX_TC_OK && t.count == 0 && !anx_tc_contains(&t, H[0]));
    assert(!anx_tc_platform_mark(&t, ANX_CPU_TYPE_X86_64, H[0], &fl) && fl == 0);
    slot[ANX_TC_SLOT_HEADER + 40] ^= 1;
    memcpy(slot + 20, &big, 4);
    assert(anx_tc_load_slot(&t, slot, sizeof slot) == ANX_TC_SLOT && t.count == 0);
    memcpy(slot + 20, &n, 4);
    assert(anx_tc_load_slot(&t, slot, sizeof slot - 1) == ANX_TC_SLOT && t.count == 0);
    assert(anx_tc_load_slot(&t, slot, 10) == ANX_TC_SLOT && t.count == 0);
    assert(anx_tc_load_slot(&t, 0, 0) == ANX_TC_SLOT && t.count == 0);
    free(b);
}

int main(int argc, char **argv) {
    make_hashes();
    test_sha256();
    test_load_and_lookup();
    test_call95();
    test_slot();
    test_platform_on();
    test_platform_mark();
    if (argc > 1) return test_file(argc, argv);
    printf("trustcache_test: ok\n");
    return 0;
}
