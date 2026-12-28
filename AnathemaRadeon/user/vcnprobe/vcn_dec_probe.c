/* vcn_dec_probe.c — VCN 4.0.5 (Strix Point / Radeon 880M) unified-queue live probe.
 * Uses exact Mesa ac_vcn.h / amdgpu_vcn.h unified-queue IB layout:
 *   Test 1: ENGINE_TYPE_COMMON (0x1) + OP_WRITEMEMORY (0x33000001) -> writes 0xCAFEBABE to fb BO
 *   Test 2: ENGINE_TYPE_DECODE (0x3) + rvcn_decode_buffer -> H.264 1080p CREATE msg
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vcn_v4_0_5_dec.h"

/* Exact constants from Mesa ac_vcn.h / amdgpu vcn_v4_0.c */
#define RADEON_VCN_ENGINE_INFO              0x30000001u
#define RADEON_VCN_ENGINE_INFO_SIZE         0x00000010u
#define RADEON_VCN_ENGINE_TYPE_COMMON       0x00000001u
#define RADEON_VCN_ENGINE_TYPE_ENCODE       0x00000002u
#define RADEON_VCN_ENGINE_TYPE_DECODE       0x00000003u
#define RADEON_VCN_IB_COMMON_OP_WRITEMEMORY 0x33000001u
#define RDECODE_IB_PARAM_DECODE_BUFFER      0x00000001u
#define VCN_MAGIC_COOKIE                    0xCAFEBABEu

static uint32_t build_common_writemem_ib(uint32_t *ib, uint64_t dst_va, uint32_t val)
{
	/* Package header (16B): size, ENGINE_INFO, COMMON, total_size_of_packages */
	/* OP_WRITEMEMORY (20B): size=20, type=0x33000001, addr_lo, addr_hi, data */
	ib[0] = RADEON_VCN_ENGINE_INFO_SIZE;
	ib[1] = RADEON_VCN_ENGINE_INFO;
	ib[2] = RADEON_VCN_ENGINE_TYPE_COMMON;
	ib[3] = 20u;
	ib[4] = 20u;
	ib[5] = RADEON_VCN_IB_COMMON_OP_WRITEMEMORY;
	ib[6] = (uint32_t)(dst_va & 0xffffffffu);
	ib[7] = (uint32_t)(dst_va >> 32);
	ib[8] = val;
	return 9u;
}

static uint32_t build_vcn4_decode_ib(uint32_t *ib, uint64_t msg_va)
{
	/* Package header (16B) + rvcn_cmn_engine_ib_package (8B) + amdgpu_vcn_decode_buffer (33 dwords = 132B) */
	memset(ib, 0, (4 + 2 + 33) * 4);
	uint32_t pkg_bytes = (2 + 33) * 4u; /* 140 bytes */
	ib[0] = RADEON_VCN_ENGINE_INFO_SIZE;
	ib[1] = RADEON_VCN_ENGINE_INFO;
	ib[2] = RADEON_VCN_ENGINE_TYPE_DECODE;
	ib[3] = pkg_bytes;
	ib[4] = pkg_bytes;
	ib[5] = RDECODE_IB_PARAM_DECODE_BUFFER;
	/* struct amdgpu_vcn_decode_buffer: valid_buf_flag, msg_hi, msg_lo, ... */
	ib[6] = 0x1u; /* msg buffer valid */
	ib[7] = (uint32_t)(msg_va >> 32);
	ib[8] = (uint32_t)(msg_va & 0xffffffffu);
	return 4u + 2u + 33u; /* 39 dwords */
}

#ifdef __APPLE__
#include <errno.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include "andrm.h"
#include "amdgpu_drm.h"

