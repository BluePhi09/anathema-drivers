# Design choices in NVClean that the notes influenced

"The notes" are four facts-only files (nv-cleanroom/spec 01-04 on destinal's side) written by a separate team that
had read another driver. Nobody writing NVClean code read that driver. This list is for NVClean's owner to review
(condition 2 of hub #1833): every design choice in NVClean that the notes influenced or may have influenced, where it
is, and the public source that would justify it alone. Paths under `tools/m27/kext/NVClean/` are written `NVC/`.
Public sources: ogkm = NVIDIA open-gpu-kernel-modules 620.70.06 (git e6a2e01); xnu = Apple's xnu source.
Specification citations were checked on 2026-12-20: ACPI 6.5 and the Intel SDM were read; the PCIe Base Specification is
not public, so PCIe facts are carried by Linux v7.4 `include/uapi/linux/pci_regs.h` (facts only) or by ogkm's
`src/nvidia/arch/nvalloc/common/inc/nvpcie.h` (which names PCIe Base 6.0 sections), and a PCIe section number is
given only where such a public file names it.

Status words:
- **STATED**: a commit, doc or our team notes names the notes as the reason.
- **POSSIBLE (not stated)**: the choice matches note content, the branch's commits say "uses dirty-team facts" in
  general, but nothing names this choice. Listed so the owner can judge.
- Choices that look like note content but are older than the notes (on `agent/nvclean`, 4033433 and before) are in
  the last section, with the evidence.

Every NVClean commit after `agent/nvclean` that adds driver or interface code says "uses dirty-team facts from
nv-cleanroom/spec": 6b055bb8, 38dd5bd1 (PR #334), 45c962c4, 16cd0be4, 33bf77d6 (agent/nvclean-accel, then in every
later nvclean branch). HANDOFF.md:72-74 (agent/nvclean-blackwell; :73-75 on later branches) carries the same provenance line.

## A. PR #334 (branch agent/nvclean-blackwell, commits agent/nvclean..agent/nvclean-blackwell: 6b055bb8, 38dd5bd1, 533f7d27, 3c21c271, 7a1c83a3)

**#334-1. BAR1 reach capped below 2^44** — STATED (our team notes "XNU 2^44 physical limit (02 4.2) in bar1Reach").
- Where: `NVC/src/kext/gpu.cpp:169-208` `bar1Reach()`, cap at :199-200; `NVC/docs/DESIGN.md:162-164`; commit 6b055bb8.
- Note: 02 §4.2.
- Public source alone justifies it: yes. `[xnu: osfmk/mach/vm_types.h:71]` (`typedef uint32_t ppnum_t`) and
  `[xnu: iokit/Kernel/IOMemoryDescriptor.cpp:2278]` (a range whose end page number exceeds UINT_MAX is refused).
- Carried by: #334, and every later nvclean branch (same code).

**#334-2. Target device IDs 10de:2c34 and 10de:2d04 in the host check and test plan** — STATED (our team notes).
- Where: `NVC/tools/hostcheck.c:101-102`; `NVC/docs/BLACKWELL-TESTS.md:4-5`; commit 6b055bb8.
- Note: 01 §1.
- Public source alone: yes. `[ogkm 620.70.06: README.md:999]` (2C34 ... 2052, also :1000-1002) and
  `[ogkm 620.70.06: README.md:1010]` (2D04). (The chip names GB203/GB206 next to them come from PMC_BOOT_42 values in
  the test, not from README.)
- Carried by: #334.

**#334-3. Lost-write "layers" as the diagnosis frame for BAR1 failures** — STATED (our team notes "lost-write layers
informed the docs/test plan").
- Where: `NVC/docs/DESIGN.md:149-160` (host bridge / root port / GPU page tables / static offset);
  `NVC/docs/BLACKWELL-TESTS.md:72` (step 9) and :80-83 ("layer C", PRAMIN vs BAR1, offset mix-up); commit 6b055bb8.
- Note: 02 §0 (table), §6 (probe).
- Public source alone: partly. Root-port window decode: Linux v7.4 `include/uapi/linux/pci_regs.h:148-159` (Type 1 header: Memory
  Base/Limit, Prefetchable Memory Base/Limit, Prefetchable Base/Limit Upper 32 Bits). Static-BAR1 offset:
  `[ogkm 620.70.06: src/nvidia/src/kernel/gpu/bus/arch/turing/kern_bus_tu102.c:367]` (kbusIsStaticBar1Supported_TU102),
  `:501` ("Enabling static BAR1 automatically!"). "Nothing mapped in the GPU's BAR1" as a separate case: RM's own
  BAR1 page walk is what NVClean reads (format-3 walk, found in ogkm before the notes, our team notes). The five-layer
  grouping itself has no public source; it is a way of organising checks, not a hardware fact.
- Carried by: #334 (docs only; the code checks behind it are #334-4/5 and the pre-existing BAR1 test).

**#334-4. Root port window cuts BAR1 reach (not just logged)** — POSSIBLE (not stated).
- Where: `NVC/src/kext/gpu.cpp:175-191`; commit 6b055bb8. Before #334, `agent/nvclean` `gpu.cpp:180-181` only logged
  0x20/0x24/0x28/0x2c.
- Note: 02 §0 layer B, §3 (window register layout).
- Public source alone: yes. Linux v7.4 `include/uapi/linux/pci_regs.h:148`, `:152`, `:158`, `:159`, decode
  `drivers/pci/probe.c:429-436`, `:459-466` (registers 0x20, 0x24, 0x28, 0x2C of the Type 1 header; PCIe section number not checkable: the PCIe Base Specification is PCI-SIG members only).
- Carried by: #334.

**#334-5. BAR1 reach clipped to the CPU's physical address width (CPUID 0x80000008)** — POSSIBLE (not stated).
- Where: `NVC/src/kext/gpu.cpp:193-206`; commit 6b055bb8; test plan item `NVC/docs/BLACKWELL-TESTS.md:17`.
- Note: 02 §4.1 ("clip it to the CPU's physical address width").
- Public source alone: yes. Intel SDM Vol. 2A, CPUID, Table 3-8, leaf 80000008H EAX bits 07-00 = physical address bits
  (checked on felixcloutier.com/x86/cpuid, Dec 2023 SDM extract; AMD APM not checked). Open point: the same table's note
  says TME-MK reduces the usable bits by IA32_TME_ACTIVATE[35:32]; `gpu.cpp` does not subtract it.
- Carried by: #334.

**#334-6. RM limited to the first 256 MB of BAR1, static BAR1 off by default (`nvc_bar1mb`)** — POSSIBLE (not stated;
our team notes says the static-BAR1 facts were found in NVIDIA's code before the notes; the stated reasons in the code are
the pre-notes B550 report and the tested 256 MB).
- Where: `NVC/src/nvos/gpu.c:302-332` (registry writes at :331-332); `NVC/docs/DESIGN.md:165-174`;
  `NVC/README.md:57`; commit 6b055bb8.
