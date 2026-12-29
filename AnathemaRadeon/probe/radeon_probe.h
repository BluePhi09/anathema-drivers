// SPDX-License-Identifier: MIT
// Read-only parsing for AnathemaRadeonP0: AMD's IP discovery binary, the ACPI VFCT table and the firmware names
// amdgpu would request. No hardware access in here, so the same file runs in the kext and in host-tests/.
// The checks follow drm-kmod's amdgpu_discovery.c (amdgpu_discovery_init, amdgpu_discovery_reg_base_init),
// amdgpu_ucode.c (amdgpu_ucode_ip_version_decode) and amdgpu_bios.c (amdgpu_acpi_vfct_bios, check_atom_bios).
#ifndef RADEON_PROBE_H
#define RADEON_PROBE_H
#include <stddef.h>
#include <stdint.h>

#define RP_DISCOVERY_TMR_SIZE   (10 << 10)  // amdgpu_discovery.h: bytes amdgpu reads
#define RP_DISCOVERY_TMR_OFFSET (64 << 10)  // the table sits this far below the end of VRAM
// dword register indices in the MMIO BAR, amdgpu_discovery.c
#define RP_mmMM_INDEX            0x0
#define RP_mmMM_DATA             0x1
#define RP_mmMM_INDEX_HI         0x6
#define RP_mmRCC_CONFIG_MEMSIZE  0xde3
#define RP_mmMP0_SMN_C2PMSG_33   0x16061
#define RP_mmIP_DISCOVERY_VERSION 0x16A00

#define RP_MAX_BLOCKS 96
#define RP_IP_VERSION(maj, min, rev) (((maj) << 16) | ((min) << 8) | (rev))

struct rp_block {
	uint16_t hw_id;
	uint8_t die, instance, major, minor, revision, variant, subrev, harvest, num_base;
	uint32_t base0;   // first register base (dwords)
	uint32_t base2;   // display segment when at least three bases are present
};

struct rp_result {
	uint16_t bin_major, bin_minor, bin_size, ip_version, num_dies;
	int count;
	struct rp_block block[RP_MAX_BLOCKS];
};

// 0 or a negative errno-style code; err gets a one-line reason
int rp_parse_discovery(const uint8_t *bin, size_t len, struct rp_result *out, char *err, size_t errlen);
const char *rp_hw_name(unsigned hw_id);
// version of the first instance of hw_id, -1 if absent; VCN's revision drops the en/decode bits [7:6] as amdgpu does
int rp_version(const struct rp_result *r, unsigned hw_id);
// amdgpu's ucode prefix ("gc_11_5_2"); 0 if the block is absent or uses a legacy chip name (asic_type, not derived here)
int rp_ucode_prefix(const struct rp_result *r, unsigned hw_id, char *buf, size_t len);
// calls fn for each firmware file (without "amdgpu/" and ".bin") amdgpu lists for this ASIC; returns the count
typedef void (*rp_fw_fn)(void *ctx, const char *block, const char *file);
int rp_firmware(const struct rp_result *r, rp_fw_fn fn, void *ctx);
// ACPI VFCT: finds the image for bus/dev/fn/vendor/device; 0 and *img/*imglen, or a negative code
int rp_vfct_find(const uint8_t *tbl, size_t len, unsigned bus, unsigned dev, unsigned fn, unsigned vendor, unsigned device,
                 const uint8_t **img, uint32_t *imglen);
// register access for rp_read_discovery; rd/wr take dword indices, out-of-range reads return ~0
struct rp_mmio {
	void *ctx;
	uint32_t (*rd)(void *ctx, uint32_t reg);
	void (*wr)(void *ctx, uint32_t reg, uint32_t v);         // only used with allow_index
	int (*aper)(void *ctx, uint64_t pos, uint8_t *buf, size_t len); // read-only VRAM aperture (BAR0), 0 = done
	void (*sleep_ms)(void *ctx, unsigned ms);
	int allow_index;                                           // MM_INDEX/MM_DATA window, as amdgpu reads VRAM
};
// Optional, read-only 1002:744c snapshot after successful BAR0 discovery.
struct rp_display { uint32_t timing, blank, enabled, sense, delayed; };
// Raw words and masks from one pass. Preserve the original five-word caller ABI.
struct rp_dcn_snapshot {
	struct rp_display masks;
	uint32_t otg[4], hubp[4], hpd_status[5], hpd_control[5];
};
int rp_xtx_snapshot(const struct rp_mmio *m, uint32_t dwords, unsigned vendor, unsigned device,
                    const struct rp_result *r, struct rp_dcn_snapshot *out);
int rp_xtx_display(const struct rp_mmio *m, uint32_t dwords, unsigned vendor, unsigned device,
                   const struct rp_result *r, struct rp_display *out);

// A nonzero MP0 counter does not establish progress.
struct rp_mp0 { uint32_t boot, counter; };
int rp_xtx_mp0(const struct rp_mmio *m, uint32_t dwords, unsigned vendor, unsigned device,
               const struct rp_result *r, struct rp_mp0 *out);
enum { RP_SRC_NONE, RP_SRC_APERTURE, RP_SRC_MM_INDEX };
// amdgpu_discovery_read_binary_from_mem: waits for C2PMSG_33 bit 31, VRAM size from RCC_CONFIG_MEMSIZE, table 64 KiB below
// its end. Returns RP_SRC_* (>0) or a negative code; *vram_mb gets the size.
int rp_read_discovery(const struct rp_mmio *m, uint8_t *buf, size_t len, uint32_t *vram_mb, uint32_t *c2pmsg33,
                      char *err, size_t errlen);
int rp_atom_valid(const uint8_t *bios, size_t len);
uint32_t rp_fnv1a(const uint8_t *p, size_t len);
#endif
