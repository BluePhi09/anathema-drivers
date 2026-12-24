/* tctest: the small third-party probe of spec tests.md, for the trust cache VM test (vm_trust_cache.sh).
 * Ours (MIT), ad-hoc signed, never in the trust cache itself. Built on Linux by tests/build_tctest.sh.
 *
 *   tctest q95 HEX40               AMFI call 95 for that cdhash: syscall return, errno and the result word
 *   tctest file PATH [REQ]         static check: SecStaticCodeCheckValidity against REQ (default: the code's own DR),
 *                                  plus cdhash, identifier, platform identifier and designated requirement
 *   tctest pid PID [REQ]           dynamic check: csops status / cdhash / validation category, then
 *                                  SecCodeCopyGuestWithAttributes(pid) + SecCodeCheckValidity against REQ
 * Each prints one line per fact, `key: value`, and "status: N" (an OSStatus, 0 = satisfied). */
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int __mac_syscall(const char *policy, int call, void *arg);
extern int csops(int pid, unsigned int ops, void *useraddr, size_t usersize);

static void hex(const char *k, const uint8_t *d, size_t n) {
    printf("%s: ", k);
    for (size_t i = 0; i < n; i++) printf("%02x", d[i]);
    printf("\n");
}

static void cfprint(const char *k, CFTypeRef v) {
    char buf[2048] = "";
    if (!v) { printf("%s: (none)\n", k); return; }
    if (CFGetTypeID(v) == CFStringGetTypeID()) CFStringGetCString(v, buf, sizeof buf, kCFStringEncodingUTF8);
    else if (CFGetTypeID(v) == CFNumberGetTypeID()) { long long x = 0; CFNumberGetValue(v, kCFNumberLongLongType, &x); snprintf(buf, sizeof buf, "%lld", x); }
    else if (CFGetTypeID(v) == CFDataGetTypeID()) { hex(k, CFDataGetBytePtr(v), (size_t)CFDataGetLength(v)); return; }
    else snprintf(buf, sizeof buf, "(type %lu)", (unsigned long)CFGetTypeID(v));
    printf("%s: %s\n", k, buf);
}

static SecRequirementRef req_of(const char *s) {
    SecRequirementRef r = NULL;
    if (!s) return NULL;
    CFStringRef str = CFStringCreateWithCString(NULL, s, kCFStringEncodingUTF8);
    OSStatus st = SecRequirementCreateWithString(str, kSecCSDefaultFlags, &r);
    CFRelease(str);
    if (st) { printf("requirement: cannot parse (%d)\n", (int)st); exit(2); }
    return r;
}

static void info(SecStaticCodeRef code) {
    CFDictionaryRef d = NULL;
    if (SecCodeCopySigningInformation(code, kSecCSSigningInformation | kSecCSRequirementInformation, &d) || !d) return;
    cfprint("cdhash", CFDictionaryGetValue(d, kSecCodeInfoUnique));
    cfprint("identifier", CFDictionaryGetValue(d, kSecCodeInfoIdentifier));
    cfprint("platform-identifier", CFDictionaryGetValue(d, kSecCodeInfoPlatformIdentifier));
    CFTypeRef dr = CFDictionaryGetValue(d, kSecCodeInfoDesignatedRequirement);
    CFStringRef s = NULL;
    if (dr && CFGetTypeID(dr) == SecRequirementGetTypeID() && !SecRequirementCopyString((SecRequirementRef)dr, kSecCSDefaultFlags, &s)) {
        cfprint("designated", s);
        CFRelease(s);
    }
    CFRelease(d);
}

static int unhex(const char *s, uint8_t *o) {
    if (strlen(s) != 40) return -1;
    for (int i = 0; i < 20; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1; o[i] = (uint8_t)v; }
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "q95")) {
        struct { uint64_t hash; uint32_t len, pad; uint64_t result; } a;
        uint8_t h[64] = {0};
        if (unhex(argv[2], h)) { fprintf(stderr, "q95: want 40 hex digits\n"); return 2; }
        a.hash = (uint64_t)(uintptr_t)h; a.len = 20; a.pad = 0xaaaaaaaa; a.result = 0;
        errno = 0;
        int rc = __mac_syscall("AMFI", 95, &a);
        printf("q95 %s: rc=%d errno=%d result=%llu\n", argv[2], rc, rc ? errno : 0, (unsigned long long)a.result);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "file")) {
        SecStaticCodeRef code = NULL;
        CFURLRef u = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[2], (CFIndex)strlen(argv[2]), false);
        OSStatus st = SecStaticCodeCreateWithPath(u, kSecCSDefaultFlags, &code);
        if (st) { printf("status: %d (create)\n", (int)st); return 1; }
        info(code);
        st = SecStaticCodeCheckValidity(code, kSecCSDefaultFlags, req_of(argc > 3 ? argv[3] : NULL));
        printf("requirement: %s\nstatus: %d\n", argc > 3 ? argv[3] : "(its own designated requirement)", (int)st);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "pid")) {
        int pid = atoi(argv[2]);
        uint32_t flags = 0, cat = 0;
        uint8_t cd[20];
        int r1 = csops(pid, 0, &flags, sizeof flags), r2 = csops(pid, 5, cd, sizeof cd), r3 = csops(pid, 17, &cat, sizeof cat);
        printf("cs_status: %s0x%08x\n", r1 ? "error " : "", flags);
        if (!r2) hex("kernel-cdhash", cd, sizeof cd); else printf("kernel-cdhash: error %d\n", errno);
        printf("validation-category: %s%u\n", r3 ? "error " : "", cat);
        CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &pid);
        const void *k[] = {kSecGuestAttributePid}, *v[] = {n};
        CFDictionaryRef attrs = CFDictionaryCreate(NULL, k, v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        SecCodeRef code = NULL;
        OSStatus st = SecCodeCopyGuestWithAttributes(NULL, attrs, kSecCSDefaultFlags, &code);
        if (st) { printf("status: %d (guest)\n", (int)st); return 1; }
        st = SecCodeCheckValidity(code, kSecCSDefaultFlags, req_of(argc > 3 ? argv[3] : NULL));
        printf("requirement: %s\nstatus: %d\n", argc > 3 ? argv[3] : "(its own designated requirement)", (int)st);
        return 0;
    }
    fprintf(stderr, "usage: tctest q95 HEX40 | file PATH [REQ] | pid PID [REQ]\n");
    return 2;
}
