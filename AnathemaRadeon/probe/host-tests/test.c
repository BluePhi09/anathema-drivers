// SPDX-License-Identifier: MIT
// Host tests for radeon_probe.c. The discovery binary and VFCT table are built here from the layouts in discovery.h and
// atombios.h with made-up base addresses: no dump of a real GPU. The IP versions are the ones public for Krackan Point
// (amdgpu sources, Mesa ac_gpu_info.c). Run: ./run.sh
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../radeon_probe.h"

static uint8_t bin[RP_DISCOVERY_TMR_SIZE];
static size_t at;
static void w8(size_t o, unsigned v) { bin[o] = (uint8_t)v; }
static void w16(size_t o, unsigned v) { w8(o, v); w8(o + 1, v >> 8); }
static void w32(size_t o, uint32_t v) { w16(o, v); w16(o + 2, v >> 16); }
static uint16_t sum(size_t o, size_t n) { uint16_t s = 0; while (n--) s += bin[o++]; return s; }

struct ipdef { unsigned hw, inst, maj, min, rev, var, sub, nbase; };
// GC 11.5.2, DCN 3.5.0 (DMU), PSP/SMU 14.0.4, SDMA 6.1.2, VCN 4.0.5 (revision with "encode disabled" bit 0x80 set,
// amdgpu strips bits 7:6), VPE 6.1.3, NBIF, MMHUB, OSSSYS, HDP, a second VCN instance-less entry
static const struct ipdef krackan[] = {
	{11, 0, 11, 5, 2, 0, 0, 2}, {271, 0, 3, 5, 0, 0, 0, 3}, {255, 0, 14, 0, 4, 0, 0, 2}, {1, 0, 14, 0, 4, 0, 0, 1},
	{42, 0, 6, 1, 2, 0, 0, 1}, {12, 0, 4, 0, 5 | 0x80, 0, 0, 2}, {21, 0, 6, 1, 3, 0, 0, 1}, {108, 0, 7, 11, 3, 0, 0, 2},
	{34, 0, 3, 3, 1, 0, 0, 1}, {40, 0, 6, 1, 0, 0, 0, 1}, {41, 0, 6, 1, 0, 0, 0, 1}, {4, 0, 14, 0, 0, 1, 2, 1},
};

// Strix Point (1002:150E, Radeon 880M/890M): GC 11.5.0, DCN 3.5.0, PSP/SMU 14.0.0, SDMA 6.1.0, VCN 4.0.5, VPE 6.1.0,
// NBIO 7.11.0, MMHUB 3.3.0 (public Linux values; no dump of the laptop's table yet)
static const struct ipdef strix[] = {
	{11, 0, 11, 5, 0, 0, 0, 2}, {271, 0, 3, 5, 0, 0, 0, 3}, {255, 0, 14, 0, 0, 0, 0, 2}, {1, 0, 14, 0, 0, 0, 0, 1},
	{42, 0, 6, 1, 0, 0, 0, 1}, {12, 0, 4, 0, 5 | 0x80, 0, 0, 2}, {21, 0, 6, 1, 0, 0, 0, 1}, {108, 0, 7, 11, 0, 0, 0, 2},
	{34, 0, 3, 3, 0, 0, 0, 1}, {40, 0, 6, 1, 0, 0, 0, 1}, {41, 0, 6, 1, 0, 0, 0, 1},
};

// binary_header, ip_discovery_header (version iv, 64-bit bases if wide), one die; returns binary size
static size_t build(const struct ipdef *ips, int n, int iv, int wide)
{
	memset(bin, 0, sizeof(bin));
	size_t ih = 0x60, die = ih + 0x50;  // header 0x34 bytes, ip header 0x4c; leave gaps like the real table
	w32(ih, 0x53445049); w16(ih + 4, iv); w32(ih + 8, 0); w16(ih + 12, 1);
	w16(ih + 14, 0); w16(ih + 16, die);  // die_info[0]
	if (wide) w8(ih + 14 + 64, 1);       // base_addr_64_bit after die_info[16]
	w16(die, 0); w16(die + 2, n);
	at = die + 4;
	for (int i = 0; i < n; i++) {
		w16(at, ips[i].hw); w8(at + 2, ips[i].inst); w8(at + 3, ips[i].nbase);
		w8(at + 4, ips[i].maj); w8(at + 5, ips[i].min); w8(at + 6, ips[i].rev); w8(at + 7, ips[i].sub | ips[i].var << 4);
		at += 8;
		for (unsigned k = 0; k < ips[i].nbase; k++) {
			if (wide) { w32(at, 0x1000 * (i + 1) + k); w32(at + 4, 0xabc0); at += 8; }  // upper half: ASIC-specific bits
			else { w32(at, 0x1000 * (i + 1) + k); at += 4; }
		}
	}
	size_t ipsize = at - ih;
	w16(ih + 6, ipsize);
	// binary header: signature, version 1.0, checksum, size, table_list[IP_DISCOVERY]
	w32(0, 0x28211407); w16(4, 1); w16(6, 0);
	w16(12, ih); w16(14, sum(ih, ipsize)); w16(16, ipsize);
	w16(10, at);
	w16(8, sum(10, at - 10));
	return at;
}

