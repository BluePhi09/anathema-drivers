/* AnathemaAMFI: tells the loader's part (xcp3.bin, tools/xcp/loadkexts.c) that this kext's policy is in, so that launchd may start.
 *
 * mac_policy_register waits until no thread is inside a hook, on some starts until the root disk is there. Without the
 * wait launchd was started before it in 1 of 272 logged starts that show it (launchd only: it had no platform mark, every
 * later program had one). A program started before the policy has no check of its Developer ID signature, no platform
 * mark and no guard on framebuffers. The Sandbox and Quarantine policies need no
 * wait: the kernel starts AnathemaSandbox and Apple's Quarantine.kext (AppleSecurityExtension) before any driver. */
#include <stdint.h>
#include <string.h>
extern int printf(const char *, ...);

/* the loader's mailbox (crates/anathema-xboot patches.rs, write_qtn_mailbox): how many ms xcp3 lets launchd wait for
 * the policy, counted down there; 0 from here = it is in. The loader names it at the end of its AMFI interface
 * table's page; an older loader has zeros there */
#define ANX_NOTE_OFF 0xff0
static int32_t *anx_mailbox;

void anx_launchd_find_mailbox(const void *loader_table) {
    const char *note = (const char *)loader_table + ANX_NOTE_OFF;
    anx_mailbox = 0;
    if (!memcmp(note, "ANXQTNMB", 8)) __builtin_memcpy(&anx_mailbox, note + 8, sizeof anx_mailbox);
}

/* after the registration, whatever it returned: nothing more will come. The loader looks for the first text
 * (QTN_SIGNAL_TEXT) in the collection and lets nothing wait without it */
void anx_launchd_go(void) {
    if (!anx_mailbox) return;
    int32_t left = __atomic_exchange_n(anx_mailbox, 0, __ATOMIC_ACQ_REL);
    if (left >= 0)
        printf("AnathemaAMFI: launchd may start: policies are in (it could still wait %d ms)\n", left);
    else
        printf("AnathemaAMFI: launchd did not wait for the policy (anx_qtn_wait): programs that started before it were "
               "checked by the kernel's own rules only\n");
}
