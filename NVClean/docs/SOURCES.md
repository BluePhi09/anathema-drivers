# Facts from the notes that this branch uses, and their source of record

PR #334 (`agent/nvclean-blackwell`) used a few facts from facts-only notes written by a separate team that had read
another driver (nv-cleanroom/spec on destinal's side). Under condition 1 of hub #1833 each such fact must name a
public source that confirms it; that source, not the notes, is now the source of record. A fact without one is out.
Every line below was opened and checked at the given release. Everything else in this branch was found in NVIDIA's
open modules directly; [NOTES-INFLUENCE.md](NOTES-INFLUENCE.md) lists every design choice the notes influenced.

| Fact (where it is used) | Source of record |
|---|---|
| macOS cannot describe a physical page above 2^44: page numbers are 32 bits (`bar1Reach`, `src/kext/gpu.cpp`) | xnu-12377.121.6 `osfmk/mach/vm_types.h:77` (`ppnum_t` is `uint32_t`); `iokit/Kernel/IOMemoryDescriptor.cpp:2404` (a range whose end page is above `UINT_MAX` is refused); MacKernelSDK `mach/vm_types.h:68` |
| RTX PRO 4000 Blackwell is 10de:2c34 (subsystem 2052), RTX 5060 Ti is 10de:2d04 (`tools/hostcheck.c`, BLACKWELL-TESTS.md) | open-gpu-kernel-modules 620.70.06 `README.md:999-1002`, `README.md:1010`; 2d04 = GB206 by its PMC_BOOT_42 in our own boots on that card |
| Where a CPU write into a large BAR1 can get lost (DESIGN.md "Large BAR1", BLACKWELL-TESTS.md), one check each: | |
| - the GPU's BAR1 page tables / RM's BAR1 mappings | 620.70.06 `src/nvidia/src/kernel/gpu/bus/arch/turing/kern_bus_tu102.c:271`, `src/nvidia/src/kernel/gpu/bus/arch/maxwell/kern_bus_gm107.c:3000`, `src/nvidia/src/kernel/gpu/bus/kern_bus.c:1012` |
| - static BAR1 moves the mapping (512 MB aligned offset, automatic when BAR1 holds all of video memory) | 620.70.06 `kern_bus_gm107.c:1213`; `kern_bus_tu102.c:387-389`, `:473-501` (`"Enabling static BAR1 automatically!"` at `:501`), `:611`, `:823` |
| - the root port's prefetchable window ends before BAR1 | Type 1 configuration header 0x20/0x24/0x28/0x2C: Linux v7.4 `include/uapi/linux/pci_regs.h:148`, `:152`, `:156`, `:158`, `:159`; decode `drivers/pci/probe.c:429-436`, `:459-466` (facts only). PCIe section number not checkable: the PCIe Base Specification is PCI-SIG members only |
| - above the CPU's physical address width | Intel SDM Vol. 2A, CPUID, Table 3-8, leaf 80000008H EAX bits 07-00 "#Physical Address Bits" (checked on felixcloutier.com/x86/cpuid, an extract of the Dec 2023 SDM). The table's note: with TME-MK on, usable bits = EAX[7:0] minus IA32_TME_ACTIVATE[35:32] (not subtracted yet). AMD APM not checked |
| - outside the host bridge's `_CRS` | ACPI 6.5 §6.2.2 (`_CRS`: a bus device supplies the resources it decodes) and §6.4.3.5.1 (QWord Address Space Descriptor), read at uefi.org/specs/ACPI/6.5/06_Device_Configuration.html |

Removed: the 64-bit window end of one AMD B550 board (seen on hardware by others, no public source and no test of
ours). The B550 report itself was already on `agent/nvclean` (DESCRIPTION.md) before the notes existed.

The checked notes as a whole (196 items: 133 with a source of record, 63 removed) are kept on destinal's side and go
to NVClean's owner for review with the later PRs (GPU interface, display pipe, Metal).

# Values the GPU path uses on Turing, and their public source

Checked on 21 December 2026, before the first channel ran on a Turing card. On the same day a GTX 1650 passed `nvc_gputest=1` with them (one boot);
the 3D and tiled methods had not run then. Paths are in open-gpu-kernel-modules 620.70.06 unless another project is named. Short names:
`class/` = `src/common/sdk/nvidia/inc/class/`, `tu102/` = `src/common/inc/swref/published/turing/tu102/`,
`kernel/` = `src/nvidia/src/kernel/`.

| Value (where it is used) | Source |
|---|---|
| **Channel class** 0xC46F, TURING_CHANNEL_GPFIFO_A (`family.c`) | `class/clc46f.h:43`; TU116 has it: `src/nvidia/generated/g_gpu_class_list.c:500`. nouveau (Linux v7.0) `drivers/gpu/drm/nouveau/nouveau_chan.c:257` |
| **Doorbell** at BAR0 0xBB0090 = 0xB80000 + 0x30090 | `tu102/dev_vm.h:28`, `:229`; the base is added in `kernel/gpu/arch/turing/kern_gpu_tu102.c:283`, RM's own ring is `kernel/gpu/fifo/kernel_fifo.c:4204`; `class/clc361.h:33` (0x90 in the user-mode page) |
| Doorbell value: runlist << 16, channel (RM's token is used as it is, and compared) | `tu102/dev_ctrl.h:36-37`, `kernel/gpu/fifo/arch/turing/kernel_fifo_tu102.c:55` |
| **USERD**: GP_GET 0x88, GP_PUT 0x8C | `class/clc46f.h:61-62`, `tu102/dev_ram.h:65-66` (words 34 and 35) |
| USERD in a memory object of the client's | `src/common/sdk/nvidia/inc/alloc/alloc_channel.h:315-318` |
| **GPFIFO entry**: 8 bytes, address 31:2 and 7:0, length 30:10 | `class/clc46f.h:264-277` |
| Method headers (increasing, non-increasing, increase once) | `class/clc46f.h:285-327` |
| SET_OBJECT 0x0, NON_STALL_INTERRUPT 0x20 | `class/clc46f.h:68`, `:110` |
| **Completion release, 64 bits**: SEM_ADDR_LO 0x5C .. SEM_EXECUTE 0x6C; RELEASE 1, WFI bit 20, 64-bit payload bit 24 | `class/clc46f.h:201-229` (operation `:210-212`, WFI `:221-223`, size `:224-226`) |
| **Engine classes** on TU116: compute 0xC5C0, copy 0xC5B5. The driver takes them from RM's class list, not from here | `src/nvidia/generated/g_gpu_class_list.c:501-502`; `class/clc5b5.h:33` |
| **Copy engine partner** of the graphics runlist: RM is asked; it ignores the class given as partner, but it must be a valid one | `kernel/gpu/fifo/arch/maxwell/kernel_fifo_gm107.c:931-944`, `kernel/gpu/subdevice/subdevice_ctrl_gpu_kernel.c:1652-1690`; RM asks the same way in `kernel/gpu/fifo/channel_descendant.c:139` |
| **Snooping** of cached system memory: the map flag CACHE_SNOOP | `src/common/sdk/nvidia/inc/nvos.h:2005-2007`; used in `kernel/gpu/mem_mgr/arch/maxwell/virt_mem_allocator_gm107.c:436-437`. nouveau sets the same two PTE fields for host memory: `nvkm/subdev/mmu/vmmgp100.c:241`, `:446`, `:492` |
| **Page kinds**: field 11:4 of the PTE's second word; pitch 0, generic 6, invalid 7 | `tu102/dev_mmu.h:96-99`; nouveau `nvkm/subdev/mmu/tu102.c` (`tu102_mmu_kind`) |
| VF time 0x30080 and the MMU fault registers 0x3080-0x3094, read for a stuck channel | `tu102/dev_vm.h:224`, `:114-119` |
| No channel RAM for each runlist before Ampere, so it is not read | `src/nvidia/generated/g_kernel_fifo_nvoc.c:191-201`, `g_kernel_fifo_nvoc.h:3009` |

Methods of the tests (`tools/agpu-smoke.c`, `src/nvos/gputest.c`):

| Methods | Source |
|---|---|
| Copy: LAUNCH_DMA 0x300 (type 1:0, flush 2, pitch 7 and 8), OFFSET_IN_UPPER 0x400 .. LINE_COUNT 0x41C, tiled 0x70C-0x750 | `class/clc5b5.h:68-108`, `:139-153`, `:207-273` |
| Compute, inline data: LINE_LENGTH_IN 0x180, LAUNCH_DMA 0x1B0, LOAD_INLINE_DATA 0x1B4 | `class/clc5c0.h:90`, `:141`, `:174` |
| Compute, a program: INVALIDATE_SKED_CACHES 0x298, shared window 0x2A0, SEND_PCAS_A 0x2B4, **SEND_SIGNALING_PCAS_B 0x2BC**, local window 0x7B0. Ampere and Blackwell start a program with 0x2C0 instead (`class/clc7c0.h:456`) | `class/clc5c0.h:319`, `:340`, `:357`, `:364`, `:501` |
| Values of the two windows | Mesa 26.3.2 (959338a) `src/nouveau/vulkan/nvk_cmd_dispatch.c:72-85` |
| 3D clear | `class/clc597.h`, compared method by method: same offsets as Blackwell's. SET_COLOR_TARGET_A 0x800 .. LAYER 0x820 `:836-950` (RU32 `:883`, stored in lines `:939`), SET_CLEAR_RECT 0xD6C, 0xD70 `:1115`, `:1119`, SET_COLOR_CLEAR_VALUE 0xD80 `:1134`, SET_SURFACE_CLIP 0xFF4 `:1554`, SET_CLEAR_SURFACE_CONTROL 0x10F8 `:1723-1729`, SET_CT_SELECT 0x121C `:2158`, SET_ZT_SELECT 0x1538 `:2922`, SET_RENDER_ENABLE_C 0x1558 `:2939`, SET_RT_LAYER 0x15CC `:3081`, CLEAR_SURFACE 0x19D0 `:3726`, SET_COLOR_COMPRESSION 0x19E0 `:3751`, WAIT_FOR_IDLE 0x110 `:52` |
| Waiting for a value (two channels, the full ring): SEM_EXECUTE ACQ_CIRC_GEQ 3, SWITCH_TSG bit 12 | `class/clc46f.h:214`, `:220` |
| Where a pixel lies in a block (Turing's 64 x 8 byte GOB, in pieces of 16 bytes) | Mesa `src/nouveau/nil/copy.rs`, `CopyGOBTuring2D` |
| Page tables are reserved in video memory when a range of addresses is made, for a sparse one only down to the last directory (what the limits count) | `kernel/mem_mgr/gpu_vaspace.c`: `gvaspaceAlloc_IMPL` `:1109`, `mmuWalkReserveEntries` `:1290` |
| Video memory comes in pages of 2 MiB from 2 MiB on, else of 64 KiB, when no page size is asked for | `kernel/gpu/mem_mgr/mem_mgr.c:1870` (`memmgrDeterminePageSize_IMPL`) |
| Freed video memory is cleared by default on TU116 | `src/nvidia/generated/g_mem_mgr_nvoc.c:343-353` (`bScrubOnFreeEnabled`); switched off only in the cases of `kernel/gpu/mem_mgr/arch/maxwell/mem_mgr_gm107.c:1395` |
| The compute program and its launch descriptor (QMD 2.2 for 0xC5C0) | made by Mesa's compiler, `tools/agpu-shader-gen.c`; every set bit compared with Mesa's `src/nouveau/headers/nvidia/classes/clc5c0qmd.h` |
| The same for 0xC7C0 (QMD 3.0) | Mesa 41b693e, `src/nouveau/headers/nvidia/classes/clc6c0qmd.h:693` (constant buffer), `:702` (program address) |
| Ada: classes 0xC997, 0xC9C0, the rest Ampere's | `src/nvidia/generated/g_gpu_class_list.c:1465` (AD102) beside `:815` (GA102) |
| The compute program for 0xC9C0 (QMD 3.0) | Mesa 11f1c13, made as the others; its words are 0xC7C0's |

## The macOS build of NVK (`tools/nvk`)

| What | Source |
|---|---|
| `sdk/IOKit`, `sdk/CoreFoundation`: names, types, constants | Apple's public developer documentation and open source IOKit headers; only what the port calls, written here |
| `sdk/c++/__config_site` | the options LLVM documents for libc++ |
| macOS's C headers and the names in libSystem | not in the repository: fetched by checksum from Zig 0.17.1, which takes them from Apple's open source releases |
| NVK | Mesa by commit (MIT), not in the repository; our patches in `tools/nvk/patches`, MIT |
| `nvkprobe`, `nvkwork` | written here, MIT |