#ifndef DRM_IOCTL_BASE
#define DRM_IOCTL_BASE 'd'
#endif
#ifndef DRM_IOW
#define DRM_IOW(nr, type)  _IOW(DRM_IOCTL_BASE, nr, type)
#endif
#ifndef DRM_IOWR
#define DRM_IOWR(nr, type) _IOWR(DRM_IOCTL_BASE, nr, type)
#endif
#ifndef DRM_COMMAND_BASE
#define DRM_COMMAND_BASE 0x40
#endif
#ifndef DRM_IOCTL_AMDGPU_GEM_CREATE
#define DRM_IOCTL_AMDGPU_GEM_CREATE DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_CREATE, union drm_amdgpu_gem_create)
#define DRM_IOCTL_AMDGPU_GEM_MMAP   DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_MMAP, union drm_amdgpu_gem_mmap)
#define DRM_IOCTL_AMDGPU_CTX        DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_CTX, union drm_amdgpu_ctx)
#define DRM_IOCTL_AMDGPU_BO_LIST    DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_BO_LIST, union drm_amdgpu_bo_list)
#define DRM_IOCTL_AMDGPU_CS         DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_CS, union drm_amdgpu_cs)
#define DRM_IOCTL_AMDGPU_INFO       DRM_IOW(DRM_COMMAND_BASE + DRM_AMDGPU_INFO, struct drm_amdgpu_info)
#define DRM_IOCTL_AMDGPU_WAIT_CS    DRM_IOWR(DRM_COMMAND_BASE + DRM_AMDGPU_WAIT_CS, union drm_amdgpu_wait_cs)
#define DRM_IOCTL_AMDGPU_GEM_VA     DRM_IOW(DRM_COMMAND_BASE + DRM_AMDGPU_GEM_VA, struct drm_amdgpu_gem_va)
#define DRM_IOCTL_GEM_CLOSE         DRM_IOW(0x09, struct drm_gem_close)
#endif
#ifndef AMDGPU_HW_IP_VCN_UNIFIED
#define AMDGPU_HW_IP_VCN_UNIFIED AMDGPU_HW_IP_VCN_ENC
#endif

struct vcn_bo { uint32_t handle; uint64_t size, va; void *cpu; };

static int bo_alloc_map(int fd, uint64_t size, uint64_t va, struct vcn_bo *bo)
{
	memset(bo, 0, sizeof *bo);
	union drm_amdgpu_gem_create gc = {0};
	gc.in.bo_size = size;
	gc.in.alignment = 4096;
	gc.in.domains = AMDGPU_GEM_DOMAIN_GTT;
	gc.in.domain_flags = AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED | AMDGPU_GEM_CREATE_CPU_GTT_USWC;
	if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_GEM_CREATE, &gc) != 0) return -1;
	bo->handle = gc.out.handle; bo->size = size; bo->va = va;
	union drm_amdgpu_gem_mmap gm = {0};
	gm.in.handle = bo->handle;
	if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_GEM_MMAP, &gm) != 0) return -1;
	bo->cpu = andrm_mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)gm.out.addr_ptr);
	if (bo->cpu == MAP_FAILED) { bo->cpu = NULL; return -1; }
	memset(bo->cpu, 0, (size_t)size);
	struct drm_amdgpu_gem_va gv = {0};
	gv.handle = bo->handle;
	gv.operation = AMDGPU_VA_OP_MAP;
	gv.flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE;
	gv.va_address = va;
	gv.map_size = size;
	if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_GEM_VA, &gv) != 0) return -1;
	return 0;
}

static void bo_free(int fd, struct vcn_bo *bo)
{
	if (bo->va && bo->handle) {
		struct drm_amdgpu_gem_va gv = {0};
		gv.handle = bo->handle; gv.operation = AMDGPU_VA_OP_UNMAP;
		gv.va_address = bo->va; gv.map_size = bo->size;
		(void)andrm_ioctl(fd, DRM_IOCTL_AMDGPU_GEM_VA, &gv);
	}
	if (bo->cpu) andrm_munmap(bo->cpu, (size_t)bo->size);
	if (bo->handle) {
		struct drm_gem_close cl = {0}; cl.handle = bo->handle;
		(void)andrm_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &cl);
	}
	memset(bo, 0, sizeof *bo);
}

