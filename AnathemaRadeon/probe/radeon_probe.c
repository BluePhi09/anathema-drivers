// SPDX-License-Identifier: MIT
// See radeon_probe.h. Everything here only reads the buffers it is given and checks every offset against their length,
// which amdgpu does not do (it trusts the table in VRAM); a broken table must not take the kernel down.
#include "radeon_probe.h"

#ifndef __packed
#define __packed __attribute__((packed))
#endif
#define DECLARE_FLEX_ARRAY(T, n) struct { struct { } __empty_##n; T n[]; }
#define LITTLEENDIAN_CPU 1
#include "amd/discovery.h"
#include "amd/soc15_hw_ip.h"
#include "hwnames.h"
#include "fwtable.h"

#define HWIP_MAX_INSTANCE 44  // amdgpu.h
#define HW_ID_MAX 300

static void say(char *err, size_t n, const char *msg)
{
	size_t i = 0;
	if (!err || !n) return;
	for (; msg[i] && i + 1 < n; i++) err[i] = msg[i];
	err[i] = 0;
}

static uint16_t sum16(const uint8_t *p, size_t n)
{
	uint16_t s = 0;
	while (n--) s += *p++;
	return s;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

// one table from binary_header.table_list: offset 0 = absent; else signature/id at +0 and a checksum over `size`
// bytes, where `size` is read at size_at (u16 or u32) unless fixed is set
static int check_table(const uint8_t *bin, size_t len, const table_info *ti, uint32_t sig, int size_at, int size32,
                       uint32_t fixed, char *err, size_t errlen, const char *what)
{
	uint16_t off = ti->offset;
	if (!off) return 0;
	if ((size_t)off + 8 > len) { say(err, errlen, what); return -22; }
	if (rd32(bin + off) != sig) { say(err, errlen, what); return -22; }
	uint32_t size = fixed ? fixed : size32 ? rd32(bin + off + size_at) : rd16(bin + off + size_at);
	if ((size_t)off + size > len || sum16(bin + off, size) != ti->checksum) { say(err, errlen, what); return -22; }
	return 0;
}

int rp_parse_discovery(const uint8_t *bin, size_t len, struct rp_result *out, char *err, size_t errlen)
{
	const binary_header *bh = (const binary_header *)bin;
	out->count = 0;
	if (len < sizeof(*bh) || bh->binary_signature != BINARY_SIGNATURE) {
		say(err, errlen, "binary signature");
		return -2;  // no table (or not ready): the usual answer on pre-discovery GPUs and in QEMU
	}
	size_t start = offsetof(binary_header, binary_checksum) + sizeof(bh->binary_checksum);
	if (bh->binary_size > len || bh->binary_size < start || sum16(bin + start, bh->binary_size - start) != bh->binary_checksum) {
		say(err, errlen, "binary checksum");
		return -22;
	}
	len = bh->binary_size;
	out->bin_major = bh->version_major; out->bin_minor = bh->version_minor; out->bin_size = bh->binary_size;
	int r;
	if ((r = check_table(bin, len, &bh->table_list[IP_DISCOVERY], DISCOVERY_TABLE_SIGNATURE, 6, 0, 0, err, errlen, "ip discovery table")) ||
	    (r = check_table(bin, len, &bh->table_list[GC], GC_TABLE_ID, 8, 1, 0, err, errlen, "gc table")) ||
	    (r = check_table(bin, len, &bh->table_list[HARVEST_INFO], HARVEST_TABLE_SIGNATURE, 0, 0, sizeof(struct harvest_table), err, errlen, "harvest table")) ||
	    (r = check_table(bin, len, &bh->table_list[VCN_INFO], VCN_INFO_TABLE_ID, 8, 1, 0, err, errlen, "vcn table")))
		return r;
	uint16_t ioff = bh->table_list[IP_DISCOVERY].offset;
	if (!ioff || (size_t)ioff + sizeof(ip_discovery_header) > len) { say(err, errlen, "no ip discovery table"); return -22; }
	const ip_discovery_header *ih = (const ip_discovery_header *)(bin + ioff);
	out->ip_version = ih->version;
	out->num_dies = ih->num_dies;
	int wide = ih->version >= 4 && ih->base_addr_64_bit;
	if (ih->num_dies > 16) { say(err, errlen, "num_dies"); return -22; }
	for (unsigned d = 0; d < ih->num_dies; d++) {
		size_t at = ih->die_info[d].die_offset;
		if (at + sizeof(die_header) > len) { say(err, errlen, "die offset"); return -22; }
		const die_header *dh = (const die_header *)(bin + at);
		if (dh->die_id != d) { say(err, errlen, "die id"); return -22; }
		at += sizeof(*dh);
		for (unsigned j = 0; j < dh->num_ips; j++) {
			if (at + 8 > len) { say(err, errlen, "ip entry outside the binary"); return -22; }
			const ip_v4 *e = (const ip_v4 *)(bin + at);
			size_t next = at + 8 + (size_t)e->num_base_address * (wide ? 8 : 4);
			if (next > len) { say(err, errlen, "ip base addresses outside the binary"); return -22; }
			// amdgpu_discovery_validate_ip: skip, do not fail
			if (e->instance_number < HWIP_MAX_INSTANCE && e->hw_id < HW_ID_MAX && out->count < RP_MAX_BLOCKS) {
				struct rp_block *b = &out->block[out->count++];
				b->hw_id = e->hw_id; b->die = (uint8_t)d; b->instance = e->instance_number;
				b->major = e->major; b->minor = e->minor; b->revision = e->revision;
				b->variant = ih->version >= 3 ? e->variant : 0;
				b->subrev = ih->version >= 3 ? e->sub_revision : 0;
				b->harvest = ih->version < 3 ? ((const struct ip *)e)->harvest : 0;
				b->num_base = e->num_base_address;
				b->base0 = !e->num_base_address ? 0 : wide ? (uint32_t)rd32(bin + at + 8) & 0x3FFFFFFF : rd32(bin + at + 8);
				b->base2 = e->num_base_address < 3 ? 0 : wide ? rd32(bin + at + 24) & 0x3FFFFFFF : rd32(bin + at + 16);
			}
			at = next;
		}
	}
	// v3/v4 moved harvesting out of the per-IP nibble. Record exclusions
	// from the separately checksummed table without dropping the IP version.
	// No die is encoded here, so conservatively flag every matching pair.
	const uint16_t hoff = bh->table_list[HARVEST_INFO].offset;
	if (hoff && ih->version >= 3) {
		const struct harvest_table *ht = (const struct harvest_table *)(bin + hoff);
		for (size_t j = 0; j < sizeof(ht->list) / sizeof(ht->list[0]); ++j) {
			const struct harvest_info *entry = &ht->list[j];
			if (!entry->hw_id) continue;
			for (int k = 0; k < out->count; ++k) {
				struct rp_block *b = &out->block[k];
				if (b->hw_id == entry->hw_id && b->instance == entry->number_instance)
					b->harvest = 1;
			}
		}
	}
	return 0;
}

const char *rp_hw_name(unsigned hw_id)
{
	return hw_id < HW_ID_MAX && hw_id_names[hw_id] ? hw_id_names[hw_id] : "?";
}

int rp_version(const struct rp_result *r, unsigned hw_id)
{
	for (int i = 0; i < r->count; i++) {
		const struct rp_block *b = &r->block[i];
		if (b->hw_id == hw_id && b->instance == 0 && b->die == 0)
			return RP_IP_VERSION(b->major, b->minor, hw_id == VCN_HWID ? b->revision & ~0xc0 : b->revision);
	}
	return -1;
}

static int put(char *buf, size_t len, size_t at, const char *s)
{
	while (*s && at + 1 < len) buf[at++] = *s++;
	if (at < len) buf[at] = 0;
	return (int)at;
}

static int putn(char *buf, size_t len, size_t at, unsigned v)
{
	char t[12]; int i = 11; t[i] = 0;
	do t[--i] = (char)('0' + v % 10); while (v /= 10);
	return put(buf, len, at, t + i);
}

static int streq(const char *a, const char *b)
{
	while (*a && *a == *b) a++, b++;
	return *a == *b;
}

// amdgpu_ucode_ip_version_decode for the blocks with firmware files
int rp_ucode_prefix(const struct rp_result *r, unsigned hw_id, char *buf, size_t len)
{
	const char *name = hw_id == GC_HWID ? "gc" : hw_id == SDMA0_HWID ? "sdma" : hw_id == MP0_HWID ? "psp" :
	                   hw_id == MP1_HWID ? "smu" : hw_id == VCN_HWID ? "vcn" : hw_id == VPE_HWID ? "vpe" :
	                   hw_id == ISP_HWID ? "isp" : 0;
	int v = rp_version(r, hw_id);
	if (!name || v < 0) return 0;
	int at = put(buf, len, 0, name);
	at = put(buf, len, at, "_"); at = putn(buf, len, at, v >> 16);
	at = put(buf, len, at, "_"); at = putn(buf, len, at, (v >> 8) & 0xff);
	at = put(buf, len, at, "_"); at = putn(buf, len, at, v & 0xff);
	return 1;
}

int rp_firmware(const struct rp_result *r, rp_fw_fn fn, void *ctx)
{
	static const unsigned ids[] = { GC_HWID, MP0_HWID, MP1_HWID, SDMA0_HWID, VCN_HWID, VPE_HWID, ISP_HWID };
	static const char *const names[] = { "GC", "PSP", "SMU", "SDMA", "VCN", "VPE", "ISP" };
	int n = 0;
	char p[32];
	for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
		if (!rp_ucode_prefix(r, ids[i], p, sizeof(p))) continue;
		for (unsigned k = 0; k < sizeof(rp_fw_table) / sizeof(rp_fw_table[0]); k++)
			if (streq(rp_fw_table[k].prefix, p)) { fn(ctx, names[i], rp_fw_table[k].file); n++; }
	}
	int dcn = rp_version(r, DMU_HWID);
	for (unsigned k = 0; dcn >= 0 && k < sizeof(rp_dmub_table) / sizeof(rp_dmub_table[0]); k++)
		if (rp_dmub_table[k].ver == (unsigned)dcn) { fn(ctx, "DCN", rp_dmub_table[k].file); n++; }
	return n;
}