- Note: 02 §0 layer D, §2 (static BAR1, RMForceStaticBar1), §5 "Sizes".
- Public source alone: yes. `[ogkm 620.70.06: src/nvidia/interface/nvrm_registry.h:1250]` (RMBar1ApertureSizeMB),
  `[ogkm 620.70.06: src/nvidia/interface/nvrm_registry.h:1268]` (RMForceStaticBar1),
  `[ogkm 620.70.06: src/nvidia/src/kernel/gpu/bus/kern_bus.c:575]` (the key read when sizing BAR1),
  `[ogkm 620.70.06: src/nvidia/arch/nvalloc/unix/src/registry.c:629]` (RmPackageRegistry, keys sent to GSP).
- Carried by: #334.

**#334-7. Family told by PMC_BOOT_42 architecture/implementation, not by device-ID ranges (Turing excepted)** —
POSSIBLE (not stated; our team notes says found in NVIDIA's code before the notes).
- Where: `NVC/src/nvos/family.c:29`, :93-101, :127-130; hostcheck `NVC/tools/hostcheck.c:101-103`; commit 6b055bb8.
- Note: 01 §1 ("key it on these values ..., not on PCI device-ID ranges").
- Public source alone: yes. `[ogkm 620.70.06: src/common/inc/swref/published/nv_ref.h:152]` (NV_PMC_BOOT_42 0xA00),
  `:156` (IMPLEMENTATION 23:20), `:173` (ARCHITECTURE 29:24), `:189` (ARCHITECTURE_GB200 0x1B).
- Carried by: #334.

**#334-8. GB20x takes gsp_ga10x + ucodes_ga10x** — matches the notes, our team notes says found independently.
- Where: `NVC/src/nvos/firmware.c`, `NVC/tools/fetch_firmware.sh`; commit 6b055bb8.
- Note: 01 §2.
- Public source alone: yes. `[ogkm 620.70.06: kernel-open/common/inc/nv-firmware.h:53]` (FAMILY_GB20X = 9), `:101`
  (GB20X falls through to the ga10x case), `:108` (gsp_ga10x), `:113` (ucodes_ga10x).
- Carried by: #334.

**#334-9. Proposed loader fix: shrink BAR1 to 256 MiB through the Resizable BAR capability before macOS** —
POSSIBLE (not stated; the trigger was our own mock finding, our team notes macOS 27.3 breaks BAR1 >= 2 GiB).
- Where: `NVC/docs/BLACKWELL-TESTS.md:21-35`; `NVC/HANDOFF.md:66-68`; commit 38dd5bd1 (docs only, nothing written in
  xboot).
- Note: 02 §3 (ReBAR mechanics), §4.3 (present a small BAR1 to macOS).
- Public source alone: yes for the mechanics: PCIe Base 6.0 §7.8.6 per ogkm `nvpcie.h:89-92`, `:348`, `:396`; Linux v7.4
  `include/uapi/linux/pci_regs.h:746`, `:1038-1045` (Resizable BAR Extended Capability, ID 0x15;
  control register BAR size field). The need for it rests on our mock test (our team notes).
- Carried by: #334.

## B. Later branches (agent/nvclean-accel and its descendants: fence, scanout, workcount, metal, record, sysmem-maps)

**L-1. Nouveau uAPI semantics instead of an RM passthrough; `AGPU_FEATURE_USER_SUBMIT` reserved** — STATED.
- Where: GPU-INTERFACE.md:23 (sources) and §10 :289-292 (= `NVC/docs/GPU-INTERFACE.md`
  :289 on agent/nvclean-accel, :285 on workcount); feature bit :93; commit 45c962c4 (agent/nvclean-accel).
- Note: 03 §5.2 (Option R, recommended), §5.3 (Option N). The interface goes AGAINST the note's recommendation (owner's
  choice, our team notes); the note influenced the user-submit feature bit kept for later.
