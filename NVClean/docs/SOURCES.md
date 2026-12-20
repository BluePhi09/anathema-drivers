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