static char seen[512];
static void collect(void *ctx, const char *block, const char *file) { (void)ctx; strcat(seen, block); strcat(seen, ":"); strcat(seen, file); strcat(seen, " "); }

// register mock: MM_INDEX/MM_INDEX_HI/MM_DATA over a fake VRAM, plus MEMSIZE and C2PMSG_33
// Back only the discovery bytes, including for a 24 GiB card.
static uint64_t table_pos, aperture_bytes, last_pos;
static uint32_t idx, idxhi, memsize_mb, c2p, writes, ready_after, attempts;
static uint32_t mrd(void *c, uint32_t r)
{
	(void)c;
	if (r == RP_mmRCC_CONFIG_MEMSIZE) return memsize_mb;
	if (r == RP_mmMP0_SMN_C2PMSG_33) return ready_after && ready_after-- ? 0 : c2p;
	if (r == RP_mmMM_INDEX) return idx;
	if (r == RP_mmMM_INDEX_HI) return idxhi;
	if (r == RP_mmMM_DATA) {
		uint64_t p = ((uint64_t)idxhi << 31) | (idx & 0x7fffffff);
		assert(idx & 0x80000000u);
		assert(p >= table_pos && p - table_pos <= sizeof(bin) - 4);
		uint32_t v; memcpy(&v, bin + (p - table_pos), 4); return v;
	}
	return ~0u;
}
static void mwr(void *c, uint32_t r, uint32_t v) { (void)c; writes++; if (r == RP_mmMM_INDEX) idx = v; else if (r == RP_mmMM_INDEX_HI) idxhi = v; else assert(!"write outside the MM_INDEX window"); }
static unsigned slept; static void msleep(void *c, unsigned ms) { (void)c; slept += ms; }
static int aper(void *c, uint64_t pos, uint8_t *b, size_t len)
{
	(void)c;
	attempts++;
	last_pos = pos;
	if (pos > aperture_bytes || len > aperture_bytes - pos) return -1;
	assert(pos == table_pos && len <= sizeof(bin));
	memcpy(b, bin, len);
	return 0;
}

struct display_fixture { unsigned reads, fail; const uint32_t *data; };
static uint32_t display_read(void *ctx, uint32_t reg)
{
	struct display_fixture *f = ctx;
	static const uint32_t offsets[] = {
		0x1b41,0x5f3,0x1bc1,0x6cf,0x1c41,0x7ab,0x1cc1,0x887,
		0x1f14,0x1f16,0x1f1c,0x1f1e,0x1f24,0x1f26,0x1f2c,0x1f2e,0x1f34,0x1f36
	};
	static const uint32_t values[] = {
		0x101,0,0x100,1,0,1,1,0,
		0x12,0x10fa09c4,2,0,16,0,1,0,0,0x10000000
	};
	unsigned i = f->reads++;
	assert(i < 18 && reg == 0x34c0 + offsets[i]);
	return i == f->fail ? ~0u : (f->data ? f->data : values)[i];
}

