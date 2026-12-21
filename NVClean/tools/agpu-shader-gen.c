/*
 * agpu-shader-gen: makes agpu-shader.h, the compute program and its launch descriptor (QMD) that agpu-smoke --engines
 * runs, with Mesa's compiler for NVIDIA GPUs (NAK, MIT licence). Only needed to change the program.
 *
 * Built on Linux against a Mesa tree configured with -Dvulkan-drivers=nouveau: compile this file with the flags of
 * src/nouveau/vulkan/nvk_shader.c (compile_commands.json) and link it against the archives of libvulkan_nouveau.so.
 *
 * The program, for each of 32 * GROUPS invocations i:  data[i] = data[i] * MUL + i,  with the address of data in the
 * first 8 bytes of constant buffer 0.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>
#include "nak.h"
#include "nir_builder.h"
#include "nv_device_info.h"
#include "compiler/glsl_types.h"

#define GROUPS 32
#define MUL 0x9e3779b1u
/* where agpu-smoke puts them: in its system memory buffer */
#define SYS_VA   0x20000000ull
#define AT_CODE  0x10000u
#define AT_CB0   0x11000u
#define AT_QMD   0x12000u
#define AT_DATA  0x20000u

static void words(const char *name, const uint32_t *w, unsigned n)
{
   printf("static const uint32_t %s[%u] = {", name, n);
   for (unsigned i = 0; i < n; i++) printf("%s0x%08x,", i % 8 ? " " : "\n\t", w[i]);
   printf("\n};\n");
}

int main(void)
{
   struct nv_device_info dev = {
      .type = NV_DEVICE_TYPE_DIS, .device_id = 0x2d04, .chipset = 0x1b6, .sm = 120, .gpc_count = 3, .tpc_count = 18,
      .mp_per_tpc = 2, .max_warps_per_mp = 48, .cls_copy = 0xcab5, .cls_eng3d = 0xce97, .cls_compute = 0xcec0,
      .max_smem_per_wg_kB = 100, .sm_smem_sizes_kB = { 0, 8, 16, 32, 64, 100 }, .sm_smem_size_count = 6,
   };
   glsl_type_singleton_init_or_ref();
   struct nak_compiler *nak = nak_compiler_create(&dev);
   nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, nak_nir_options(nak), "agpu-smoke");
   b.shader->info.workgroup_size[0] = 32;
   b.shader->info.workgroup_size[1] = b.shader->info.workgroup_size[2] = 1;

   nir_def *i = nir_channel(&b, nir_load_global_invocation_id(&b, 32), 0);
   nir_def *base = nir_pack_64_2x32(&b, nir_ldc_nv(&b, 2, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 0), .align_mul = 8));
   nir_def *at = nir_iadd(&b, base, nir_u2u64(&b, nir_imul_imm(&b, i, 4)));
   nir_def *v = nir_load_global(&b, 1, 32, at, .align_mul = 4);
   nir_store_global(&b, nir_iadd(&b, nir_imul_imm(&b, v, MUL), i), at, .align_mul = 4);

   nak_preprocess_nir(b.shader, nak);
   const struct nir_lower_compute_system_values_options cs = { .lower_local_invocation_index = true };
   nir_lower_compute_system_values(b.shader, &cs);
   nak_lower_nir_before_linking(b.shader, nak);
   b.shader->info.io_lowered = true;
   struct nak_shader_bin *s = nak_compile_shader(b.shader, true, nak, 0, NULL, false);
   if (!s) return 1;
   fprintf(stderr, "%s\ngprs %u, shared %u, scratch %u, crs %u\n", s->asm_str, s->info.num_gprs, s->info.cs.smem_size,
           s->info.slm_size, s->info.crs_size);

   struct nak_qmd_info q = {
      .addr = SYS_VA + AT_CODE, .global_size = { GROUPS, 1, 1 }, .num_cbufs = 1,
      .cbufs[0] = { .index = 0, .size = 256, .addr = SYS_VA + AT_CB0 },
   };
   uint32_t qmd[NAK_MAX_QMD_DWORDS] = { 0 }, size = nak_qmd_size_B(&dev);
   nak_fill_qmd(&dev, &s->info, &q, qmd, size);
   struct nak_qmd_cbuf_desc_layout c = nak_get_qmd_cbuf_desc_layout(&dev, 0);
   struct nak_qmd_dispatch_size_layout g = nak_get_qmd_dispatch_size_layout(&dev);

   printf("/* Made by agpu-shader-gen.c with Mesa's NAK for compute class 0x%x; see there. SPDX-License-Identifier: MIT */\n", dev.cls_compute);
   printf("#define SHADER_CLASS 0x%xu\n#define SHADER_COUNT %uu\n#define SHADER_MUL 0x%xu\n", dev.cls_compute, 32 * GROUPS, MUL);
   printf("/* offsets in the buffer at SYS_VA (0x%llx), which the descriptor names by address */\n", SYS_VA);
   printf("#define AT_CODE 0x%xu\n#define AT_CB0 0x%xu\n#define AT_QMD 0x%xu\n#define AT_DATA 0x%xu\n", AT_CODE, AT_CB0, AT_QMD, AT_DATA);
   printf("/* bit ranges in the descriptor (first, end), for the test model: constant buffer 0's address, and the group count */\n");
   printf("#define QMD_CB0_SHIFT %u\n#define QMD_CB0_LO %u, %u\n#define QMD_CB0_HI %u, %u\n#define QMD_GROUPS %u, %u\n",
          c.addr_shift, c.addr_lo_start, c.addr_lo_end, c.addr_hi_start, c.addr_hi_end, g.x_start, g.x_end);
   words("shader_code", s->code, s->code_size / 4);
   words("shader_qmd", qmd, size / 4);
   return 0;
}
