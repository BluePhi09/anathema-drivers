/*
 * agpu-shader-gen: makes agpu-shader.h, the compute program and its launch descriptor (QMD) that agpu-smoke
 * --engines and the driver's own test (src/nvos/gputest.c) run, with Mesa's compiler for NVIDIA GPUs (NAK, MIT licence).
 * One program for each compute class, because the instruction encoding, the descriptor's layout and the method that
 * starts it differ. Only needed to change the program or to add a class. The words of 0xcec0 in the header are from an
 * older Mesa and have run on a card: this one numbers two registers differently and is otherwise the same. Those of 0xc7c0
 * are from Mesa 41b693e; those of 0xc9c0 (Ada) from 11f1c13, which gives the same words as for 0xc7c0. They have run on no card.
 *
 * Built on Linux against a Mesa tree (26.3.2, 959338a) configured with -Dvulkan-drivers=nouveau: compile this file with
 * the flags of src/nouveau/compiler/nak_nir.c and link it against libnak.a and what that needs (libnak_rs, libnir,
 * libcompiler, compiler/rust's bindings and helpers, libmesa_util with its parts, libnvidia_headers_c, libnouveau_ws, libdrm).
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

/* what NAK asks about the card: winsys/nouveau_device.c. The counts of units only size memory this program does not use. */
static const struct nv_device_info devs[] = {
   {  /* TU116 */
      .type = NV_DEVICE_TYPE_DIS, .device_id = 0x2188, .chipset = 0x168, .sm = 75, .gpc_count = 2, .tpc_count = 7,
      .mp_per_tpc = 2, .max_warps_per_mp = 32, .cls_copy = 0xc5b5, .cls_eng3d = 0xc597, .cls_compute = 0xc5c0,
      .max_smem_per_wg_kB = 64, .sm_smem_sizes_kB = { 32, 64 }, .sm_smem_size_count = 2,
   },
   {  /* GA107 */
      .type = NV_DEVICE_TYPE_DIS, .device_id = 0x25a0, .chipset = 0x177, .sm = 86, .gpc_count = 2, .tpc_count = 10,
      .mp_per_tpc = 2, .max_warps_per_mp = 32, .cls_copy = 0xc7b5, .cls_eng3d = 0xc797, .cls_compute = 0xc7c0,
      .max_smem_per_wg_kB = 100, .sm_smem_sizes_kB = { 0, 8, 16, 32, 64, 100 }, .sm_smem_size_count = 6,
   },
   {  /* AD104 */
      .type = NV_DEVICE_TYPE_DIS, .device_id = 0x2786, .chipset = 0x194, .sm = 89, .gpc_count = 5, .tpc_count = 23,
      .mp_per_tpc = 2, .max_warps_per_mp = 32, .cls_copy = 0xc7b5, .cls_eng3d = 0xc997, .cls_compute = 0xc9c0,
      .max_smem_per_wg_kB = 100, .sm_smem_sizes_kB = { 0, 8, 16, 32, 64, 100 }, .sm_smem_size_count = 6,
   },
   {  /* GB206 */
      .type = NV_DEVICE_TYPE_DIS, .device_id = 0x2d04, .chipset = 0x1b6, .sm = 120, .gpc_count = 3, .tpc_count = 18,
      .mp_per_tpc = 2, .max_warps_per_mp = 48, .cls_copy = 0xcab5, .cls_eng3d = 0xce97, .cls_compute = 0xcec0,
      .max_smem_per_wg_kB = 100, .sm_smem_sizes_kB = { 0, 8, 16, 32, 64, 100 }, .sm_smem_size_count = 6,
   },
};

/* only read for graphics programs; the Vulkan driver has the real ones */
const struct nak_constant_offset_info nak_const_offsets_base, nak_const_offsets_turing_graphics;

static void words(const char *name, unsigned cls, const uint32_t *w, unsigned n)
{
   printf("static const uint32_t %s_%x[%u] = {", name, cls, n);
   for (unsigned i = 0; i < n; i++) printf("%s0x%08x,", i % 8 ? " " : "\n\t", w[i]);
   printf("\n};\n");
}

