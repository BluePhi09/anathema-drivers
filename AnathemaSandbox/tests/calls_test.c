/* host test for calls.h: the ENOTSUP set of the Sandbox dispatcher and the responsibility label layout */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../calls.h"

static uint64_t q_flag, q_len;
static int fake_copyout(const void *k, uint64_t u, unsigned long len) {
    memcpy((void *)(uintptr_t)u, k, len);
    return 0;
}

int main(void) {
    /* handled by the real dispatcher (or by us): not unsupported */
    int handled[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 0xa, 0xb, 0xc, 0x10, 0x28, 0x43, 0x57, 0x5c, 0x103, 0x108 };
    for (unsigned i = 0; i < sizeof handled / sizeof *handled; i++) assert(!anx_call_unsupported(handled[i]));
    /* explicit unsupported cases, the hole [0x5d, 0x102], past 0x108, negative */
    int unsup[] = { 9, 0xd, 0x11, 0x1e, 0x2a, 0x40, 0x4e, 0x5a, 0x5d, 0x80, 0x102, 0x109, 0x7fffffff, -1 };
    for (unsigned i = 0; i < sizeof unsup / sizeof *unsup; i++) assert(anx_call_unsupported(unsup[i]));
    int n = 0;
    for (int c = 0; c <= 0x5c; c++) n += anx_call_unsupported(c);
    assert(n == 43);
    assert(ANX_ENOTSUP == 45 && ANX_RESP_SLOTS == 15 && ANX_RESP_GET_PERSISTENT_IDENTIFIER == 8);
    assert(ANX_LABEL_PACKAGE_EXCEPTION + ANX_ID_LEN == ANX_LABEL_LEN);
    uint8_t l[ANX_LABEL_LEN], id[ANX_ID_LEN];
    for (int i = 0; i < ANX_ID_LEN; i++) id[i] = (uint8_t)(i + 1);
    for (int i = 0; i < ANX_LABEL_LEN; i++) l[i] = 0xee;
    anx_label_fill(l, id);
    for (int i = 0; i < ANX_LABEL_LEN; i++) assert(l[i] == (i < ANX_ID_LEN ? i + 1 : 0));
    anx_label_fill(l, 0);
    for (int i = 0; i < ANX_LABEL_LEN; i++) assert(l[i] == 0);
    /* call 2 approval query (spec/08 Q15): both OUT words are written 0, the flag at *(+0x00), the length at
     * *(+0x48), which libsandbox presets to 128 */
    uint64_t req[ANX_CALL2_REQ_LEN / 8] = { 0 };
    req[0] = (uint64_t)(uintptr_t)&q_flag;
    req[ANX_CALL2_LEN_PTR_WORD] = (uint64_t)(uintptr_t)&q_len;
    req[ANX_CALL2_FLAGS_WORD] = 0x10000001;
    assert(ANX_CALL2_FLAGS_WORD * 8 == 0x28 && ANX_CALL2_LEN_PTR_WORD * 8 == 0x48);
    assert(anx_call2_is_approval(req));
    q_flag = 7, q_len = 0x80;
    assert(anx_call2_approval_unrestricted(req, fake_copyout) == 0);
    assert(q_flag == 0 && q_len == 0);
    req[ANX_CALL2_FLAGS_WORD] = 0xc0000000;
    assert(!anx_call2_is_approval(req));
    /* call 22 (spec/14 §4): only 27.3's 14 built-ins exist; siriactionsd's own profile is not one of them, so
     * libsandbox compiles com.apple.siriactionsd.sb and applies it with call 0 instead of naming it in call 1 */
    assert(ANX_BUILTINS == 14);
    assert(anx_call22_answer("com.apple.siriactionsd") == ANX_ENOENT);
    assert(anx_call22_answer("com.apple.sandboxd") == 0 && anx_call22_answer("com.openssh.sshd") == 0);
    assert(anx_call22_answer("no-write") == 0 && anx_call22_answer("no-write-except-temporary") == 0);
    assert(anx_call22_answer("no-writ") == ANX_ENOENT && anx_call22_answer("no-write-") == ANX_ENOENT);
    assert(anx_call22_answer("com.apple.oahd-") == ANX_ENOENT && anx_call22_answer("") == ANX_ENOENT);
    assert(anx_call22_answer("application") == ANX_ENOENT && anx_call22_answer("plugin") == ANX_ENOENT);
    /* siriactionsd exits unless its own profile denies its cache directory: it is enforced even in report mode */
    assert(anx_self_checker("siriactionsd") && !anx_self_checker("siriactionsd2") && !anx_self_checker("siri"));
    assert(!anx_self_checker("TextEdit") && !anx_self_checker(""));
    /* ansb_enforce_proc's names: whole names only */
    assert(anx_in_names("TextEdit", "TextEdit") && !anx_in_names("TextEdit", "TextEdi") && !anx_in_names("TextEdit", "TextEdit2"));
    assert(anx_in_names("TextEdit,Preview", "Preview") && anx_in_names("TextEdit,Preview", "TextEdit") && !anx_in_names("TextEdit,Preview", "view"));
    assert(!anx_in_names("", "TextEdit") && !anx_in_names(",TextEdit", "") && anx_in_names(",TextEdit", "TextEdit"));
    /* the exec's "Sandbox" spawn attribute (spec/17 §1.1, §1.3) */
    {
        static uint8_t b[ANX_SA_LEN + 8];
        struct anx_spawnattr a;
        memset(b, 0, sizeof b);
        b[4] = 0x50, b[5] = 0x04; /* 0x450 */
        b[8] = 6, memcpy(b + 0x10, "plugin", 6);
        b[12] = 29, memcpy(b + 0x50, "com.apple.VoiceMemos.Spotlight", 29);
        assert(!anx_spawnattr_parse(b, ANX_SA_LEN, &a) && a.nlen == 6 && !memcmp(a.name, "plugin", 6) && a.clen == 29);
        assert(anx_spawnattr_parse(b, ANX_SA_LEN - 1, &a) == ANX_EINVAL); /* short */
        b[0] = 1;
        assert(anx_spawnattr_parse(b, ANX_SA_LEN, &a) == ANX_EINVAL); /* format word */
        b[0] = 0, b[4] = 0x4f;
        assert(anx_spawnattr_parse(b, ANX_SA_LEN, &a) == ANX_EINVAL); /* length word */
        b[4] = 0x50, b[8] = 0x40;
        assert(anx_spawnattr_parse(b, ANX_SA_LEN, &a) == ANX_EINVAL); /* name too long */
        b[8] = 6, b[12] = 0, b[13] = 4;
        assert(anx_spawnattr_parse(b, ANX_SA_LEN, &a) == ANX_EINVAL); /* container id too long */
        b[12] = 29, b[13] = 0, b[8] = 10;                             /* a NUL inside the length cuts the name */
        assert(!anx_spawnattr_parse(b, ANX_SA_LEN, &a) && a.nlen == 6);
        b[8] = 6;
        const char *n;
        uint32_t nl;
        struct anx_exec_in in = { 0 };
        in.sa = &a, in.platform = 1;
        /* app-sandboxed: stashed, never refused, whatever the name */
        in.app_sandbox = 1;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_STASH && nl == 6 && !memcmp(n, "plugin", 6));
        /* not app-sandboxed (the VoiceMemos index extension, platform 6): "plugin" is no built-in, EINVAL */
        in.app_sandbox = 0, in.platform = 6;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_EINVAL);
        /* an iOS app is stashed unless it has no-sandbox */
        in.platform = ANX_PLATFORM_IOS;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_STASH);
        in.no_sandbox = 1;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_EINVAL);
        in.no_sandbox = 0, in.platform = 1;
        /* a name of length 0: no name, the exec goes on (no profile, the container id dropped) */
        b[8] = 0;
        assert(!anx_spawnattr_parse(b, ANX_SA_LEN, &a));
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_NONE && !n);
        /* a built-in by name; a runtime profile name; DriverKit is not this path */
        memcpy(b + 0x10, "no-network", 10), b[8] = 10;
        assert(!anx_spawnattr_parse(b, ANX_SA_LEN, &a) && anx_exec_decide(&in, &n, &nl) == ANX_SX_BUILTIN);
        memcpy(b + 0x10, "uuid:01234567-89ab-cdef-0123-456789abcdef", 41), b[8] = 41;
        assert(!anx_spawnattr_parse(b, ANX_SA_LEN, &a) && anx_exec_decide(&in, &n, &nl) == ANX_SX_RUNTIME);
        in.platform = ANX_PLATFORM_DRIVERKIT;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_DEXT);
        in.platform = 1;
        /* the entitlement comes first (a built-in there wins over an unknown attribute name); not a string: EINVAL */
        memcpy(b + 0x10, "application", 11), b[8] = 11;
        assert(!anx_spawnattr_parse(b, ANX_SA_LEN, &a) && anx_exec_decide(&in, &n, &nl) == ANX_SX_EINVAL);
        in.ent_name = "com.apple.sandboxd", in.ent_len = 18;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_BUILTIN && nl == 18);
        in.ent_name = 0, in.ent_bad = 1;
        assert(anx_exec_decide(&in, &n, &nl) == ANX_SX_EINVAL);
        /* the new image's entitlements come from its signature's XML (the vnode dictionary is Apple AMFI's) */
        static const char ents[] = "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict>\n"
                                   "\t<key>com.apple.security.app-sandbox</key>\n\t<true/>\n"
                                   "\t<key>com.apple.security.app-sandbox.x</key><false/>\n"
                                   "\t<key>com.apple.private.sandbox.profile</key>\t<string>com.apple.sandboxd</string>\n"
                                   "\t<key>com.apple.private.sandbox.profile:macos</key><array/>\n"
                                   "\t<key>e</key><string/>\n</dict></plist>";
        static struct ptree T;
        const char *v;
        uint32_t vl;
        int r = anx_ents_read(&T, ents, sizeof ents - 1);
        assert(r >= 0);
        assert(anx_ent_get(&T, r, "com.apple.security.app-sandbox", &v, &vl) == ANX_XE_TRUE);
        assert(anx_ent_get(&T, r, "com.apple.security.app-sandbox.x", &v, &vl) == ANX_XE_FALSE);
        assert(anx_ent_get(&T, r, "com.apple.security.app", &v, &vl) == ANX_XE_ABSENT);
        assert(anx_ent_get(&T, r, "com.apple.private.sandbox.profile", &v, &vl) == ANX_XE_STRING && vl == 18 && !memcmp(v, "com.apple.sandboxd", 18));
        assert(anx_ent_get(&T, r, "com.apple.private.sandbox.profile:macos", &v, &vl) == ANX_XE_OTHER);
        assert(anx_ent_get(&T, r, "e", &v, &vl) == ANX_XE_STRING && vl == 0);
        assert(anx_ents_read(&T, ents, 60) < 0); /* cut short */
        /* every legal spelling of "app-sandbox = true" is seen: a program must not look unsandboxed by how its
         * entitlements are written */
