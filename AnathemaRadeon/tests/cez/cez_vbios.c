/* SPDX-License-Identifier: MIT */
/* The smallest BIOS image amdgpu accepts, in an ACPI VFCT table for 1002:1638 at 08:00.0: written here from the layout atom.c and
 * amdgpu_atomfirmware.c read (atombios.h, atomfirmware.h), not taken from any machine. Most tables are absent. */
#include <stdint.h>
#include <string.h>

enum { TABLE = 0x4c, IMAGE = TABLE + 28, SIZE = 4096, ROM = 0x100, CMDS = 0x200, DATA = 0x300, IIO = 0x500, FWINFO = 0x600 };

static uint8_t t[IMAGE + SIZE];

static void p16(unsigned at, unsigned v) { t[at] = (uint8_t)v; t[at + 1] = (uint8_t)(v >> 8); }
static void p32(unsigned at, uint32_t v) { p16(at, v & 0xffff); p16(at + 2, v >> 16); }

const void *
cez_vfct(uint32_t *len)
{
	uint8_t *b = t + IMAGE;
	unsigned int k = IMAGE;

	memset(t, 0, sizeof(t));
	memcpy(t, "VFCT", 4);
	p32(4, sizeof(t));
	t[8] = 1;
	p32(36 + 16, TABLE);		/* where the image's header is */
	p32(TABLE, 8);			/* bus 8, device 0, function 0 */
	p16(TABLE + 12, 0x1002);
	p16(TABLE + 14, 0x1638);
	p32(TABLE + 24, SIZE);
	b[0] = 0x55, b[1] = 0xaa, b[2] = SIZE / 512;
	memcpy(b + 0x30, " 761295520", 10);
	b[0x2f] = 1;			/* strings, and where the first is */
	p16(k + 0x6e, 0x94);
	memcpy(b + 0x94, "113-PRETEND\0\r\n", 14);
	p16(k + 0x48, ROM);
	p16(k + ROM, 0x30);
	memcpy(b + ROM + 4, "ATOM", 4);
	p16(k + ROM + 0x1e, CMDS);
	p16(k + ROM + 0x20, DATA);
	p16(k + CMDS, 4 + 2 * 80);	/* no command tables: the chip is set up already */
	b[CMDS + 2] = 2, b[CMDS + 3] = 1;
	p16(k + DATA, 4 + 2 * 40);
	b[DATA + 2] = 2, b[DATA + 3] = 1;
	p16(k + DATA + 4 + 2 * 4, FWINFO);
	p16(k + DATA + 0x32, IIO);	/* no indirect access programs */
	p16(k + IIO, 4);
	p16(k + FWINFO, 64);		/* atom_firmware_info_v3_1 */
	b[FWINFO + 2] = 3, b[FWINFO + 3] = 1;
	p32(k + FWINFO + 4, 0x11000000);
	p32(k + FWINFO + 8, 40000);	/* 400 MHz, in 10 kHz */
	p32(k + FWINFO + 12, 160000);
	p32(k + FWINFO + 24, 0x4c);	/* BIOS_SCRATCH_0 */
	*len = sizeof(t);
	return (t);
}
