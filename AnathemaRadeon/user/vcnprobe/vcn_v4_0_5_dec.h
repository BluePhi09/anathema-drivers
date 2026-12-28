/*
 * Copyright 2023 Advanced Micro Devices, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE COPYRIGHT HOLDER(S) OR AUTHOR(S) BE LIABLE FOR ANY CLAIM, DAMAGES OR
 * OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE,
 * ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
 * OTHER DEALINGS IN THE SOFTWARE.
 *
 */
/* VCN 4.0.5 (Strix Point / Radeon 880M) unified-queue decode command builder.
 * Pure C99, freestanding, no allocation; extends vcn_v4_0_5.h without duplicating it.
 * Packet framing follows Mesa ac_vcn.h / ac_vcn_dec.h / radeon_vcn_dec.c (unified queue). */
#ifndef VCN_V4_0_5_DEC_H
#define VCN_V4_0_5_DEC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "vcn_v4_0_5.h"

/* Unified queue decode engine type (beside VCN45_ENGINE_TYPE_COMMON in vcn_v4_0_5.h) */
#define VCN45_ENGINE_TYPE_DECODE            0x3u   /* 0x2 is encode (Mesa ac_vcn.h) */

/* Unified queue decode IB packet opcodes (RDECODE_IB_PARAM_* / RDECODE_CMD_*) */
#define VCN45_DEC_CMD_BITSTREAM_BUFFER      0x00000100u
#define VCN45_DEC_CMD_END                   0x00000111u
#define VCN45_DEC_CMD_DPB_BUFFER            0x00000200u
#define VCN45_DEC_CMD_DECODING_TARGET       0x00000201u
#define VCN45_DEC_CMD_FEEDBACK_BUFFER       0x00000400u
#define VCN45_DEC_CMD_MSG_BUFFER            0x00000f00u
#define VCN45_DEC_CMD_SESSION_CONTEXT       0x00100001u

/* Message buffer header & types (RDECODE_MSG_*) */
#define VCN45_DEC_MSG_CREATE                0x00000000u
#define VCN45_DEC_MSG_DECODE                0x00000001u
#define VCN45_DEC_MSG_DESTROY               0x00000002u

/* Codec IDs (RDECODE_CODEC_*) */
#define VCN45_DEC_CODEC_H264_PERF           0x00000007u
#define VCN45_DEC_CODEC_HEVC                0x00000009u
#define VCN45_DEC_CODEC_AV1                 0x0000000bu

/* Decode message index buffer types (RDECODE_MESSAGE_*) */
#define VCN45_DEC_IDX_CREATE                0x00000000u
#define VCN45_DEC_IDX_DECODE                0x00000001u
#define VCN45_DEC_IDX_DESTROY               0x00000002u
#define VCN45_DEC_IDX_DECODE_TARGET         0x00000004u

/* Bit-stream / DPB buffer descriptor flags */
#define VCN45_DEC_BSD_FLAG_END_OF_FRAME     0x00000001u

/* 16-byte message index entry (rvcn_dec_message_index_t) */
struct vcn45_dec_msg_index {
	uint32_t message_id;
	uint32_t offset;
	uint32_t size;
	uint32_t filled;
};

/* 24-byte message header (rvcn_dec_message_header_t) */
struct vcn45_dec_msg_hdr {
	uint32_t header_size;
	uint32_t total_size;
	uint32_t num_buffers;
	uint32_t msg_type;
	uint32_t stream_handle;
	uint32_t status_report_feedback_number;
};

/* 16-byte create payload (rvcn_dec_message_create_t) */
struct vcn45_dec_msg_create {
	uint32_t stream_type;
	uint32_t session_flags;
	uint32_t width_in_samples;
	uint32_t height_in_samples;
};

/* 16-byte decode header (subset for session bring-up / buffer binding) */
struct vcn45_dec_msg_decode {
	uint32_t stream_type;
	uint32_t decode_flags;
	uint32_t width_in_samples;
	uint32_t height_in_samples;
	uint32_t bsd_size;
	uint32_t dpb_size;
	uint32_t dt_size;
	uint32_t dt_pitch;
};

/* Parameters for building a unified-queue VCN 4.0.5 decode IB */
struct vcn45_dec_ib_params {
	uint64_t msg_va;          /* required: GPU VA of message buffer */
	uint32_t msg_type;        /* VCN45_DEC_MSG_CREATE / DECODE / DESTROY */
	uint64_t ctx_va;          /* optional: session context buffer GPU VA */
	uint32_t ctx_size;
	uint64_t dpb_va;          /* optional: decoded picture buffer GPU VA */
	uint64_t bs_va;           /* optional: bitstream buffer GPU VA */
	uint32_t bs_size;
	uint64_t dt_va;           /* optional: decoded target surface GPU VA */
	uint64_t fb_va;           /* optional: feedback buffer GPU VA */
	uint32_t fb_size;
};

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct vcn45_dec_msg_index) == 16, "msg_index size");
_Static_assert(sizeof(struct vcn45_dec_msg_hdr) == 24, "msg_hdr size");
_Static_assert(sizeof(struct vcn45_dec_msg_create) == 16, "msg_create size");
_Static_assert(sizeof(struct vcn45_dec_msg_decode) == 32, "msg_decode size");
#endif

/* Build a CREATE message (header + 1 index + create payload) into `out`.
 * Returns bytes written, or 0 if `cap` is too small. */
