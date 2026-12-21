#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "vcn_v4_0_5_dec.h"

static void test_baseline_write_mem(void)
{
	uint32_t ib[16] = { 0 };
	uint32_t dw = vcn45_write_memory_ib(ib, 0x0000000212340000ULL, 0xdeadbeefu);
	assert(dw == VCN45_WRITE_MEMORY_DW);
	assert(ib[0] == VCN45_ENGINE_INFO_SIZE && ib[1] == VCN45_ENGINE_INFO && ib[2] == VCN45_ENGINE_TYPE_COMMON);
	assert(ib[5] == VCN45_OP_WRITEMEMORY && ib[6] == 0x12340000u && ib[7] == 2u && ib[8] == 0xdeadbeefu);
}

static void test_create_destroy_msgs(void)
{
	uint8_t buf[128];
	uint32_t n = vcn45_dec_build_create_msg(buf, sizeof buf, 0x42u, VCN45_DEC_CODEC_HEVC, 3840, 2160);
	assert(n == 56);
	struct vcn45_dec_msg_hdr h;
	struct vcn45_dec_msg_index idx;
	struct vcn45_dec_msg_create c;
	memcpy(&h, buf, sizeof h);
	memcpy(&idx, buf + sizeof h, sizeof idx);
	memcpy(&c, buf + sizeof h + sizeof idx, sizeof c);
	assert(h.header_size == 40 && h.total_size == 56 && h.num_buffers == 1);
	assert(h.msg_type == VCN45_DEC_MSG_CREATE && h.stream_handle == 0x42u);
	assert(idx.message_id == VCN45_DEC_IDX_CREATE && idx.offset == 40 && idx.size == 16);
	assert(c.stream_type == VCN45_DEC_CODEC_HEVC && c.width_in_samples == 3840 && c.height_in_samples == 2160);

	/* overflow / zero-dimension guards */
	assert(vcn45_dec_build_create_msg(buf, 10, 1, VCN45_DEC_CODEC_H264_PERF, 1920, 1080) == 0);
	assert(vcn45_dec_build_create_msg(buf, sizeof buf, 1, VCN45_DEC_CODEC_AV1, 0, 1080) == 0);

	n = vcn45_dec_build_destroy_msg(buf, sizeof buf, 0x42u, 7);
	assert(n == 40);
	memcpy(&h, buf, sizeof h);
	memcpy(&idx, buf + sizeof h, sizeof idx);
	assert(h.msg_type == VCN45_DEC_MSG_DESTROY && h.status_report_feedback_number == 7);
	assert(idx.message_id == VCN45_DEC_IDX_DESTROY && idx.size == 0);
	assert(vcn45_dec_build_destroy_msg(buf, 39, 0x42u, 7) == 0);
}

static void test_decode_ib_and_ring_job(void)
{
	uint32_t ib[64] = { 0 };
	struct vcn45_dec_ib_params p = {
		.msg_va = 0x0000000100100000ULL,
		.msg_type = VCN45_DEC_MSG_DECODE,
		.ctx_va = 0x0000000100200000ULL,
		.ctx_size = 64 * 1024,
		.dpb_va = 0x0000000100300000ULL,
		.bs_va  = 0x0000000100400000ULL,
		.bs_size = 128 * 1024,
		.dt_va  = 0x0000000100500000ULL,
		.fb_va  = 0x0000000100600000ULL,
		.fb_size = 4096,
	};
	uint32_t dw = vcn45_dec_build_ib(ib, 64, &p);
	/* 4 (engine info) + 6 * 3 (buffers) + 1 (END) = 23 dwords */
	assert(dw == 23);
	assert(ib[0] == VCN45_ENGINE_INFO_SIZE && ib[1] == VCN45_ENGINE_INFO && ib[2] == VCN45_ENGINE_TYPE_DECODE);
	assert(ib[3] == (23u - 3u) * 4u);
	assert(ib[4] == 0x00100000u && ib[5] == 1u && ib[6] == VCN45_DEC_CMD_MSG_BUFFER);
	assert(ib[7] == 0x00200000u && ib[8] == 1u && ib[9] == VCN45_DEC_CMD_SESSION_CONTEXT);
	assert(ib[10] == 0x00300000u && ib[11] == 1u && ib[12] == VCN45_DEC_CMD_DPB_BUFFER);
	assert(ib[13] == 0x00400000u && ib[14] == 1u && ib[15] == VCN45_DEC_CMD_BITSTREAM_BUFFER);
	assert(ib[16] == 0x00500000u && ib[17] == 1u && ib[18] == VCN45_DEC_CMD_DECODING_TARGET);
	assert(ib[19] == 0x00600000u && ib[20] == 1u && ib[21] == VCN45_DEC_CMD_FEEDBACK_BUFFER);
	assert(ib[22] == VCN45_DEC_CMD_END);

	/* overflow / null guards */
	assert(vcn45_dec_build_ib(ib, 10, &p) == 0);
	assert(vcn45_dec_build_ib(ib, 22, &p) == 0);
	p.msg_va = 0;
	assert(vcn45_dec_build_ib(ib, 64, &p) == 0);

	/* wrap in 64-dword aligned unified ring job */
	uint32_t ring[64] = { 0 };
	uint64_t ib_va = 0x0000000200001000ULL;
	uint32_t rdw = vcn45_job(ring, 1, &ib_va, &dw, 1, 0x0000000200002000ULL, 0x99u);
	assert(rdw == 64 && (rdw % VCN45_RING_ALIGN_DW) == 0);
	assert(ring[0] == VCN45_CMD_IB && ring[1] == 1 && ring[2] == 0x00001000u && ring[3] == 2u && ring[4] == 23u);
	assert(ring[5] == VCN45_CMD_FENCE && ring[6] == 0x00002000u && ring[7] == 2u && ring[8] == 0x99u);
	assert(ring[9] == VCN45_CMD_END && ring[10] == VCN45_CMD_NOP && ring[63] == VCN45_CMD_NOP);
}

int main(void)
{
	test_baseline_write_mem();
	test_create_destroy_msgs();
	test_decode_ib_and_ring_job();
	puts("vcn_v4_0_5_dec: ok");
	return 0;
}