- Public source alone: the choice is the owner's. That user-mode submission exists on these GPUs:
  `[ogkm 620.70.06: src/common/sdk/nvidia/inc/class/clc461.h:27]` (TURING_USERMODE_A),
  `[ogkm 620.70.06: src/common/sdk/nvidia/inc/class/clc761.h:27]` (BLACKWELL_USERMODE_A).
- Carried by: agent/nvclean-accel and the GPU interface (shared with the nouveau driver).

**L-2. IOSurfaces stay in system memory in interface 1.0 (resource type 0x80, no VRAM copy)** — STATED.
- Where: GPU-INTERFACE.md §10 :299-300 and §IOSurface :123-128; commit 45c962c4.
- Note: 03 §4.1-4.2 (types 0x80/0xC0, the VRAM device-cache traps).
- Public source alone: no. The traps are field reports and Apple-family behaviour from another clean room (gpu-cleanroom
  spec 13); NVIDIA's code says nothing about it. Later partly reversed by our own measurement: L-9.
- Carried by: GPU interface 1.0 (agent/nvclean-accel onward).

**L-3. One lock per connection, none per device on the submit path** — STATED.
- Where: GPU-INTERFACE.md §10 :301; implementation `NVC/src/kext/gpuclient.cpp` (connection lock, our team notes);
  commit 45c962c4, 16cd0be4.
- Note: 03 §5.4 ("no global lock around RM calls").
- Public source alone: partly: RM takes its own API lock inside the call,
  `[ogkm 620.70.06: src/nvidia/src/kernel/rmapi/alloc_free.c:252]` (rmapiLockAcquire). The speed reason is a field
  report only.
- Carried by: agent/nvclean-accel onward.