/* prints the words of one program and leaves its line of the table in `line` */
static int program(const struct nv_device_info *dev, char *line, size_t len)
{
   struct nak_compiler *nak = nak_compiler_create(dev);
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
   uint32_t qmd[NAK_MAX_QMD_DWORDS] = { 0 }, size = nak_qmd_size_B(dev);
   nak_fill_qmd(dev, &s->info, &q, qmd, size);
   struct nak_qmd_cbuf_desc_layout c = nak_get_qmd_cbuf_desc_layout(dev, 0);
   struct nak_qmd_dispatch_size_layout g = nak_get_qmd_dispatch_size_layout(dev);

   words("shader_code", dev->cls_compute, s->code, s->code_size / 4);
   words("shader_qmd", dev->cls_compute, qmd, size / 4);
   /* nvk_cmd_dispatch.c: the shared memory window wants 4 GiB alignment from Hopper on; SEND_SIGNALING_PCAS_B up to Turing,
    * SEND_SIGNALING_PCAS2_B after it */
   snprintf(line, len, "\t{ 0x%x, %u, %u, shader_code_%x, shader_qmd_%x, { %u, %u, %u, %u, %u }, { %u, %u }, { %u, %u }, 0x%llxull, 0x%x, 3 },\n",
            dev->cls_compute, s->code_size / 4, size / 4, dev->cls_compute, dev->cls_compute, c.addr_shift, c.addr_lo_start,
            c.addr_lo_end, c.addr_hi_start, c.addr_hi_end, g.x_start, g.x_end, dev->cls_compute >= 0xcbc0 ? 32 : 48, dev->cls_compute >= 0xcbc0 ? 4 : 0,
            dev->cls_compute >= 0xcbc0 ? 1ull << 32 : 0xfeull << 24, dev->cls_compute <= 0xc5c0 ? 0x2bc : 0x2c0);
   return 0;
}

int main(void)
{
   char line[sizeof devs / sizeof devs[0]][256];
   glsl_type_singleton_init_or_ref();
   printf("/*\n * agpu-shader.h: a compute program for each compute class: data[i] = data[i] * SHADER_MUL + i for i < SHADER_COUNT, the\n"
          " * address of data in the first 8 bytes of constant buffer 0. Made by tools/agpu-shader-gen.c with Mesa's NAK; see there.\n"
          " * SPDX-License-Identifier: MIT\n */\n#ifndef AGPU_SHADER_H\n#define AGPU_SHADER_H\n#include <stdint.h>\n");
   printf("#define SHADER_COUNT %uu\n#define SHADER_MUL 0x%xu\n", 32 * GROUPS, MUL);
   printf("/* offsets in the buffer at SHADER_VA, which the descriptor names by address */\n");
   printf("#define SHADER_VA 0x%llxull\n#define AT_CODE 0x%xu\n#define AT_CB0 0x%xu\n#define AT_QMD 0x%xu\n#define AT_DATA 0x%xu\n",
          SYS_VA, AT_CODE, AT_CB0, AT_QMD, AT_DATA);
   for (unsigned i = 0; i < sizeof devs / sizeof devs[0]; i++) if (program(&devs[i], line[i], sizeof line[i])) return 1;
   printf("static const struct agpu_shader {\n\tuint32_t cls, code_n, qmd_n;\t\t/* the compute class; lengths in words */\n"
          "\tconst uint32_t *code, *qmd;\n"
          "\tuint32_t cb0[5], groups[2], prog[2];\t/* for the test model: bit ranges in the descriptor (first, end) of constant buffer 0's\n"
          "\t\t\t\t\t * address (its shift, low, high) and of the group count; the word that has the program's\n"
          "\t\t\t\t\t * address (PROGRAM_ADDRESS_LOWER) and its shift */\n"
          "\tuint64_t shared_window;\t\t\t/* SET_SHADER_SHARED_MEMORY_WINDOW */\n"
          "\tuint32_t start, start_v;\t\t/* the method that starts the descriptor at SEND_PCAS_A, and its value */\n"
          "} agpu_shaders[] = {\n");
   for (unsigned i = 0; i < sizeof devs / sizeof devs[0]; i++) fputs(line[i], stdout);
   printf("};\nstatic inline const struct agpu_shader *agpu_shader_for(uint32_t cls)\n{\n\tunsigned i;\n"
          "\tfor (i = 0; i < sizeof agpu_shaders / sizeof agpu_shaders[0]; i++) if (agpu_shaders[i].cls == cls) return &agpu_shaders[i];\n"
          "\treturn 0;\n}\n#endif\n");
   return 0;
}
