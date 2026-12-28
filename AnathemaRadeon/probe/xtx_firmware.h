// SPDX-License-Identifier: MIT
// Host and freestanding code. Layout inspection only, no firmware or hardware access.
#ifndef RP_XTX_FIRMWARE_H
#define RP_XTX_FIRMWARE_H
#include <stddef.h>
#include <stdint.h>

enum rp_xtx_kind { RP_XTX_SOS, RP_XTX_SMU };
enum { RP_XTX_MAX_PARTS = 16 };

struct rp_xtx_part {
	uint32_t id, offset, length; // absolute file offsets after parsing
};

struct rp_xtx_layout {
	uint32_t version, offset, length, count;
	struct rp_xtx_part part[RP_XTX_MAX_PARTS];
};

static inline uint32_t rp_xtx_le32(const uint8_t *p)
{
	return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

// Narrow to the packed MP 13.0 images observed on Navi 31. In SOS 2.0 the
// directory precedes the payload and describes components relative to it.
// In SMU 2.1 the microcode ends before the directory and the power tables.
// Their offsets are absolute. Never use the file length as the code length.
static inline int rp_xtx_layout_read(enum rp_xtx_kind kind, const uint8_t *data,
                                    size_t n, struct rp_xtx_layout *out)
{
	struct rp_xtx_layout l = {0, 0, 0, 0, {{0, 0, 0}}};
	if (!out) return -1;
	*out = l;
	if (!data || n < 256 || n > UINT32_MAX || rp_xtx_le32(data) != n ||
	    rp_xtx_le32(data + 12) != 13 || rp_xtx_le32(data + 24) != 256) return -1;
	l.version = rp_xtx_le32(data + 16);
	l.offset = 256;
	l.length = rp_xtx_le32(data + 20);
	if (!l.length || l.length > n - l.offset) return -1;

	uint32_t dir, stride, base, first;
	if (kind == RP_XTX_SOS) {
		if (rp_xtx_le32(data + 4) != 36 || rp_xtx_le32(data + 8) != 2 ||
		    l.length != n - l.offset) return -1;
		l.count = rp_xtx_le32(data + 32);
		dir = 36;
		stride = 16;
		if (!l.count || l.count > (l.offset - dir) / stride) return -1;
		first = base = l.offset;
	} else if (kind == RP_XTX_SMU) {
		if (rp_xtx_le32(data + 4) != 44 || rp_xtx_le32(data + 8) != 0x10002) return -1;
		l.count = rp_xtx_le32(data + 36);
		dir = rp_xtx_le32(data + 40);
		stride = 12;
		if (dir != l.offset + l.length || l.count > (n - dir) / stride) return -1;
		first = dir + l.count * stride;
		base = 0;
	} else return -1;

	if (l.count > RP_XTX_MAX_PARTS) return -1;
	for (uint32_t i = 0; i < l.count; ++i) {
		const uint8_t *p = data + dir + i * stride;
		struct rp_xtx_part *a = &l.part[i];
		a->id = rp_xtx_le32(p);
		uint32_t start = rp_xtx_le32(p + stride - 8);
		a->length = rp_xtx_le32(p + stride - 4);
		if (start > n - base || !a->length || a->length > n - base - start) return -1;
		a->offset = base + start;
		if (a->offset != first) return -1;
		first += a->length;
		for (uint32_t j = 0; j < i; ++j)
			if (l.part[j].id == a->id) return -1;
	}
	if (first != n) return -1;
	*out = l;
	return 0;
}
#endif
