/* SPDX-License-Identifier: BSD-2-Clause */
/* A Bluetooth controller waiting for its firmware, as strict as we can make it: what a real one would not take, or what makes
 * no sense, is a "violation". Written from what FreeBSD's iwmbtfw, rtlbtfw and ath3kfw send and accept (oracle/ runs them, unchanged,
 * against it). No operating system, no clock of its own: used by the host test, the oracle and the QEMU device. */
#ifndef BTFW_MODEL_H
#define BTFW_MODEL_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { M_TIMEOUT = -2, M_GONE = -3, M_STALL = -4 };

struct m_event { uint64_t due; uint16_t len, at; uint8_t b[257]; };

struct model {
	/* --- what it is; model_set() */
	enum { M_7260, M_8260, M_TLV, M_RTL, M_MTK, M_QCA } kind;
	uint16_t vid, pid;
	uint8_t version[10];            /* 7260, 8260: status, platform, variant, revision, fw variant, fw revision, ... */
	uint16_t revid;
	uint32_t cnvi_top, cnvr_top, cnvi_bt;
	uint8_t sbe, cce;
	uint16_t lmp, hci_rev;
	uint8_t hci_ver, rom, key;
	const uint8_t *fw;              /* Intel: the file it must get. Without: takes anything */
	size_t fw_len;
	const uint8_t *fw2;             /* Qualcomm: the settings, after the patch in fw */
	size_t fw2_len;
	uint8_t clock, mode;            /* Qualcomm: which crystal; its state byte in the ROM. chip: version of the ROM, revision: build */
	/* --- how it behaves */
	unsigned packet;                /* bytes of an event in one transfer, 0: the whole event */
	unsigned delay;                 /* ms until an answer */
	bool stray;                     /* an event nobody asked about before every answer */
	unsigned liar;                  /* MediaTek: on, and says it is not: 1 in the flag, 2 in 16 bits of state; 3: 16 bits that say on */
	bool stubborn;                  /* takes the firmware, and is the same as before afterwards */
	int lose, bad, junk, gone;      /* the n-th answer: missing, with an error, with bytes too many; the n-th transfer: unplugged */
	uint32_t chip, revision, flavor;        /* MediaTek: the three registers */
	bool forget;                    /* Qualcomm: a USB reset costs it the patch it has already */
	bool eager;                     /* Qualcomm: leaves the bus at "normal mode", before it is told to */
	int busy;                       /* so many times "being loaded" before it says "not there" */
	unsigned empty;                 /* so many fetches without a byte before every answer */
	/* --- state */
	unsigned at_section, fetches;
	bool asked, enabled;
	uint8_t state;                  /* Qualcomm: what it answers when asked */
	bool down, away, hole;          /* Qualcomm: in the middle of a file; off the bus, to come back as another device; half a piece of the file got lost */
	size_t want;
	uint32_t reg_rst;
	uint8_t reply[64];
	unsigned reply_len;
	bool running, manufacturer, loaded, booting, ddc_ok, failed;
	uint64_t now;
	struct m_event ev[16], in[4];
	unsigned nev, nin, answers, transfers;
	size_t got, played;             /* bytes of the file so far */
	uint32_t boot;                  /* where the file says it starts */
	unsigned pieces, resets, masks;
	bool last;
	uint64_t trace;                 /* everything that changes its state, as one number */
	unsigned traced;
	void (*log)(const char *line);
	char violation[160];
};

void model_init(struct model *m);
bool model_set(struct model *m, const char *key, const char *value);
int model_control(struct model *m, const uint8_t *cmd, uint32_t len);
int model_event(struct model *m, uint8_t *buf, uint32_t size, uint32_t ms);
int model_bulk_out(struct model *m, const uint8_t *d, uint32_t len);
int model_bulk_in(struct model *m, uint8_t *buf, uint32_t size, uint32_t ms);
int model_setup(struct model *m, uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint8_t *buf, uint32_t len);
void model_usb_reset(struct model *m);
void model_power_off(struct model *m);
#endif
