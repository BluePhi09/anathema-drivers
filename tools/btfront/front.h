/* SPDX-License-Identifier: MIT */
/* front: what stands between macOS' Bluetooth service and the real adapter. No macOS in here: the host test runs the same code.
 * Everything passes unchanged while the chip is there. When it goes and comes back, the service must not have to notice: open connections
 * are reported as lost, commands wait a moment, and a chip that starts anew gets every setting again that the service had made.
 * From the Bluetooth Core specification, volume 4 part E; numbers in the comments are its opcodes. */
#ifndef ANX_FRONT_H
#define ANX_FRONT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define FRONT_KEPT 192          /* settings remembered */
#define FRONT_HELD 8            /* commands that wait for the chip */
#define FRONT_CONNS 32
#define FRONT_ACL 4096
#define FRONT_HOLD_MS 2500      /* the service gives up on a command after a few seconds: answer before that */
#define FRONT_REPLY_MS 5000     /* a chip that takes longer is dead */
struct front_cmd { uint16_t len; uint8_t b[258]; uint64_t at; };
struct front {
	void *ctx;
	void (*to_chip)(void *ctx, const uint8_t *cmd, size_t len);
	void (*to_host)(void *ctx, bool acl, const uint8_t *p, size_t len);     /* one whole event or ACL packet */
	bool here;                              /* the chip is there and has its settings */
	int replay;                             /* number of the setting being repeated, -1 = none */
	uint64_t replay_at;
	struct front_cmd kept[FRONT_KEPT], held[FRONT_HELD], open[FRONT_HELD];  /* open: sent, not answered */
	int nkept, nheld, nopen;
	uint16_t conn[FRONT_CONNS]; int nconn;
	uint8_t evt[257]; size_t evt_len; uint64_t evt_at;
	uint8_t acl[FRONT_ACL + 4]; size_t acl_len, acl_skip; uint64_t acl_at;
	unsigned long lost, back, failed, refused, odd;
};
void front_init(struct front *f, void *ctx, void (*to_chip)(void *, const uint8_t *, size_t), void (*to_host)(void *, bool, const uint8_t *, size_t));
void front_command(struct front *f, const uint8_t *p, size_t len, uint64_t now);        /* from macOS */
void front_event(struct front *f, const uint8_t *p, size_t len, uint64_t now);          /* one transfer from the chip, a part of an event perhaps */
void front_acl(struct front *f, const uint8_t *p, size_t len, uint64_t now);
void front_lost(struct front *f, uint64_t now);
void front_back(struct front *f, uint64_t now);         /* the chip answers and runs its firmware, but knows nothing yet */
bool front_tick(struct front *f, uint64_t now);         /* a few times a second. false: the chip is dead, start it anew */
#endif
