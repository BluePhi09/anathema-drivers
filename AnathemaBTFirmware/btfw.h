/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * btfw: brings the firmware of Intel, Realtek, MediaTek and Qualcomm USB Bluetooth controllers into the chip, so that a standard
 * Bluetooth controller is left behind. The chip-independent C part: it knows no IOKit, the host tests run the same code.
 * Notices of the code this is ported from: btfw_intel.c, btfw_rtl.c, btfw_mtk.c, btfw_qca.c.
 */
#ifndef ANX_BTFW_H
#define ANX_BTFW_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum btfw_state {
	BTFW_RUNNING,           /* a standard controller already (or nothing we could improve): leave it alone */
	BTFW_NEEDS,             /* wants the files in b->files, then btfw_load() */
	BTFW_REFUSED,           /* no firmware we could load, and not usable without: keep other drivers away */
	BTFW_FAILED,            /* it does not answer as expected */
};

enum btfw_maker { BTFW_INTEL, BTFW_REALTEK, BTFW_MEDIATEK, BTFW_QUALCOMM };

/* What the core needs from outside. Numbers of bytes, or < 0 for an error; BTFW_TIMEOUT for that one.
 * event() returns one transfer of the interrupt endpoint, which can be a part of an event. */
#define BTFW_TIMEOUT    (-2)
struct btfw_ops {
	int (*control)(void *ctx, const uint8_t *cmd, uint32_t len, uint32_t ms);
	int (*event)(void *ctx, uint8_t *buf, uint32_t size, uint32_t ms);
	int (*bulk_out)(void *ctx, const uint8_t *data, uint32_t len, uint32_t ms);
	int (*bulk_in)(void *ctx, uint8_t *buf, uint32_t size, uint32_t ms);
	/* any other control transfer, bit 7 of `type` is its direction; 0 bytes is an answer too */
	int (*setup)(void *ctx, uint8_t type, uint8_t request, uint16_t value, uint16_t index, uint8_t *buf, uint32_t len, uint32_t ms);
	uint64_t (*now_ms)(void *ctx);
	void (*sleep)(void *ctx, uint32_t ms);
	bool (*known)(void *ctx, const char *file);                                     /* is there such a file at all? */
	bool (*file)(void *ctx, const char *file, const uint8_t **data, size_t *len);  /* its bytes, unchanged until the end */
	void *(*alloc)(size_t len);
	void (*release)(void *p, size_t len);
	void (*say)(void *ctx, const char *text);
};

#define BTFW_NAME_MAX   48

struct btfw {
	const struct btfw_ops *ops;
	void *ctx;
	enum btfw_maker maker;
	bool reset_first;                       /* Intel 7260 class: see btfw_intel_identify() */
	/* filled in by btfw_identify() */
	char files[2][BTFW_NAME_MAX];           /* the firmware, then the settings that go with it */
	unsigned nfiles;
	int kind;                               /* for btfw_load() */
	uint8_t hw_variant, sbe_type, rom_version;
	uint16_t lmp_subversion;
	uint32_t chip, sent;                    /* MediaTek; Qualcomm: the version of its ROM */
	uint32_t build;                         /* Qualcomm: how new its ROM is */
	uint16_t release;                       /* Qualcomm: bcdDevice, to be filled in after btfw_init() */
	/* the event being read */
	uint8_t evt[2 + 255];
	uint32_t evt_len;
};

/* the maker is known from the USB ids */
void btfw_init(struct btfw *b, const struct btfw_ops *ops, void *ctx, enum btfw_maker maker, uint16_t product);
/* asks the chip what it is; changes nothing in it */
enum btfw_state btfw_identify(struct btfw *b);
/* before a running chip is handed over: resets its radio side (the firmware stays) and reads away what it still had to say.
 * It may come from a PC that was reset, or a connection that was cut, in the middle of a search: Apple's service would begin
 * reading inside one of the old results, never get into step, and give the adapter up for good. < 0: no answer */
int btfw_settle(struct btfw *b);
/* after BTFW_NEEDS, with all files there. 0: loaded; the device wants a USB reset now, MediaTek's must not get one,
 * and Qualcomm's starts anew by itself. BTFW_NOT_NEEDED: nothing sent, what the chip has is as new */
#define BTFW_NOT_NEEDED 1
int btfw_load(struct btfw *b);

/* linux-firmware has several names for one file ("Link:" in its WHENCE): the name of the file itself */
const char *btfw_real_name(const char *name);

/* ---- between the parts ---- */
void btfw_say(struct btfw *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* one whole event into b->evt; its length, or < 0 */
int btfw_event(struct btfw *b, uint32_t ms);
/* sends a command and waits for its Command Complete event. *ret: what follows the opcode (status first); its length or
 * < 0. With `vendor`, a vendor event (0xff) counts as the answer too, *ret is then its data and b->evt[0] is 0xff */
int btfw_command(struct btfw *b, uint16_t opcode, const uint8_t *data, uint8_t len, bool vendor, const uint8_t **ret);
enum btfw_state btfw_intel_identify(struct btfw *b);
int btfw_intel_load(struct btfw *b);
enum btfw_state btfw_rtl_identify(struct btfw *b);
int btfw_rtl_load(struct btfw *b);
enum btfw_state btfw_mtk_identify(struct btfw *b);
int btfw_mtk_load(struct btfw *b);
enum btfw_state btfw_qca_identify(struct btfw *b);
int btfw_qca_load(struct btfw *b);
int btfw_mtk_check(struct btfw *b, const uint8_t *fw, size_t len);
/* the part of a Realtek file for this chip, 0 or -1. *out: from ops->alloc(*out_len), room for `extra` bytes more */
int btfw_rtl_patch(struct btfw *b, const uint8_t *fw, size_t len, size_t extra, uint8_t **out, size_t *out_len);
/* checks an Intel .sfi before a byte of it is sent. 0 or -1 */
int btfw_intel_check(struct btfw *b, const uint8_t *fw, size_t len, uint32_t *body, uint32_t *boot_param);

#define BTFW_CMD_MS     2000
#define BTFW_LOADED_MS  5000

static inline uint16_t btfw_le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static inline uint32_t btfw_le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

#ifdef __cplusplus
}
#endif
#endif