#define AS "com.apple.security.app-sandbox"
        static const char *const yes[] = {
            "<dict><key>" AS "</key><true/></dict>",
            "<dict ><key >" AS "</key ><true /></dict >",
            "<dict>\n<key\n>" AS "</key\t>\r\n<true\n/></dict>",
            "<dict><!-- <key>x</key> --><key>" AS "</key><!-- > --><true/></dict>",
            "<dict><key>com.apple.security.app&#45;sandbox</key><true/></dict>",
            "<dict><key>&#x63;om.apple.security.app-sandb&#111;x</key><true></true></dict>",
            "\xef\xbb\xbf<?xml version=\"1.0\"?><!DOCTYPE plist PUBLIC \"a\" \"b\"><plist version=\"1.0\"><dict><key>" AS "</key><true/></dict></plist>\n",
        };
        for (unsigned i = 0; i < sizeof yes / sizeof yes[0]; i++) {
            r = anx_ents_read(&T, yes[i], strlen(yes[i]));
            if (r < 0 || anx_ent_get(&T, r, AS, &v, &vl) != ANX_XE_TRUE) printf("not seen: %s\n", yes[i]);
            assert(r >= 0 && anx_ent_get(&T, r, AS, &v, &vl) == ANX_XE_TRUE);
        }
        /* not the program's own claim: in a comment, in a string, in a dict further down */
        static const char *const no[] = {
            "<dict><!--<key>" AS "</key><true/>--></dict>",
            "<dict><key>a</key><string>&lt;key>" AS "&lt;/key>&lt;true/></string></dict>",
            "<dict><key>a</key><dict><key>" AS "</key><true/></dict></dict>",
        };
        for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
            r = anx_ents_read(&T, no[i], strlen(no[i]));
            assert(r >= 0 && anx_ent_get(&T, r, AS, &v, &vl) == ANX_XE_ABSENT);
        }
        /* what two parsers may read in two ways is no answer at all */
        static const char *const bad[] = {
            "<dict><key>" AS "</key><false/><key>" AS "</key><true/></dict>",
            "<dict><key ID=\"1\">" AS "</key><true/></dict>",
            "<dict><key>a</key><string IDREF=\"1\"/></dict>",
            "<dict><key><![CDATA[" AS "]]></key><true/></dict>",
            "<dict><key>" AS "</key></dict>",
            "<array><true/></array>",
            "<dict><key>" AS "</key><true/></dict><dict/>",
        };
        for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) assert(anx_ents_read(&T, bad[i], strlen(bad[i])) < 0);
        /* a decoded profile name comes out decoded */
        static const char en[] = "<dict><key>p</key><string>com.apple.sandbox&#100;</string></dict>";
        r = anx_ents_read(&T, en, sizeof en - 1);
        assert(r >= 0 && anx_ent_get(&T, r, "p", &v, &vl) == ANX_XE_STRING && vl == 18 && !memcmp(v, "com.apple.sandboxd", 18));
        /* call 75's descriptor must fit in an int */
        int fd;
        assert(!anx_call75_fd(3, &fd) && fd == 3 && anx_call75_fd(1ll << 31, &fd) == ANX_EINVAL);
        assert(!anx_call75_fd(-1, &fd) && fd == -1 && anx_call75_fd(-(1ll << 31) - 1, &fd) == ANX_EINVAL);
        assert(sizeof(struct anx_call51) == 0x28);
    }
    puts("calls_test: ok");
    return 0;
}