// UEFI_ACPI_VFCT (atombios.h): 36-byte ACPI header, UUID, VBIOSImageOffset at 0x34; then VFCT_IMAGE_HEADER (0x1c bytes)
// + image, repeated. Same walk as amdgpu_acpi_vfct_bios.
int rp_vfct_find(const uint8_t *tbl, size_t len, unsigned bus, unsigned dev, unsigned fn, unsigned vendor, unsigned device,
                 const uint8_t **img, uint32_t *imglen)
{
	if (len < 0x4c || rd32(tbl) != 0x54434656 /* "VFCT" */) return -2;
	if (rd32(tbl + 4) < len) len = rd32(tbl + 4);
	size_t off = rd32(tbl + 0x34);
	while (off < len) {
		const uint8_t *h = tbl + off;
		if (off + 0x1c > len) return -22;
		uint32_t n = rd32(h + 0x18);
		off += 0x1c;
		if (n > len - off) return -22;
		off += n;
		if (n && rd32(h) == bus && rd32(h + 4) == dev && rd32(h + 8) == fn && rd16(h + 12) == vendor && rd16(h + 14) == device) {
			*img = h + 0x1c; *imglen = n;
			return 0;
		}
	}
	return -2;
}

int rp_atom_valid(const uint8_t *b, size_t len)
{
	if (len < 0x4a || b[0] != 0x55 || b[1] != 0xaa) return 0;
	size_t h = rd16(b + 0x48);
	if (!h || h + 8 > len) return 0;
	const uint8_t *s = b + h + 4;
	return (s[0] == 'A' && s[1] == 'T' && s[2] == 'O' && s[3] == 'M') || (s[0] == 'M' && s[1] == 'O' && s[2] == 'T' && s[3] == 'A');
}