static void test_display(void)
{
	struct display_fixture f = {0,18,NULL};
	struct rp_mmio io = {.rd=display_read,.ctx=&f};
	struct rp_result r = {.ip_version=3,.num_dies=1,.count=1};
	r.block[0] = (struct rp_block){.hw_id=271,.major=3,.minor=2,.num_base=3,.base2=0x34c0};
	struct rp_display v;
	const unsigned size = 0x34c0 + 0x1f37;
#define DISPLAY() rp_xtx_display(&io,size,0x1002,0x744c,&r,&v)
	assert(rp_xtx_display(&io,size-1,0x1002,0x744c,&r,&v)<0);
	assert(rp_xtx_display(&io,size,0x1002,0x13c0,&r,&v)<0);
	io.allow_index=1; assert(DISPLAY()<0); io.allow_index=0;
	r.block[1]=r.block[0]; r.count=2; assert(DISPLAY()<0); r.count=1;
	r.block[0].base2--; assert(DISPLAY()<0); r.block[0].base2++;
	r.block[0].harvest=1; assert(DISPLAY()<0); r.block[0].harvest=0;
	r.block[0].minor=1; assert(DISPLAY()<0); r.block[0].minor=2;
	assert(!f.reads && !DISPLAY() && f.reads==18);
	assert(v.timing==9 && v.blank==6 && v.enabled==17 && v.sense==3 && v.delayed==5);
	for (unsigned i=0;i<18;++i) {
		f.reads=0; f.fail=i;
		v=(struct rp_display){1,1,1,1,1};
		assert(DISPLAY()<0 && !v.timing && !v.blank && !v.enabled && !v.sense && !v.delayed);
	}
	// The mask is zero in both cases. Preserve nonzero, unrelated bits without rereading MMIO.
	uint32_t words[18] = {0};
	struct rp_dcn_snapshot snap, zero = {0};
#define SNAP() rp_xtx_snapshot(&io,size,0x1002,0x744c,&r,&snap)
	f=(struct display_fixture){0,18,words};
	assert(!SNAP() && f.reads==18 && !memcmp(&snap,&zero,sizeof(snap)));
	for (unsigned i=0;i<18;++i) words[i]=0x80000100u + (i<<8);
	f.reads=0;
	assert(!SNAP() && f.reads==18 && !memcmp(&snap.masks,&zero.masks,sizeof(snap.masks)));
	for (unsigned i=0;i<4;++i)
		assert(snap.otg[i]==words[2*i] && snap.hubp[i]==words[2*i+1]);
	for (unsigned i=0;i<5;++i)
		assert(snap.hpd_status[i]==words[8+2*i] && snap.hpd_control[i]==words[9+2*i]);
	for (unsigned i=0;i<18;++i) {
		memset(&snap,0xa5,sizeof(snap));
		f.reads=0; f.fail=i;
		assert(SNAP()==-5 && !memcmp(&snap,&zero,sizeof(snap)));
	}
	memset(&snap,0xa5,sizeof(snap));
	f.reads=0; r.block[0].base2--;
	assert(SNAP()==-22 && !f.reads && !memcmp(&snap,&zero,sizeof(snap)));
	assert(rp_xtx_snapshot(&io,size,0x1002,0x744c,&r,NULL)==-22 && !f.reads);
#undef SNAP
#undef DISPLAY
}

struct mp_fixture {
	unsigned reads;
	uint32_t values[4];
};

static uint32_t mp_read(void *ctx, uint32_t reg)
{
	struct mp_fixture *f = ctx;
	static const unsigned regs[] = { 0x16061, 0x16063, 0x16091, 0x16061 };
	assert(f->reads < 4 && regs[f->reads] == reg);
	return f->values[f->reads++];
}

static void test_mp0(void)
{
	struct mp_fixture f = { 0, { 0x80000000, 0x80000000, 17, 0x80000000 } };
	struct rp_mmio io = { .rd = mp_read, .ctx = &f };
	struct rp_result r = { .ip_version = 3, .num_dies = 1, .count = 1 };
	struct rp_block *b = &r.block[0];
	*b = (struct rp_block){ .hw_id = 255, .major = 13, .num_base = 1, .base0 = 0x16000 };
	struct rp_mp0 sample = { 8, 9 };
	const unsigned size = 0x16092;
	assert(rp_xtx_mp0(&io, size, 0x1002, 0x13c0, &r, &sample) < 0);
	assert(!sample.boot && !sample.counter);
	assert(rp_xtx_mp0(&io, size, 0x8086, 0x744c, &r, &sample) < 0);
	assert(rp_xtx_mp0(&io, size - 1, 0x1002, 0x744c, &r, &sample) < 0);
#define SAMPLE() rp_xtx_mp0(&io, size, 0x1002, 0x744c, &r, &sample)
	r.block[1] = *b;
	r.count = 2;
	assert(SAMPLE() < 0);
	r.count = RP_MAX_BLOCKS;
	assert(SAMPLE() < 0);
	r.count = 1;
	r.ip_version = 4;
	assert(SAMPLE() < 0);
	r.ip_version = 3;
	r.num_dies = 2;
	assert(SAMPLE() < 0);
	r.num_dies = 1;
	b->major = 14;
	assert(SAMPLE() < 0);
	b->major = 13;
	b->harvest = 1;
	assert(SAMPLE() < 0);
	b->harvest = 0;
	b->base0++;
	assert(SAMPLE() < 0);
	b->base0--;
	b->revision++;
	assert(SAMPLE() < 0);
	b->revision--;
	io.allow_index = 1;
	assert(SAMPLE() < 0);
	io.allow_index = 0;
	assert(!f.reads);
	assert(!SAMPLE() && f.reads == 4 && sample.boot == 0x80000000 && sample.counter == 17);
	for (unsigned i = 0; i < 4; ++i) {
		uint32_t saved = f.values[i];
		f.values[i] = ~0u;
		f.reads = 0;
		assert(SAMPLE() == -5 && f.reads == i + 1 && !sample.boot && !sample.counter);
		f.values[i] = saved;
	}
	f.reads = 0;
	f.values[3]++;
	assert(SAMPLE() == -5 && f.reads == 4 && !sample.boot && !sample.counter);
	f.reads = 0;
	f.values[3]--;
	f.values[2] = 0;
	assert(!SAMPLE() && !sample.counter);
	f.reads = 0;
	f.values[0] = 0;
	assert(SAMPLE() == -5 && f.reads == 1);
#undef SAMPLE
}