static inline uint32_t vcn45_dec_build_create_msg(uint8_t *out, size_t cap,
                                                  uint32_t stream_handle,
                                                  uint32_t codec_id,
                                                  uint32_t width,
                                                  uint32_t height)
{
	const uint32_t hdr_sz = (uint32_t)(sizeof(struct vcn45_dec_msg_hdr) + sizeof(struct vcn45_dec_msg_index));
	const uint32_t pay_sz = (uint32_t)sizeof(struct vcn45_dec_msg_create);
	const uint32_t total = hdr_sz + pay_sz;
	if (!out || cap < total || !width || !height)
		return 0;

	memset(out, 0, total);
	struct vcn45_dec_msg_hdr hdr = {
		.header_size = hdr_sz,
		.total_size = total,
		.num_buffers = 1,
		.msg_type = VCN45_DEC_MSG_CREATE,
		.stream_handle = stream_handle,
		.status_report_feedback_number = 0,
	};
	struct vcn45_dec_msg_index idx = {
		.message_id = VCN45_DEC_IDX_CREATE,
		.offset = hdr_sz,
		.size = pay_sz,
		.filled = 0,
	};
	struct vcn45_dec_msg_create pay = {
		.stream_type = codec_id,
		.session_flags = 0,
		.width_in_samples = width,
		.height_in_samples = height,
	};
	memcpy(out, &hdr, sizeof hdr);
	memcpy(out + sizeof hdr, &idx, sizeof idx);
	memcpy(out + hdr_sz, &pay, sizeof pay);
	return total;
}

/* Build a DESTROY message (header + 1 index) into `out`.
 * Returns bytes written, or 0 if `cap` is too small. */
static inline uint32_t vcn45_dec_build_destroy_msg(uint8_t *out, size_t cap,
                                                   uint32_t stream_handle,
                                                   uint32_t seq)
{
	const uint32_t hdr_sz = (uint32_t)(sizeof(struct vcn45_dec_msg_hdr) + sizeof(struct vcn45_dec_msg_index));
	if (!out || cap < hdr_sz)
		return 0;

	memset(out, 0, hdr_sz);
	struct vcn45_dec_msg_hdr hdr = {
		.header_size = hdr_sz,
		.total_size = hdr_sz,
		.num_buffers = 1,
		.msg_type = VCN45_DEC_MSG_DESTROY,
		.stream_handle = stream_handle,
		.status_report_feedback_number = seq,
	};
	struct vcn45_dec_msg_index idx = {
		.message_id = VCN45_DEC_IDX_DESTROY,
		.offset = hdr_sz,
		.size = 0,
		.filled = 0,
	};
	memcpy(out, &hdr, sizeof hdr);
	memcpy(out + sizeof hdr, &idx, sizeof idx);
	return hdr_sz;
}

/* Helper to emit a (addr_lo, addr_hi, cmd) buffer packet (3 dwords) */
static inline uint32_t vcn45_dec_emit_buf(uint32_t *ib, uint32_t k, uint32_t cap_dw,
                                          uint32_t cmd, uint64_t va)
{
	if (k + 3u > cap_dw)
		return 0;
	ib[k++] = (uint32_t)va;
	ib[k++] = (uint32_t)(va >> 32);
	ib[k++] = cmd;
	return k;
}

/* Build a complete VCN 4.0.5 unified-queue decode IB.
 * Returns dwords written, or 0 on invalid params or insufficient `cap_dw`. */
static inline uint32_t vcn45_dec_build_ib(uint32_t *ib, uint32_t cap_dw,
                                          const struct vcn45_dec_ib_params *p)
{
	if (!ib || !p || !p->msg_va || cap_dw < 12u)
		return 0;

	/* Unified-queue engine info header (same 4-dword framing as vcn45_write_memory_ib) */
	uint32_t k = 0;
	ib[k++] = VCN45_ENGINE_INFO_SIZE;
	ib[k++] = VCN45_ENGINE_INFO;
	ib[k++] = VCN45_ENGINE_TYPE_DECODE;
	ib[k++] = 0; /* patched below: byte size from ib[3] through end */

	/* Required message buffer */
	k = vcn45_dec_emit_buf(ib, k, cap_dw, VCN45_DEC_CMD_MSG_BUFFER, p->msg_va);
	if (!k)
		return 0;

	/* Optional session context buffer */
	if (p->ctx_va) {
		k = vcn45_dec_emit_buf(ib, k, cap_dw, VCN45_DEC_CMD_SESSION_CONTEXT, p->ctx_va);
		if (!k)
			return 0;
	}
	/* Optional DPB buffer */
	if (p->dpb_va) {
		k = vcn45_dec_emit_buf(ib, k, cap_dw, VCN45_DEC_CMD_DPB_BUFFER, p->dpb_va);
		if (!k)
			return 0;
	}
	/* Optional bitstream buffer */
	if (p->bs_va) {
		k = vcn45_dec_emit_buf(ib, k, cap_dw, VCN45_DEC_CMD_BITSTREAM_BUFFER, p->bs_va);
		if (!k)
			return 0;
	}
	/* Optional decode target surface */
	if (p->dt_va) {
		k = vcn45_dec_emit_buf(ib, k, cap_dw, VCN45_DEC_CMD_DECODING_TARGET, p->dt_va);
		if (!k)
			return 0;
	}
	/* Optional feedback buffer */
	if (p->fb_va) {
		k = vcn45_dec_emit_buf(ib, k, cap_dw, VCN45_DEC_CMD_FEEDBACK_BUFFER, p->fb_va);
		if (!k)
			return 0;
	}
	if (k + 1u > cap_dw)
		return 0;
	ib[k++] = VCN45_DEC_CMD_END;

	/* Engine IB size in bytes from ib[3] through end (matches ac_vcn_sq_tail) */
	ib[3] = (k - 3u) * 4u;
	return k;
}

#endif /* VCN_V4_0_5_DEC_H */