uint32_t rp_fnv1a(const uint8_t *p, size_t len)
{
	uint32_t h = 2166136261u;
	while (len--) h = (h ^ *p++) * 16777619u;
	return h;
}

int rp_read_discovery(const struct rp_mmio *m, uint8_t *buf, size_t len, uint32_t *vram_mb, uint32_t *c2pmsg33,
                      char *err, size_t errlen)
{
	uint32_t msg = 0;
	for (int i = 0; i < 1000; i++) {  // IFWI init done; long finished after the firmware booted
		msg = m->rd(m->ctx, RP_mmMP0_SMN_C2PMSG_33);
		if (msg == ~0u || (msg & 0x80000000u)) break;  // ~0: register outside the BAR, waiting is pointless
		m->sleep_ms(m->ctx, 1);
	}
	*c2pmsg33 = msg;
	uint32_t mb = m->rd(m->ctx, RP_mmRCC_CONFIG_MEMSIZE);
	*vram_mb = mb;
	if (mb == ~0u) { say(err, errlen, "MMIO reads all ones (BAR off or not this ASIC's layout)"); return -5; }
	if (!mb) { say(err, errlen, "RCC_CONFIG_MEMSIZE 0 (table only via ACPI TMR, not read)"); return -19; }
	// Neither an unreadable status register nor a timed-out wait proves that
	// the firmware has finished populating the discovery table.
	if (msg == ~0u) { say(err, errlen, "C2PMSG_33 unreadable"); return -5; }
	if (!(msg & 0x80000000u)) { say(err, errlen, "timed out waiting for C2PMSG_33 firmware readiness"); return -110; }
	if (!len || (len & 3) || len > RP_DISCOVERY_TMR_SIZE) {
		say(err, errlen, "invalid discovery read length");
		return -22;
	}
	uint64_t pos = ((uint64_t)mb << 20) - RP_DISCOVERY_TMR_OFFSET;
	if (m->aper && m->aper(m->ctx, pos, buf, len) == 0) return RP_SRC_APERTURE;
#ifdef RADEON_P0_APERTURE_ONLY
	say(err, errlen, "discovery unavailable through BAR0 (aperture-only build)");
	return -1;
#else
	if (!m->allow_index) { say(err, errlen, "table beyond the BAR0 aperture, MM_INDEX not allowed (boot-arg radeonprobe=mmindex)"); return -1; }
	if (!m->wr) { say(err, errlen, "MM_INDEX writer unavailable"); return -22; }
	// amdgpu_device_mm_access, read direction; afterwards the window points back where it was
	uint32_t old = m->rd(m->ctx, RP_mmMM_INDEX), oldhi = m->rd(m->ctx, RP_mmMM_INDEX_HI), hi = ~0u;
	for (size_t i = 0; i < len; i += 4) {
		uint64_t p = pos + i;
		m->wr(m->ctx, RP_mmMM_INDEX, (uint32_t)p | 0x80000000u);
		if ((uint32_t)(p >> 31) != hi) m->wr(m->ctx, RP_mmMM_INDEX_HI, hi = (uint32_t)(p >> 31));
		uint32_t v = m->rd(m->ctx, RP_mmMM_DATA);
		buf[i] = (uint8_t)v; buf[i + 1] = (uint8_t)(v >> 8); buf[i + 2] = (uint8_t)(v >> 16); buf[i + 3] = (uint8_t)(v >> 24);
	}
	m->wr(m->ctx, RP_mmMM_INDEX_HI, oldhi);
	m->wr(m->ctx, RP_mmMM_INDEX, old);
	return RP_SRC_MM_INDEX;
#endif
}