int main(void)
{
	test_mp0();
	test_display();
	struct rp_result r; char err[128];
	int n = (int)(sizeof(krackan) / sizeof(krackan[0]));

	// 1. Krackan-like table, discovery version 4 with 32-bit bases
	size_t sz = build(krackan, n, 4, 0);
	assert(rp_parse_discovery(bin, sizeof(bin), &r, err, sizeof(err)) == 0);
	assert(r.count == n && r.num_dies == 1 && r.bin_size == sz);
	assert(rp_version(&r, 11) == RP_IP_VERSION(11, 5, 2));
	assert(rp_version(&r, 12) == RP_IP_VERSION(4, 0, 5));  // VCN: en/decode bits gone
	assert(rp_version(&r, 271) == RP_IP_VERSION(3, 5, 0));
	assert(!r.block[0].base2 && r.block[1].base2==0x2002);
	assert(r.block[0].base0 == 0x1000 && r.block[11].variant == 1 && r.block[11].subrev == 2);
	seen[0] = 0;
	int fw = rp_firmware(&r, collect, NULL);
	printf("firmware (%d): %s\n", fw, seen);
	const char *want[] = { "GC:gc_11_5_2_pfp", "GC:gc_11_5_2_me ", "GC:gc_11_5_2_mec ", "GC:gc_11_5_2_rlc", "GC:gc_11_5_2_imu",
	                       "GC:gc_11_5_2_mes_2", "GC:gc_11_5_2_mes1", "PSP:psp_14_0_4_toc", "PSP:psp_14_0_4_ta",
	                       "SDMA:sdma_6_1_2", "VCN:vcn_4_0_5", "VPE:vpe_6_1_3", "DCN:dcn_3_5_dmcub" };
	for (unsigned i = 0; i < sizeof(want) / sizeof(want[0]); i++) { if (!strstr(seen, want[i])) printf("missing %s\n", want[i]); assert(strstr(seen, want[i])); }
	assert(fw == 13);  // no SMU file: APUs get their SMU firmware from the system BIOS
	assert(!strstr(seen, "SMU:"));

	// 1b. Strix Point: the twelve files fetch_firmware.py strix pins, plus DMCUB
	{
		int ns = (int)(sizeof(strix) / sizeof(strix[0]));
		build(strix, ns, 4, 0);
		assert(rp_parse_discovery(bin, sizeof(bin), &r, err, sizeof(err)) == 0 && r.count == ns);
		assert(rp_version(&r, 11) == RP_IP_VERSION(11, 5, 0));
		seen[0] = 0;
		int fws = rp_firmware(&r, collect, NULL);
		printf("firmware strix (%d): %s\n", fws, seen);
		const char *ws[] = { "GC:gc_11_5_0_pfp", "GC:gc_11_5_0_me ", "GC:gc_11_5_0_mec ", "GC:gc_11_5_0_rlc",
		                     "GC:gc_11_5_0_imu", "GC:gc_11_5_0_mes_2", "GC:gc_11_5_0_mes1", "PSP:psp_14_0_0_toc",
		                     "PSP:psp_14_0_0_ta", "SDMA:sdma_6_1_0", "VCN:vcn_4_0_5", "VPE:vpe_6_1_0", "DCN:dcn_3_5_dmcub" };
		for (unsigned i = 0; i < sizeof(ws) / sizeof(ws[0]); i++) { if (!strstr(seen, ws[i])) printf("missing %s\n", ws[i]); assert(strstr(seen, ws[i])); }
		assert(fws == 13 && !strstr(seen, "SMU:"));
	}

	// 2. version 3 and 64-bit bases (version 4 flag): base truncated to 30 bits like amdgpu
	build(krackan, n, 4, 1);
	assert(rp_parse_discovery(bin, sizeof(bin), &r, err, sizeof(err)) == 0 && r.count == n && r.block[1].base0 == 0x2000 && r.block[1].base2 == 0x2002);
	build(krackan, n, 2, 0);  // pre-v3: no variant/subrev, nibble is harvest
	assert(rp_parse_discovery(bin, sizeof(bin), &r, err, sizeof(err)) == 0 && r.block[11].variant == 0 && r.block[11].harvest == 2);

	// 3. broken tables fail with a reason, never read past the buffer (run.sh builds with ASan)
	build(krackan, n, 4, 0); bin[0] ^= 1;
	assert(rp_parse_discovery(bin, sizeof(bin), &r, err, sizeof(err)) == -2);
	sz = build(krackan, n, 4, 0); bin[sz - 2] ^= 0x55;
	assert(rp_parse_discovery(bin, sizeof(bin), &r, err, sizeof(err)) == -22); printf("checksum: %s\n", err);
	sz = build(krackan, n, 4, 0);
	{   // claim more IPs than there are: the walk must stop at binary_size; fix both checksums so only bounds catch it
		size_t ih = 0x60, die = ih + 0x50; w16(die + 2, 200);
		w16(14, sum(ih, (size_t)bin[ih + 6] | bin[ih + 7] << 8)); w16(8, sum(10, sz - 10));
		uint8_t *copy = malloc(sz); memcpy(copy, bin, sz);
		assert(rp_parse_discovery(copy, sz, &r, err, sizeof(err)) == -22); printf("truncated: %s\n", err);
		free(copy);
	}
	build(krackan, n, 4, 0); w16(10, 0xffff); w16(8, sum(10, sizeof(bin) - 10));  // binary_size beyond the buffer
	assert(rp_parse_discovery(bin, 512, &r, err, sizeof(err)) == -22);

	// 4. reading through the register mock: MM_INDEX path, aperture path, MM_INDEX forbidden, all-ones BAR
	sz = build(krackan, n, 4, 0);
	memsize_mb = 2048;
	table_pos = ((uint64_t)memsize_mb << 20) - RP_DISCOVERY_TMR_OFFSET;
	uint8_t got[RP_DISCOVERY_TMR_SIZE]; uint32_t mb, msg;
	struct rp_mmio m = { NULL, mrd, mwr, aper, msleep, 1 };
	c2p = 0x80000000u; ready_after = 3; idx = 0x1234; idxhi = 0;
#ifdef RADEON_P0_APERTURE_ONLY
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -1);
	assert(mb == 2048 && slept == 3 && !writes);
