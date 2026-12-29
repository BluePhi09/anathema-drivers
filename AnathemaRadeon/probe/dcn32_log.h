// SPDX-License-Identifier: MIT
#ifndef RP_DCN32_LOG_H
#define RP_DCN32_LOG_H

#include "radeon_probe.h"

// Share the actual register labels and ordering with the host test. The
// mapping is already released. Only the captured words are available here.
typedef void rp_dcn_emit(const char *, ...) __attribute__((format(printf, 1, 2)));

static inline void rp_log_dcn32(rp_dcn_emit *emit, int status, const struct rp_dcn_snapshot *s)
{
	if (status) {
		emit("AnathemaRadeonP0: DCN32 snapshot unavailable (%d)\n", status);
		return;
	}
	for (unsigned i = 0; i < 4; ++i)
		emit("AnathemaRadeonP0: DCN32 pipe%u OTG=0x%08x HUBP=0x%08x\n", i, s->otg[i], s->hubp[i]);
	for (unsigned i = 0; i < 5; ++i)
		emit("AnathemaRadeonP0: DCN32 HPD%u STATUS=0x%08x CONTROL=0x%08x\n", i, s->hpd_status[i], s->hpd_control[i]);
	const struct rp_display *d = &s->masks;
	emit("AnathemaRadeonP0: DCN32 timing %#x blank %#x HPD enabled %#x sense %#x delayed %#x\n",
	     d->timing, d->blank, d->enabled, d->sense, d->delayed);
}

#endif
