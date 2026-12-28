/* SPDX-License-Identifier: MIT */
/* The IP blocks build.py leaves out (NOT_BUILT) but amdgpu_discovery.c, soc15.c, nv.c and vi.c still name. Their early_init
 * says -ENOENT, which amdgpu_device_ip_early_init takes as "not there": the block is marked invalid and the rest goes on. */
#include "amdgpu.h"
#include "amdgpu_vkms.h"
#include "vcn_v5_0_0.h"
#include "vcn_v5_0_1.h"
#include "jpeg_v5_0_0.h"
#include "jpeg_v5_0_1.h"

static int
absent_early_init(struct amdgpu_ip_block *b)
{
	return (-ENOENT);
}

static const struct amd_ip_funcs absent = { .name = "not built", .early_init = absent_early_init };

#define ABSENT(block, t, ma, mi, r) \
const struct amdgpu_ip_block_version block = { .type = t, .major = ma, .minor = mi, .rev = r, .funcs = &absent }

ABSENT(amdgpu_vkms_ip_block, AMD_IP_BLOCK_TYPE_DCE, 1, 0, 0);
ABSENT(vcn_v5_0_0_ip_block, AMD_IP_BLOCK_TYPE_VCN, 5, 0, 0);
ABSENT(vcn_v5_0_1_ip_block, AMD_IP_BLOCK_TYPE_VCN, 5, 0, 1);
ABSENT(jpeg_v5_0_0_ip_block, AMD_IP_BLOCK_TYPE_JPEG, 5, 0, 0);
ABSENT(jpeg_v5_0_1_ip_block, AMD_IP_BLOCK_TYPE_JPEG, 5, 0, 1);
