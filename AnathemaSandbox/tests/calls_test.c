/* host test for calls.h: the ENOTSUP set of the Sandbox dispatcher and the responsibility label layout */
#include <assert.h>
#include <stdio.h>
#include "../calls.h"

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
    puts("calls_test: ok");
    return 0;
}