// MP 13.0.0, segment zero, dword units. C2PMSG_35 is the boot loader
// mailbox and C2PMSG_81 holds the secure OS counter. Sample without
// sending a message, programming an index register or polling for a change.
int rp_xtx_mp0(const struct rp_mmio *m, uint32_t dwords, unsigned vendor, unsigned device,
               const struct rp_result *r, struct rp_mp0 *out)
{
	if (!out) return -22;
	out->boot = out->counter = 0;
	if (!m || !m->rd || m->allow_index || !r || vendor != 0x1002 || device != 0x744c ||
	    r->ip_version != 3 || r->num_dies != 1 || r->count < 1 || r->count >= RP_MAX_BLOCKS)
		return -22;
	const struct rp_block *mp = 0;
	for (int i = 0; i < r->count; ++i) {
		const struct rp_block *b = &r->block[i];
		if (b->hw_id != MP0_HWID) continue;
		if (mp || b->die || b->instance || b->harvest || !b->num_base || b->base0 != 0x16000 ||
		    b->major != 13 || b->minor || b->revision) return -22;
		mp = b;
	}
	if (!mp || dwords <= mp->base0 + 0x91) return -22;
	uint32_t ready = m->rd(m->ctx, RP_mmMP0_SMN_C2PMSG_33);
	if (ready == ~0u || !(ready & 0x80000000u)) return -5;
	uint32_t boot = m->rd(m->ctx, mp->base0 + 0x63);
	if (boot == ~0u) return -5;
	uint32_t counter = m->rd(m->ctx, mp->base0 + 0x91);
	if (counter == ~0u || m->rd(m->ctx, RP_mmMP0_SMN_C2PMSG_33) != ready) return -5;
	out->boot = boot;
	out->counter = counter;
	return 0;
}

