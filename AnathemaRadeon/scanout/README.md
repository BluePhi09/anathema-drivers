<!-- SPDX-License-Identifier: MIT -->
# Desktop Radeon scanout planning

Run `bash tests/run_scanout.sh` from AnathemaRadeon. The executable tests use
the P0 C parser, the project AnaScanoutFrame definition and synthetic memory.
The IOKit stand-in supplies IOReturn. Minimal host headers also let the
display guard run with standard C functions and 4 KiB page rounding.

Call `AnaSDMA::discover` with the PCI pair, the discovery blob from that
same function and caller-owned scratch storage. The two currently modeled
combinations are 1002:744c with GC 11.0 / SDMA 6.0 and 1002:13c0 with
GC 10.3 / SDMA 5.2. These are test inputs. Real IP revisions need verification.
Unknown or ambiguous results prevent packet generation.

Pass that result to `planMapped` with a linear BGRA/BGRX frame and an
immutable mapping snapshot. Capacity and return value are in 32-bit words.
Zero means no plan. The mapping owner supplies unique adapter and backing
identities, a VM generation, pinned GPU virtual spans in descriptor order,
and an independent destination. The owner must handle alias tracking,
cache coherency and synchronization until completion. Never derive GPU VAs
from a CPU pointer or the PCI aperture.

This code registers no framebuffer and submits no packets. Firmware, queues,
residency management and a real display backend remain separate work.

Adapted from the [MIT scanout tests](https://github.com/Jason-V-hub/anathema-drivers/tree/63aea5006b4290a74c416c1a866bffb6582a45a4/tests/gpu)
and their original packet format references. The repository MIT license applies.

The display guard checks all eight memory-hub addresses before sampling
them. A missing register read, an invalid location pair or a changed BAR5
owner stops setup. The mapping remains single-owner. This does not enable
two GPUs to share a guard.

For optional register layout tests, set ASIC_REG to the
[AMD asic_reg directory in Linux v6.12](https://github.com/torvalds/linux/tree/v6.12/drivers/gpu/drm/amd/include/asic_reg)
and run `bash tests/run_desktop_regs.sh`. Only AMD's MIT DCN offset and mask
headers and MMHUB offset headers are used. The checks cover four candidate
DCN revisions and two MMHUB layouts. These are layout comparisons only.
They cannot select the correct revision or establish a safe live display
route. No register headers are redistributed here.