#else
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == RP_SRC_MM_INDEX);
	assert(mb == 2048 && slept == 3 && !memcmp(got, bin, sizeof(got)) && idx == 0x1234 && idxhi == 0);  // window restored
#endif
	assert(idx == 0x1234);
	memset(got, 0, sizeof(got)); aperture_bytes = (uint64_t)memsize_mb << 20; writes = 0;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == RP_SRC_APERTURE && !writes && !memcmp(got, bin, sizeof(got)));
	// 7900 XTX sized VRAM, small BAR0. The 64-bit position must not wrap.
	memsize_mb = 24576; aperture_bytes = 256ull << 20; m.allow_index = 0; writes = 0;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -1 && !writes); printf("read-only: %s\n", err);
	assert(last_pos == (24ull << 30) - 65536 && mb == 24576);
	// Exercise the high address bits with a fake index window only.
	table_pos = last_pos; idxhi = 7; m.allow_index = 1; attempts = 0;
	memset(got, 0, sizeof(got));
#ifdef RADEON_P0_APERTURE_ONLY
	// Even a caller supplying both permission and a writer cannot select MM_INDEX.
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -1);
	assert(attempts == 1 && !writes && idx == 0x1234 && idxhi == 7);
	assert(strstr(err, "aperture-only"));
#else
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == RP_SRC_MM_INDEX);
	assert(attempts == 1 && writes && idx == 0x1234 && idxhi == 7 && !memcmp(got, bin, sizeof(got)));
	assert(!rp_parse_discovery(got, sizeof(got), &r, err, sizeof(err)) && r.count == n);
