/* SPDX-License-Identifier: MIT */
/* fw_check_test.sh builds and runs this: the hash against FIPS 180-4's examples and every length around a block, the
 * table against the list, and the check with a wrong byte, a short and a long file. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../fw_file.h"

static void is(const void *d, size_t n, const char *hex)
{
	uint8_t h[32];
	char s[65];
	anx_fw_sha256(d, n, h);
	for (int i = 0; i < 32; i++)
		sprintf(s + 2 * i, "%02x", h[i]);
	if (strcmp(s, hex)) {
		printf("length %zu: %s, not %s\n", n, s, hex);
		exit(1);
	}
}

int main(int argc, char **argv)
{
	is("abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	is("", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	is("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	/* argv: LENGTH HASH pairs of n bytes 0, 1, 2 ... made by python's hashlib */
	static uint8_t b[256];
	for (int i = 0; i < 256; i++)
		b[i] = (uint8_t)i;
	for (int i = 1; i + 1 < argc; i += 2)
		is(b, (size_t)atoi(argv[i]), argv[i + 1]);
	int n = 0;
	while (anx_fw_pins[n].name) {
		assert(anx_fw_pin_index(anx_fw_pins[n].name) == n && "a name twice");
		n++;
	}
	assert(n > 0 && n <= 192 && anx_fw_pin_index("nothing") == -1);
	/* a file of zeros is none of them, whatever its length */
	uint8_t *z = calloc(1, anx_fw_pins[0].size + 1);
	assert(anx_fw_check(0, z, anx_fw_pins[0].size) == 2);
	assert(anx_fw_check(0, z, anx_fw_pins[0].size - 1) == 1 && anx_fw_check(0, z, anx_fw_pins[0].size + 1) == 1);
	free(z);
	printf("ok, %d files in the table, %d lengths\n", n, argc / 2);
	return 0;
}
