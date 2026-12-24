/* SPDX-License-Identifier: ISC */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "mt76_diag.h"

int main(void)
{
	struct mt76_diag d;
	uint8_t p[64];
	const unsigned hdrs[] = { 24, 32 };

	for (unsigned h = 0; h < 2; h++) {
		unsigned hdr = hdrs[h];
		memset(&d, 0, sizeof d);
		memset(p, 0, sizeof p);
		assert(mt76_diag_count(&d) == 0);
		p[0] = 0x40; p[3] = 0x38;
		p[hdr + 4] = 1; p[hdr + 5] = 11; p[hdr + 6] = 4; p[hdr + 8] = 0xed;
		mt76_diag_note(&d, 0, 100, p, 48, hdr);
		const struct mt76_seen *s = mt76_diag_get(&d, 0);
		assert(s->parsed && s->eid == 1 && s->seq == 11 && s->option == 4 && s->ext_eid == 0xed);
		assert(s->rxd0 == 0x38000040 && s->len == 48 && s->ms == 100);
		/* too short for an event header: nothing read past it */
		mt76_diag_note(&d, 2, 101, p, hdr + 8, hdr);
		assert(!mt76_diag_get(&d, 1)->parsed && !mt76_diag_get(&d, 1)->seq && mt76_diag_get(&d, 1)->ring == 2);
		mt76_diag_note(&d, 1, 102, p, 2, hdr);
		assert(mt76_diag_get(&d, 2)->rxd0 == 0);
		for (unsigned i = 0; i < 40; i++)
			mt76_diag_note(&d, 0, 200 + i, p, 48, hdr);
		assert(d.total == 43 && mt76_diag_count(&d) == MT76_DIAG_KEPT);
		assert(mt76_diag_get(&d, 0)->ms == 224 && mt76_diag_get(&d, MT76_DIAG_KEPT - 1)->ms == 239);
	}
	puts("mt76 diag: ok");
	return 0;
}
