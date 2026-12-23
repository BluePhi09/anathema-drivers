/* Host test of devid.c on the signatures tests/mkdevid.py makes with its own throwaway root (no Apple certificate).
 *   devid_test DIR      (DIR = mkdevid.py's output)
 * Every case must give the status, category, CS flags and team mkdevid.py expects; then the valid signature is cut
 * short and has each byte changed in turn (with the sanitizers in tests/run.sh, any read outside it fails the run), and
 * no change inside the CodeDirectory may still verify. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../devid.h"
#include "../trustcache.h"

static int fails;
static void be32_put(unsigned char *p, unsigned v) { p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v; }
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* the exec hook's answer for a checked signature (anx_devid_exec_verdict): a refusal is EPERM with a fatal description
 * naming the program and why (without one xnu runs the refused program on as unsigned code); anx_devid_refuse=0 runs it */
static void exec_verdict_is(const char *name, const struct anx_devid_result *r, int refused) {
    char d[ANX_REFUSAL_MAX], tiny[8] = {0};
    memset(d, 0x55, sizeof d - 1), d[sizeof d - 1] = 0;
    int e = anx_devid_exec_verdict(r, 1, name, d, sizeof d);
    CHECK(e == (refused ? ANX_EPERM : 0), "%s: exec verdict %d, refuse %d", name, e, refused);
    if (e) {
        CHECK(!strncmp(d, "AnathemaAMFI: ", 14) && strstr(d, name) && strstr(d, anx_devid_reason(r->status)) &&
              (!r->key[0] || strstr(d, r->key)), "%s: fatal description '%s'", name, d);
        CHECK(anx_devid_exec_verdict(r, 1, name, tiny, sizeof tiny) == ANX_EPERM && strlen(tiny) == sizeof tiny - 1,
              "%s: description cut to fit", name);
    }
    CHECK(anx_devid_exec_verdict(r, 0, name, d, sizeof d) == 0, "%s: exec verdict with anx_devid_refuse=0", name);
}

