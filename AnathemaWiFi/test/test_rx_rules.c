/* Host test of src/wpa/rx_rules.h: what may come in unencrypted in a protected network.
 * SPDX-License-Identifier: BSD-3-Clause */
#include <stdio.h>
#include "../src/wpa/rx_rules.h"

static int fails;
static void check(const char *what, int ok)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	fails += !ok;
}

static int ok(const uint8_t da[6], uint16_t type, size_t len)
{
	static const uint8_t own[6] = { 0x02, 1, 2, 3, 4, 5 };
	uint8_t f[64] = { 0 };
	memcpy(f, da, 6);
	f[12] = (uint8_t)(type >> 8);
	f[13] = (uint8_t)type;
	return anx_rx_clear_ok(f, len, own);
}

int main(void)
{
	const uint8_t own[6] = { 0x02, 1, 2, 3, 4, 5 }, other[6] = { 0x02, 1, 2, 3, 4, 6 };
	const uint8_t all[6] = { 255, 255, 255, 255, 255, 255 }, pae[6] = { 1, 0x80, 0xc2, 0, 0, 3 };
	check("a key message for us", ok(own, 0x888e, 60));
	check("a key message for the 802.1X group", ok(pae, 0x888e, 60));
	check("no key message for another station or everybody", !ok(other, 0x888e, 60) && !ok(all, 0x888e, 60));
	check("no IP, ARP, IPv6 or VLAN frame", !ok(own, 0x0800, 60) && !ok(own, 0x0806, 60) && !ok(own, 0x86dd, 60) &&
	    !ok(own, 0x8100, 60));
	check("no frame cut short", !ok(own, 0x888e, 14) && !ok(own, 0x888e, 13));
	puts(fails ? "FAILED" : "all passed");
	return fails != 0;
}
