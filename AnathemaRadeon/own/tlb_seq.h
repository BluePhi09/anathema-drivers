/* SPDX-License-Identifier: MIT */
/* read before amdgpu_ids.c (build.py, FIRST): amdgpu_vm_tlb_seq is ours there (xkpi_sched.c says why); the header's own gets another name */
#define amdgpu_vm_tlb_seq amdgpu_vm_tlb_seq_unheld
#include "amdgpu.h"
#undef amdgpu_vm_tlb_seq
#define amdgpu_vm_tlb_seq xkpi_vm_tlb_seq
uint64_t xkpi_vm_tlb_seq(struct amdgpu_vm *vm);
