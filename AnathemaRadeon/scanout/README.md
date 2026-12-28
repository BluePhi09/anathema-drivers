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

## XTX boot framebuffer handoff

Use `planBootCopy` only after discovery and independent confirmation of the
active linear surface. Record the GOP address and BAR0 together before PCI
reconfiguration. Resolve the firmware display path to a unique adapter
cookie and keep the cookie stable through relocation. An absent GOP,
ambiguous path, modeset or reset invalidates the snapshot. Never substitute
the virtual VGA framebuffer or infer the owner from an address alone.

`BootSurface` uses byte counts, including pitch. `PinnedSurface.offset` is the
start of an exclusive VRAM reservation relative to VRAM zero. Its GPU mapping
must start at that same offset and stay pinned through completion. The planner
checks the full framebuffer against both BAR windows and the reservation.
It preserves the offset when PCI moves BAR0 and emits copies into the
independently bound GPU virtual mapping. Return value is a dword count.
Zero leaves the packet buffer untouched. No ring or doorbell is accessed.

The test uses the two BAR0 addresses observed in a Q35 passthrough boot
and a synthetic padded surface. It interprets the emitted copies in host
memory to check pixel contents and untouched padding. It does not establish
an active physical display or GPU fence completion.

### Offscreen discovery replay for 1002:744c

Run `bash tests/run_scanout.sh` from AnathemaRadeon. The default run
generates synthetic discovery records for both desktop adapters. The XTX
replay must accept the discrete fixture and reject the APU fixture.

To check a locally supplied AMD IP discovery table from a known 1002:744c
device, pipe its binary bytes to `bash tests/run_scanout.sh --xtx-stdin`.
This test assumes the PCI identity and accepts up to 10 KiB. It does not
access a device, read a ROM, or save the input. Keep raw tables private.
The synthetic runs print first, followed by the supplied record.

The test plans linear BGRA transfers at 1280×800 and 3840×2160 using
fictional GPU virtual mappings. It checks each packet and the total byte
range on the CPU. It requires no GOP or monitor. A pass establishes
compatibility with the planner only. Hardware execution still requires
real pinned mappings, a working queue, a completion fence and independent
readback of the destination.