#endif
	writes = attempts = 0;
	const size_t invalid[] = {0, 3, sizeof(got) + 4};
	for (unsigned i = 0; i < sizeof(invalid)/sizeof(invalid[0]); i++)
		assert(rp_read_discovery(&m, got, invalid[i], &mb, &msg, err, sizeof(err)) == -22);
	assert(!attempts && !writes);
	m.wr = NULL;
#ifdef RADEON_P0_APERTURE_ONLY
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -1 && !writes);
#else
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -22 && !writes);
#endif
	m.wr = mwr;
	// Synthetic UMA case. A zero memory-size register must not select a BAR offset.
	memsize_mb = 0; attempts = 0;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -19 && !attempts && !writes);
	memsize_mb = 256; table_pos = aperture_bytes - RP_DISCOVERY_TMR_OFFSET;
	m.allow_index = 1; c2p = 0; slept = 0;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -110);
	assert(!attempts && !writes && slept == 1000 && mb == 256 && !msg);
	c2p = ~0u; slept = 0;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -5 && !attempts && !writes && !slept);
	c2p = 0x80000000u; ready_after = 999;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == RP_SRC_APERTURE);
	assert(slept == 999 && attempts == 1 && !writes && !memcmp(got, bin, sizeof(got)));
	assert(!rp_parse_discovery(got, sizeof(got), &r, err, sizeof(err)) && r.count == n);
	memsize_mb = ~0u; slept = 0;
	assert(rp_read_discovery(&m, got, sizeof(got), &mb, &msg, err, sizeof(err)) == -5 && slept == 0);

	// 5. VFCT with two images; the second matches 0000:c4:00.0 1002:1114
	static uint8_t v[0x200]; memset(v, 0, sizeof(v));
	memcpy(v, "VFCT", 4); v[4] = sizeof(v) & 0xff; v[5] = sizeof(v) >> 8; v[0x34] = 0x4c;
	size_t o = 0x4c;
	uint32_t hdr1[] = { 3, 0, 0, 0x73ff1002, 0, 0, 0x10 };   // bus 3 dev 0 fn 0, 1002:73ff, rev, length 16
	memcpy(v + o, hdr1, 0x1c); o += 0x1c + 0x10;
	uint32_t hdr2[] = { 0xc4, 0, 0, 0x11141002, 0, 0, 0x80 };
	memcpy(v + o, hdr2, 0x1c); o += 0x1c;
	uint8_t *img2 = v + o; img2[0] = 0x55; img2[1] = 0xaa; img2[0x48] = 0x40; memcpy(img2 + 0x44, "ATOM", 4);
	v[4] = (o + 0x80) & 0xff; v[5] = (o + 0x80) >> 8;  // table ends after the second image
	const uint8_t *img; uint32_t il;
	assert(rp_vfct_find(v, sizeof(v), 0xc4, 0, 0, 0x1002, 0x1114, &img, &il) == 0 && img == img2 && il == 0x80);
	assert(rp_atom_valid(img, il));
	assert(rp_vfct_find(v, sizeof(v), 0xc5, 0, 0, 0x1002, 0x1114, &img, &il) == -2);
	assert(rp_vfct_find(v, o + 0x40, 0xc4, 0, 0, 0x1002, 0x1114, &img, &il) == -22);  // image cut off
	// Separate desktop display functions in one VFCT. Never select by vendor alone.
	hdr1[3] = 0x744c1002; hdr2[0] = 117; hdr2[3] = 0x13c01002;
	memcpy(v + 0x4c, hdr1, sizeof(hdr1));
	memcpy(v + o - sizeof(hdr2), hdr2, sizeof(hdr2));
	assert(rp_vfct_find(v, sizeof(v), 3, 0, 0, 0x1002, 0x744c, &img, &il) == 0 && img == v + 0x68 && il == 16);
	assert(rp_vfct_find(v, sizeof(v), 117, 0, 0, 0x1002, 0x13c0, &img, &il) == 0 && img == img2 && il == 128);
	assert(rp_vfct_find(v, sizeof(v), 3, 0, 0, 0x1002, 0x13c0, &img, &il) == -2);
	img2[0x45] = 'X'; assert(!rp_atom_valid(img2, 0x80));
	assert(rp_fnv1a((const uint8_t *)"a", 1) == 0xe40c292c);

	printf("ok\n");
	return 0;
}