// DCN 3.2.0 segment 2. Read status and control only, never interrupt ACK.
int rp_xtx_display(const struct rp_mmio *m, uint32_t dwords, unsigned vendor, unsigned device,
                   const struct rp_result *r, struct rp_display *out)
{
	if (!out) return -22;
	struct rp_dcn_snapshot snapshot;
	int rc = rp_xtx_snapshot(m, dwords, vendor, device, r, &snapshot);
	*out = snapshot.masks;
	return rc;
}

int rp_xtx_snapshot(const struct rp_mmio *m, uint32_t dwords, unsigned vendor, unsigned device,
                    const struct rp_result *r, struct rp_dcn_snapshot *out)
{
	if (!out) return -22;
	*out = (struct rp_dcn_snapshot){0};
	if (!m || !m->rd || m->allow_index || !r || vendor != 0x1002 || device != 0x744c ||
	    r->ip_version != 3 || r->num_dies != 1 || r->count < 1 || r->count >= RP_MAX_BLOCKS)
		return -22;
	const struct rp_block *d = 0;
	for (int i = 0; i < r->count; ++i) {
		const struct rp_block *b = &r->block[i];
		if (b->hw_id != DMU_HWID) continue;
		if (d || b->die || b->instance || b->harvest || b->major != 3 || b->minor != 2 ||
		    b->revision || b->num_base < 3 || b->base2 != 0x34c0) return -22;
		d = b;
	}
	if (!d || dwords <= d->base2 + 0x1f36) return -22;
	struct rp_dcn_snapshot v = {0};
	for (unsigned i = 0; i < 4; ++i) {
		uint32_t otg = m->rd(m->ctx, d->base2 + 0x1b41 + 0x80*i);
		uint32_t hubp = m->rd(m->ctx, d->base2 + 0x5f3 + 0xdc*i);
		if (otg == ~0u || hubp == ~0u) return -5;
		v.otg[i] = otg;
		v.hubp[i] = hubp;
		v.masks.timing |= (otg & 1) << i;
		v.masks.blank |= (hubp & 1) << i;
	}
	for (unsigned i = 0; i < 5; ++i) {
		uint32_t status = m->rd(m->ctx, d->base2 + 0x1f14 + 8*i);
		uint32_t control = m->rd(m->ctx, d->base2 + 0x1f16 + 8*i);
		if (status == ~0u || control == ~0u) return -5;
		v.hpd_status[i] = status;
		v.hpd_control[i] = control;
		v.masks.enabled |= ((control >> 28) & 1) << i;
		v.masks.sense |= ((status >> 1) & 1) << i;
		v.masks.delayed |= ((status >> 4) & 1) << i;
	}
	*out = v;
	return 0;
}