static unsigned char *slurp(const char *dir, const char *name, size_t *n) {
    char path[1024];
    FILE *f;
    unsigned char *b;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    if (!(f = fopen(path, "rb"))) { printf("cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(*n ? *n : 1);
    if (fread(b, 1, *n, f) != *n) exit(2);
    fclose(f);
    return b;
}

static const struct { const char *name; int st; } ST[] = {
    {"OK", ANX_DV_OK}, {"NO_CMS", ANX_DV_NO_CMS}, {"SUPERBLOB", ANX_DV_SUPERBLOB}, {"CMS", ANX_DV_CMS},
    {"DIGEST", ANX_DV_DIGEST}, {"AGILITY", ANX_DV_AGILITY}, {"SIGNATURE", ANX_DV_SIGNATURE},
    {"ALGORITHM", ANX_DV_ALGORITHM}, {"CHAIN", ANX_DV_CHAIN}, {"ANCHOR", ANX_DV_ANCHOR}, {"LINK", ANX_DV_LINK},
    {"CA", ANX_DV_CA}, {"EXTENSION", ANX_DV_EXTENSION}, {"POLICY", ANX_DV_POLICY}, {"KIND", ANX_DV_KIND},
    {"TEAM", ANX_DV_TEAM}, {"ENT_FORMAT", ANX_DV_ENT_FORMAT}, {"ENT_PLATFORM", ANX_DV_ENT_PLATFORM},
    {"ENT_PROFILE", ANX_DV_ENT_PROFILE},
};
static int status_of(const char *s) {
    for (size_t i = 0; i < sizeof ST / sizeof ST[0]; i++)
        if (!strcmp(ST[i].name, s)) return ST[i].st;
    printf("unknown status %s\n", s);
    exit(2);
}

static const struct { const char *name; int st; } PF[] = {
    {"OK", ANX_PF_OK}, {"NOT_ASKED", ANX_PF_NOT_ASKED}, {"NONE", ANX_PF_NONE}, {"CMS", ANX_PF_CMS},
    {"SIGNATURE", ANX_PF_SIGNATURE}, {"CHAIN", ANX_PF_CHAIN}, {"TIME", ANX_PF_TIME}, {"PLIST", ANX_PF_PLIST},
    {"NO_APPID", ANX_PF_NO_APPID}, {"EXPIRED", ANX_PF_EXPIRED}, {"DEVICE", ANX_PF_DEVICE},
    {"NO_DEVICES", ANX_PF_NO_DEVICES}, {"LEAF", ANX_PF_LEAF}, {"ENTITLEMENT", ANX_PF_ENTITLEMENT},
};
static int pf_of(const char *s) {
    for (size_t i = 0; i < sizeof PF / sizeof PF[0]; i++)
        if (!strcmp(PF[i].name, s)) return PF[i].st;
    printf("unknown profile status %s\n", s);
    exit(2);
}

/* profiles.txt (mkdevid.py): each code signature judged with its profile (spec 15). Then the valid profile is cut
 * short and has each byte changed: nothing may crash, and no change inside its plist may still validate. */
static int profile_cases(const char *dir, const struct anx_roots *roots, void *work) {
    char path[1024], name[128], code[64], prof[96], dev[64], st[32], pst[32], key[96];
    long long now;
    int refuse, cases = 0;
    unsigned long add;
    FILE *f;
    snprintf(path, sizeof path, "%s/profiles.txt", dir);
    if (!(f = fopen(path, "r"))) { printf("no %s\n", path); exit(2); }
    while (fscanf(f, "%127s %63s %95s %lld %63s %31s %d %31s %lx %95s", name, code, prof, &now, dev, st, &refuse, pst,
                  &add, key) == 10) {
        char file[160];
        size_t n, pn = 0, at_n;
        unsigned char *sb, *pd = 0, *at;
        unsigned long cd_at;
        struct anx_devid_result r;
        struct anx_devid_profile pf;
        int want = status_of(st), wpf = pf_of(pst), got;
        snprintf(file, sizeof file, "%s.sig", code);
        sb = slurp(dir, file, &n);
        snprintf(file, sizeof file, "%s.at", code);
        at = slurp(dir, file, &at_n);
        cd_at = strtoul((char *)at, 0, 10);
        if (strcmp(prof, "-")) pd = slurp(dir, prof, &pn);
        pf.data = pd, pf.len = pn, pf.now = now, pf.device = strcmp(dev, "-") ? dev : 0;
        /* without a profile to look at, the kernel is told to find one */
        got = anx_devid_check(sb, n, sb + cd_at, roots, work, &r);
        CHECK(r.want_profile == (wpf != ANX_PF_NOT_ASKED) && r.kind == ANX_DEVID_NONE, "%s: unasked: want %d kind %d (%s)",
              name, r.want_profile, r.kind, anx_devid_reason(got));
        got = anx_devid_check_profile(sb, n, sb + cd_at, roots, work, &pf, &r);
        CHECK(got == want, "%s: status %s, want %s", name, anx_devid_reason(got), st);
        CHECK(r.profile == wpf, "%s: profile '%s', want %s", name, anx_pf_reason(r.profile), pst);
        CHECK(r.refuse == refuse, "%s: refuse %d key %s", name, r.refuse, r.key);
        CHECK(r.cs_add == add, "%s: cs_add %#x, want %#lx", name, r.cs_add, add);
        CHECK((r.kind == ANX_DEVID_DEVELOPER_ID) == (want == ANX_DV_OK) && r.category == (want == ANX_DV_OK ? 6u : 0u),
              "%s: kind %d category %u", name, r.kind, r.category);
        if (strcmp(key, "-")) CHECK(!strcmp(r.key, key), "%s: key '%s', want %s", name, r.key, key);
        exec_verdict_is(name, &r, refuse);
        if (!strcmp(name, "ff_valid")) {
            /* the validated bits come only from the profile: the same code under no roots, or a profile of no use */
            static struct anx_roots none;
            got = anx_devid_check_profile(sb, n, sb + cd_at, &none, work, &pf, &r);
            CHECK(got == ANX_DV_ANCHOR && !r.cs_add && !r.refuse, "ff_valid without roots: %s", anx_devid_reason(got));
            unsigned char *c = malloc(pn);
            size_t k, plist_at = 0, plist_end = 0;
            int ok = 0;
            for (k = 0; k + 6 < pn; k++)
                if (!memcmp(pd + k, "<?xml ", 6)) { plist_at = k; break; }
            for (k = plist_at; k + 8 <= pn; k++)
                if (!memcmp(pd + k, "</plist>", 8)) { plist_end = k + 8; break; }
            CHECK(plist_at && plist_end, "ff_valid: plist not found in the profile");
            for (k = 0; k < pn; k++) {
                pf.data = pd, pf.len = k;
                got = anx_devid_check_profile(sb, n, sb + cd_at, roots, work, &pf, &r);
                CHECK(r.profile != ANX_PF_OK && !(r.cs_add & ANX_DV_CS_ENTITLEMENTS_VALIDATED), "profile cut to %zu still validates", k);
            }
            for (k = 0; k < pn; k++) {
                memcpy(c, pd, pn);
                c[k] ^= 0xff;
                pf.data = c, pf.len = pn;
                got = anx_devid_check_profile(sb, n, sb + cd_at, roots, work, &pf, &r);
                if (k >= plist_at && k < plist_end) CHECK(r.profile != ANX_PF_OK, "profile plist byte %zu changed still validates", k);
                ok += r.profile == ANX_PF_OK;
            }
            printf("ff_valid profile: %zu bytes; %d one-byte changes still validate (none inside its plist)\n", pn, ok);
            free(c);
        }
        free(sb), free(at), free(pd);
        cases++;
    }
    fclose(f);
    return cases;
}

static void hex_is(const unsigned char *h, size_t n, const char *want, const char *what) {
    char got[257];
    for (size_t i = 0; i < n; i++) snprintf(got + 2 * i, 3, "%02x", h[i]);
    CHECK(!strcmp(got, want), "%s: %s", what, got);
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    size_t rn, n;
    unsigned char *rootsder = slurp(dir, "roots.der", &rn), h[64];
    static struct anx_roots roots, none;
    void *work = malloc(anx_devid_work_size());
    struct anx_devid_result r;
    char path[1024], name[128], st[32], team[64];
    unsigned long cd_at, cat, add;
    int cases = 0;
    FILE *f;

    /* the hashes the CMS and certificates use, on FIPS 180-4's "abc" */
    anx_sha1((const unsigned char *)"abc", 3, h);
    hex_is(h, 20, "a9993e364706816aba3e25717850c26c9cd0d89d", "sha1");
    anx_sha512_family((const unsigned char *)"abc", 3, h, 1);
    hex_is(h, 48, "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7", "sha384");
    anx_sha512_family((const unsigned char *)"abc", 3, h, 0);
    hex_is(h, 64, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f", "sha512");
    /* 112 bytes: the padding block of its own */
    {
        unsigned char m[112];
        memset(m, 'a', sizeof m);
        anx_sha512_family(m, sizeof m, h, 0);
        hex_is(h, 8, "c01d080efd492776", "sha512 of 112 a");
    }

    /* superblobs whose own length field says less than their 12-byte header, in buffers of exactly their size (with the
     * sanitizers, a slot table read past the end fails the run): none has a CMS slot, none verifies */
    for (size_t sz = 12; sz <= 44; sz += 4)
        for (unsigned bl = 0; bl < 12; bl++)
            for (unsigned ci = 0; ci < 4; ci++) {
                static const unsigned counts[] = { 1, 2, 0x1000, 0x1fffffffu };
                unsigned cnt = counts[ci];
                unsigned char *b = malloc(sz);
                memset(b, 0, sz);
                be32_put(b, 0xfade0cc0u), be32_put(b + 4, bl), be32_put(b + 8, cnt);
                /* a slot table entry, where one fits: the CMS slot at offset 0 */
                if (sz >= 20) be32_put(b + 12, 0x10000u), be32_put(b + 16, 0);
                CHECK(!anx_devid_has_cms(b, sz), "superblob length %u in %zu bytes: has a CMS", bl, sz);
                CHECK(anx_devid_check(b, sz, b, &roots, work, &r) != ANX_DV_OK, "superblob length %u verifies", bl);
                free(b);
            }

    /* a CMS blob that ends inside Apple's OID, in a buffer of exactly its size: the scan for it must stop at the end
     * (it read one byte past it, under the sanitizers a heap overflow) */
    {
        static const unsigned char tail[] = {0x06, 0x08, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x63};
        for (size_t cut = 0; cut <= sizeof tail; cut++) {
            size_t pl = sizeof tail - cut, sz = 20 + 8 + pl;
            unsigned char *b = malloc(sz);
            be32_put(b, 0xfade0cc0u), be32_put(b + 4, (unsigned)sz), be32_put(b + 8, 1);
            be32_put(b + 12, 0x10000u), be32_put(b + 16, 20);
            be32_put(b + 20, 0xfade0b01u), be32_put(b + 24, (unsigned)(8 + pl));
            memcpy(b + 28, tail, pl);
            CHECK(!anx_devid_cms_names_apple(b, sz), "a CMS cut inside Apple's OID (%zu bytes) names apple", pl);
            free(b);
        }
    }

    CHECK(anx_roots_load(&roots, rootsder, rn) == 1, "roots: %d", roots.count);
    CHECK(anx_roots_load(&none, rootsder, rn - 1) == -1 && none.count == 0, "a cut root loads");
    none.count = 0;

    snprintf(path, sizeof path, "%s/cases.txt", dir);
    if (!(f = fopen(path, "r"))) return 2;
    while (fscanf(f, "%127s %lu %31s %lu %lx %63s", name, &cd_at, st, &cat, &add, team) == 6) {
        char file[160];
        unsigned char *sb;
        int want = status_of(st), got;
        snprintf(file, sizeof file, "%s.sig", name);
        sb = slurp(dir, file, &n);
        got = anx_devid_check(sb, n, sb + cd_at, &roots, work, &r);
        CHECK(got == want, "%s: status %s (%d), want %s", name, anx_devid_reason(got), got, st);
        CHECK(r.category == cat && r.cs_add == add, "%s: category %u cs_add %#x, want %lu %#lx", name, r.category, r.cs_add, cat, add);
        CHECK((r.kind != ANX_DEVID_NONE) == (want == ANX_DV_OK), "%s: kind %d", name, r.kind);
        if (want == ANX_DV_OK) CHECK(!strcmp(r.team, team), "%s: team '%s'", name, r.team);
        CHECK(r.signer_type == (cat == 4 ? 6u : 0u), "%s: signer type %u", name, r.signer_type);
        CHECK(anx_devid_has_cms(sb, n) == (want != ANX_DV_NO_CMS), "%s: has_cms", name);
        if (want != ANX_DV_OK && want > ANX_DV_ENT_FORMAT) CHECK(r.key[0], "%s: no key named", name);
        /* what the exec hook refuses when it has no memory for the check: Apple extensions named in the CMS */
        if (want == ANX_DV_NO_CMS) CHECK(!anx_devid_cms_names_apple(sb, n), "%s: names apple without a cms", name);
        /* ... and its answer then (anx_devid_oom_verdict): ENOMEM with a fatal description exactly for those */
        {
            char d[ANX_REFUSAL_MAX];
            int apple = anx_devid_cms_names_apple(sb, n), e = anx_devid_oom_verdict(sb, n, 1, name, d, sizeof d);
            CHECK(e == (apple ? ANX_ENOMEM : 0), "%s: no-memory verdict %d, apple %d", name, e, apple);
            if (e) CHECK(strstr(d, name) && strstr(d, "no memory"), "%s: no-memory description '%s'", name, d);
            CHECK(!anx_devid_oom_verdict(sb, n, 0, name, d, sizeof d), "%s: no-memory verdict with anx_devid_refuse=0", name);
        }
        exec_verdict_is(name, &r, r.refuse);
        if (want == ANX_DV_OK) {
            unsigned char *c = malloc(n);
            char d[ANX_REFUSAL_MAX];
            memcpy(c, sb, n);
            CHECK(anx_devid_cms_names_apple(c, n), "%s: apple extensions not seen", name);
            CHECK(anx_devid_oom_verdict(c, n, 1, 0, d, sizeof d) == ANX_ENOMEM && strstr(d, "(no identifier)"),
                  "%s: no memory, apple-chained: not refused", name);
            for (size_t i = 0; i + 7 <= n; i++)
                if (!memcmp(c + i, "\x2a\x86\x48\x86\xf7\x63\x64", 7)) c[i + 6] = 0x65;
            CHECK(!anx_devid_cms_names_apple(c, n), "%s: no apple extension left, still seen", name);
            /* a CMS that names no Apple extension (self-signed) runs unverified when there is no memory */
            CHECK(!anx_devid_oom_verdict(c, n, 1, name, d, sizeof d), "%s: no memory, self-signed: refused", name);
            free(c);
        }
        /* the same signature with no roots never verifies */
        if (want == ANX_DV_OK) {
            got = anx_devid_check(sb, n, sb + cd_at, &none, work, &r);
            CHECK(got == ANX_DV_ANCHOR && r.kind == ANX_DEVID_NONE, "%s without roots: %s", name, anx_devid_reason(got));
        }
        if (!strcmp(name, "devid_ok")) {
            /* cut short anywhere, and every byte changed */
            unsigned char *c = malloc(n);
            size_t cd_len = (size_t)sb[cd_at + 4] << 24 | sb[cd_at + 5] << 16 | sb[cd_at + 6] << 8 | sb[cd_at + 7], k;
            int ok_flips = 0;
            for (k = 0; k < n; k++) {
                memcpy(c, sb, k);
                got = anx_devid_check(c, k, c + (cd_at < k ? cd_at : 0), &roots, work, &r);
                CHECK(got != ANX_DV_OK, "devid_ok cut to %zu still verifies", k);
            }
            for (k = 0; k < n; k++) {
                memcpy(c, sb, n);
                c[k] ^= 0xff;
                got = anx_devid_check(c, n, c + cd_at, &roots, work, &r);
                if (k >= cd_at && k < cd_at + cd_len) CHECK(got != ANX_DV_OK, "CodeDirectory byte %zu changed still verifies", k);
                ok_flips += got == ANX_DV_OK;
            }
            printf("devid_ok: %zu bytes; %d one-byte changes still verify (none inside the CodeDirectory)\n", n, ok_flips);
            free(c);
        }
        free(sb);
        cases++;
    }
    fclose(f);
    CHECK(cases >= 29, "only %d cases", cases);
    printf("devid: %d cases, %d failures\n", cases, fails);
    /* the exec hook's platform-only check (anx_ents_platform_check): every superblob of ents.txt, then each cut short
     * (with the sanitizers, any read past it fails the run) */
    snprintf(path, sizeof path, "%s/ents.txt", dir);
    if (!(f = fopen(path, "r"))) return 2;
    {
        int ecases = 0, refused = 0;
        char key[64], want_key[64];
        while (fscanf(f, "%127s %31s %63s", name, st, want_key) == 3) {
            char file[160];
            unsigned char *sb;
            int want = status_of(st), got;
            snprintf(file, sizeof file, "%s.sig", name);
            sb = slurp(dir, file, &n);
            got = anx_ents_platform_check(sb, n, work, key);
            CHECK(got == want, "%s: %s (%d), want %s", name, anx_devid_reason(got), got, st);
            CHECK(!strcmp(key, strcmp(want_key, "-") ? want_key : ""), "%s: key '%s', want '%s'", name, key, want_key);
            CHECK(anx_devid_has_ents(sb, n) == (strcmp(name, "e_adhoc_none") != 0), "%s: has_ents", name);
            refused += got != ANX_DV_OK;
            for (size_t k = 0; k < n; k++) {
                unsigned char *c = malloc(k ? k : 1);
                memcpy(c, sb, k);
                anx_devid_has_ents(c, k);
                anx_ents_platform_check(c, k, work, key);
                free(c);
            }
            free(sb);
            ecases++;
        }
        fclose(f);
        CHECK(ecases >= 15 && refused >= 10, "only %d cases, %d refused", ecases, refused);
        printf("platform-only entitlements: %d cases, %d refused, %d failures\n", ecases, refused, fails);
    }
    cases = profile_cases(dir, &roots, work);
    CHECK(cases >= 40, "only %d profile cases", cases);
    printf("profiles: %d cases, %d failures\n", cases, fails);
    free(work);
    free(rootsder);
    return fails != 0;
}
