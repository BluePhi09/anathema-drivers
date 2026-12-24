/* launchd_wait.c: the loader's mailbox is found by its magic and set to 0 once; an older loader has none */
#include <assert.h>
#include <stdio.h>
#include "../launchd_wait.c"

int main(void) {
    static _Alignas(8) unsigned char page[0x1000];
    int32_t box = 29000, *at = &box;
    anx_launchd_find_mailbox(page);
    assert(!anx_mailbox);
    anx_launchd_go();
    assert(box == 29000);
    memcpy(page + 0xff0, "ANXQTNMB", 8);
    memcpy(page + 0xff8, &at, 8);
    anx_launchd_find_mailbox(page);
    assert(box == 29000);
    anx_launchd_go();
    assert(box == 0);
    box = -10; /* nobody waited any longer */
    anx_launchd_go();
    assert(box == 0);
    printf("launchd_wait_test: ok\n");
    return 0;
}
