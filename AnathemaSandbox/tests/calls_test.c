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
    puts("calls_test: ok");
    return 0;
}