**L-4. Export/import by 128-bit token instead of file descriptors (Mach ports possible later)** — POSSIBLE (not
stated; export/import itself was an owner requirement, our team notes).
- Where: GPU-INTERFACE.md §10 "Tokens instead of file descriptors", :121-122; commit 45c962c4, 16cd0be4.
- Note: 03 §5.2 ("the fd ... must become a kernel-checked handle (a Mach port or a kernel table entry)").
- Public source alone: none needed (no fds on IOKit is plain IOKit design); no NVIDIA line.
- Carried by: GPU interface 1.0.

**L-5. IOSurface import: look up by ID in the kernel, wire, wrap the pages as RM OS-descriptor memory, cache per
(surface, process)** — POSSIBLE (not stated).
- Where: GPU-INTERFACE.md :123-128 (BO_FROM_IOSURFACE), :279-281 (`VK_EXT_metal_objects` mapping); page arrays in
  `NVC/src/nvos/accel.c:6`, :471; commit 45c962c4, 16cd0be4.
- Note: 03 §4.3 (OS-descriptor class 0x71, lookup by ID, cache per surface/process, VK_EXT_metal_objects).
- Public source alone: yes for the RM side, `[ogkm 620.70.06: src/common/sdk/nvidia/inc/class/cl0071.h:32]`
  (NV01_MEMORY_SYSTEM_OS_DESCRIPTOR 0x71); the Vulkan structs are the public Khronos VK_EXT_metal_objects spec.
- Carried by: GPU interface 1.0 (BO_FROM_IOSURFACE not implemented yet, GPU-INTERFACE.md:307).

**L-6. Completion: 64-bit host semaphore release + non-stall interrupt per EXEC, woken by RM's non-stall event, with a
2 ms bounded re-check while work is out** — POSSIBLE (not stated). our team notes :81 list the RM facts; the 2 ms
figure equals the note's.
- Where: `NVC/src/nvos/accel.c:1040-1060` (workcount), `NVC/src/kext/gpuclient.cpp:41-45` (33bf77d6; :50-54 on
  workcount); GPU-INTERFACE.md:250; commits 16cd0be4, 33bf77d6.
- Note: 03 §5.1 item 7, §5.4 ("event waits ... bounded, 2 ms per sleep"), §6 (fences).
- Public source alone: yes for the mechanism, `[ogkm 620.70.06: src/common/sdk/nvidia/inc/class/clc46f.h:110]`
  (NON_STALL_INTERRUPT), `:226` (SEM_EXECUTE_PAYLOAD_SIZE_64BIT), `[ogkm 620.70.06: src/common/sdk/nvidia/inc/nvos.h:399]`
  (NV01_EVENT_KERNEL_CALLBACK_EX), `[ogkm 620.70.06: src/common/sdk/nvidia/inc/class/cl2080_notification.h:72]`
  (NV2080_NOTIFIERS_FIFO_EVENT_MTHD). The 2 ms value: no public source (our own choice to bound a lost wakeup,
  gpuclient.cpp comment).
- Carried by: agent/nvclean-accel onward.

**L-7. A killed channel (error notifier) ends only that connection's work: `kIOReturnNoDevice` = device lost** —
POSSIBLE (not stated).
- Where: GPU-INTERFACE.md:158-159, :223; `NVC/src/nvos/accel.c:16`, :95; commit 33bf77d6.
- Note: 03 §6 ("Errors ... VK_ERROR_DEVICE_LOST for the owning process only"), §5.1 item 9.
- Public source alone: yes for the notifier, `[ogkm 620.70.06: src/nvidia/src/kernel/gpu/rc/kernel_rc_notification.c:235]`
  (krcErrorSetNotifier_IMPL); per-process scope is ordinary isolation.
- Carried by: agent/nvclean-accel onward.

**L-8. Doorbell after a WC flush; BAR1 writes before a doorbell need a flush, avoided by keeping pushes/USERD in
system memory (VRAM_MAP clear)** — POSSIBLE (not stated; the doc cites RM).
- Where: GPU-INTERFACE.md:321-322 (commit 17cbb71d, workcount line); mfence/GP_PUT/doorbell order
  `NVC/src/nvos/accel.c:1056-1060` (workcount; bb897e0a/ddd2387c "number stored before the doorbell").