static int submit_and_wait(int fd, uint32_t ctx_id, uint32_t bo_list, uint64_t ib_va, uint32_t dw, const char *label)
{
	struct drm_amdgpu_cs_chunk_ib ib_info = {0};
	ib_info.va_start = ib_va;
	ib_info.ib_bytes = dw * 4u;
	ib_info.ip_type = AMDGPU_HW_IP_VCN_UNIFIED;
	struct drm_amdgpu_cs_chunk chunk = {0};
	chunk.chunk_id = AMDGPU_CHUNK_ID_IB;
	chunk.length_dw = sizeof(ib_info) / 4u;
	chunk.chunk_data = (uint64_t)(uintptr_t)&ib_info;
	uint64_t cptrs[1] = { (uint64_t)(uintptr_t)&chunk };
	union drm_amdgpu_cs cs = {0};
	cs.in.ctx_id = ctx_id;
	cs.in.bo_list_handle = bo_list;
	cs.in.num_chunks = 1;
	cs.in.chunks = (uint64_t)(uintptr_t)cptrs;
	if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_CS, &cs) != 0) {
		fprintf(stderr, "%s CS failed: %s\n", label, strerror(errno));
		return -1;
	}
	uint64_t seq = cs.out.handle;
	printf("%s submitted: seq=%llu (%u dwords)\n", label, (unsigned long long)seq, dw);
	for (int t = 0; t < 12; t++) {
		union drm_amdgpu_wait_cs wc = {0};
		wc.in.handle = seq; wc.in.timeout = 2000000000ull;
		wc.in.ip_type = AMDGPU_HW_IP_VCN_UNIFIED; wc.in.ctx_id = ctx_id;
		if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_WAIT_CS, &wc) != 0) {
			if (errno == ETIMEDOUT) continue;
			fprintf(stderr, "%s WAIT_CS failed: %s\n", label, strerror(errno));
			return -1;
		}
		if (wc.out.status == 0) { printf("%s WAIT_CS: COMPLETE\n", label); return 0; }
	}
	fprintf(stderr, "%s WAIT_CS: timed out\n", label);
	return -1;
}
#endif

int main(int argc, char **argv)
{
	if (argc > 1 && strcmp(argv[1], "--dry-run") == 0) {
		uint32_t ib[64];
		uint32_t n1 = build_common_writemem_ib(ib, 0x100300000ull, VCN_MAGIC_COOKIE);
		uint32_t n2 = build_vcn4_decode_ib(ib, 0x100100000ull);
		printf("COMMON WRITEMEM IB: %u dwords, DECODE(0x3) IB: %u dwords\n", n1, n2);
		return 0;
	}
#ifdef __APPLE__
	int fd = andrm_open();
	if (fd < 0) { perror("andrm_open"); return 1; }
	struct anradeon_info info = {0};
	andrm_info(fd, &info);
	printf("AnathemaRadeon ABI %u: PCI %04x:%04x\n", info.abi, info.vendor, info.device);
	/* every register and packet below is VCN 4.0.5's on this one chip; another video engine would get wrong commands */
	if (info.vendor != 0x1002 || info.device != 0x150e) { printf("only for 1002:150e (Radeon 880M), nothing sent\n"); return 2; }
	struct drm_amdgpu_info_hw_ip hip = {0};
	struct drm_amdgpu_info q = {0};
	q.return_pointer = (uint64_t)(uintptr_t)&hip;
	q.return_size = sizeof hip;
	q.query = AMDGPU_INFO_HW_IP_INFO;
	q.query_hw_ip.type = AMDGPU_HW_IP_VCN_UNIFIED;
	andrm_ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &q);
	printf("VCN_UNIFIED: hw_ip=%u.%u rings=0x%x align=%u/%u\n",
	       hip.hw_ip_version_major, hip.hw_ip_version_minor, hip.available_rings,
	       hip.ib_start_alignment, hip.ib_size_alignment);
	if (!hip.available_rings) return 1;
	union drm_amdgpu_ctx ctx = {0};
	ctx.in.op = AMDGPU_CTX_OP_ALLOC_CTX;
	if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_CTX, &ctx) != 0) { perror("CTX_ALLOC"); return 1; }
	uint32_t ctx_id = ctx.out.alloc.ctx_id;

	struct vcn_bo bo_msg = {0}, bo_ctx = {0}, bo_fb = {0}, bo_ib = {0};
	if (bo_alloc_map(fd, 4096, 0x100100000ull, &bo_msg) != 0 ||
	    bo_alloc_map(fd, 65536, 0x100200000ull, &bo_ctx) != 0 ||
	    bo_alloc_map(fd, 4096, 0x100300000ull, &bo_fb) != 0 ||
	    bo_alloc_map(fd, 4096, 0x100400000ull, &bo_ib) != 0) return 1;

	struct drm_amdgpu_bo_list_entry ent[4] = {
		{ bo_msg.handle, 0 }, { bo_ctx.handle, 0 }, { bo_fb.handle, 0 }, { bo_ib.handle, 0 }
	};
	union drm_amdgpu_bo_list bl = {0};
	bl.in.operation = AMDGPU_BO_LIST_OP_CREATE;
	bl.in.bo_number = 4;
	bl.in.bo_info_size = sizeof ent[0];
	bl.in.bo_info_ptr = (uint64_t)(uintptr_t)ent;
	if (andrm_ioctl(fd, DRM_IOCTL_AMDGPU_BO_LIST, &bl) != 0) { perror("BO_LIST"); return 1; }
	uint32_t bo_list = bl.out.list_handle;

	/* Test 1: COMMON WRITEMEMORY (writes 0xCAFEBABE into bo_fb[0]) */
	uint32_t n1 = build_common_writemem_ib((uint32_t *)bo_ib.cpu, bo_fb.va, VCN_MAGIC_COOKIE);
	int r1 = submit_and_wait(fd, ctx_id, bo_list, bo_ib.va, n1, "TEST1 COMMON WRITEMEM");
	volatile uint32_t *fb = (volatile uint32_t *)bo_fb.cpu;
	printf("TEST1 fb[0]=0x%08x (want 0x%08x) -> %s\n", fb[0], VCN_MAGIC_COOKIE,
	       (r1 == 0 && fb[0] == VCN_MAGIC_COOKIE) ? "PASS" : "FAIL");

	/* Test 2: DECODE (0x3) H.264 1080p CREATE */
	memset(bo_msg.cpu, 0, 4096);
	memset(bo_fb.cpu, 0, 4096);
	vcn45_dec_build_create_msg((uint8_t *)bo_msg.cpu, 4096, 1u, VCN45_DEC_CODEC_H264_PERF, 1920u, 1080u);
	uint32_t n2 = build_vcn4_decode_ib((uint32_t *)bo_ib.cpu, bo_msg.va);
	int r2 = submit_and_wait(fd, ctx_id, bo_list, bo_ib.va, n2, "TEST2 DECODE CREATE");
	printf("TEST2 fb[0..3]=0x%08x 0x%08x 0x%08x 0x%08x -> %s\n",
	       fb[0], fb[1], fb[2], fb[3], r2 == 0 ? "PASS" : "FAIL");

	memset(&bl, 0, sizeof bl);
	bl.in.operation = AMDGPU_BO_LIST_OP_DESTROY; bl.in.list_handle = bo_list;
	(void)andrm_ioctl(fd, DRM_IOCTL_AMDGPU_BO_LIST, &bl);
	bo_free(fd, &bo_ib); bo_free(fd, &bo_fb); bo_free(fd, &bo_ctx); bo_free(fd, &bo_msg);
	memset(&ctx, 0, sizeof ctx); ctx.in.op = AMDGPU_CTX_OP_FREE_CTX; ctx.in.ctx_id = ctx_id;
	(void)andrm_ioctl(fd, DRM_IOCTL_AMDGPU_CTX, &ctx);
	andrm_close(fd);
	return (r1 == 0 && fb[0] == VCN_MAGIC_COOKIE) ? 0 : 1;
#else
	printf("non-macOS host OK\n");
	return 0;
#endif
}