- Note: 02 §7, 03 §5.4 "Doorbell ordering".
- Public source alone: yes, `[ogkm 620.70.06: src/nvidia/src/kernel/gpu/fifo/kernel_fifo.c:4188]`
  (osFlushCpuWriteCombineBuffer before the doorbell), `:4192` ("flush using a BAR1 read before the doorbell").
  Note: the "no CPU maps of video memory" choice itself was the coordinator's option A (our team notes), not the notes.
- Carried by: agent/nvclean-workcount and descendants (interface 1.2).

**L-9. Surface twins: the display pipe shows a VRAM copy of a surface (interface 1.3), reversing L-2 for display
surfaces** — POSSIBLE (not stated); driven by our rounds.
- Where: commit 9a5d8df6, ed370e37 (agent/nvclean-workcount, agent/virtio-twin).
- Note: 03 §4.2 option B, §9 (zero-copy flip of a VRAM-resident surface is the fast path).
- Public source alone: no; ours: `[OURS: our team notes round d10/d11]` (twins 59 fps scroll vs 28-31 the old way).
- Carried by: agent/nvclean-workcount (display pipe/scanout).

**L-10. Display-pipe frames handled on a worker thread that waits for the surface's write fences, not on
WindowServer's thread** — POSSIBLE; the stated source is gpu-cleanroom spec 15 (`NVC/src/kext/surffence.h:1`), which
03 §3 also cites.
- Where: commit ab866471 (agent/nvclean-scanout, workcount); `NVC/src/kext/surffence.h`; GPU-INTERFACE.md :198-208
  (SURFACE_WRITE_FENCE, 1.1, b1cb771f).
- Note: 03 §3 (content readiness, flip worker, never hold WindowServer past a frame).
- Public source alone: the ordering pattern, `[ogkm 620.70.06: kernel-open/nvidia-drm/nvidia-drm-modeset.c:289]`
  (flip held behind the plane fence via dma_fence_add_callback); the Apple-side readiness rule is gpu-cleanroom spec 15.
- Carried by: agent/nvclean-scanout, agent/nvclean-workcount.

**L-11. Flip at the vertical blank on NVKMS's flip event (nvc_pipeflip)** — POSSIBLE (not stated); proven by our round.
- Where: commits 2b9d2827, 5342e52d (agent/nvclean-workcount).
- Note: 03 §3 ("performTransaction on NVIDIA = an NVKMS flip ... completion = flip-done").
- Public source alone: yes, `[ogkm 620.70.06: src/nvidia-modeset/interface/nvkms-api-types.h:191]`
  (NVKMS_EVENT_TYPE_FLIP_OCCURRED); ours: `[OURS: our team notes round d21]` (flip at the blank works on GB206).
- Carried by: agent/nvclean-workcount.

## C. Note content that NVClean does NOT owe to the notes (checked)

- Firmware read from the Data volume with a wait: already on agent/nvclean (`docs/DESIGN.md:52`, `docs/DESCRIPTION.md:136`). (01 §2)
- The B550 + RTX 30 lost-write report: already on agent/nvclean (`docs/DESCRIPTION.md:173`). (02 §0)
- Never moving or resizing a BAR in the driver: already on agent/nvclean (`docs/DESIGN.md:106-107`, two hangs on our
  test PC); NVClean does not follow the note's placement policy. (02 §5)
- Root port window registers read and logged, `_CRS`/MCFG checks, kPEDisableScreen hand-over, registry strings
  parsed with rm_parse_option_string, os_pci_init_handle: already on agent/nvclean. (02 §3, 03 §2, 04 §1-2)
- `nvc_settle` (0637e185) is a pause before WindowServer's first open for card rounds (our team notes round r1), not
  the note's pre-bring-up settle delay. (04 §1 step 8)
- Not present in any nvclean branch (grepped): IOKit busy hold (`adjustBusy`), "NVDA" vendor token in a class name,
  async cursor, gamma re-apply, `joinPMtree`, `RmGspTimeoutClassification`, `PreserveVideoMemoryAllocations`,
  `rm_is_supported_pci_device`, `VRAM,totalsize`, NVIDIA DVSEC read. (03 §1-2, §6-7; 04 §1-2)
- The CoreDisplay vendor byte patch on NVClean test disks comes from the Anathema pipeline (2e7f3698, gpu-cleanroom
  spec 05), not from the NVIDIA notes. (03 §1)
