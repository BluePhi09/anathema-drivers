# The GPU user-client interface (AnathemaGPU), version 1.2

Versions: 1.0 (2026-12-18) the first; 1.1 adds SURFACE_WRITE_FENCE (section 6a), proposed by AnathemaNouveau;
1.2 adds the feature bit VRAM_MAP (section 3): clear on NVClean, where the CPU maps system memory only.

Anathema's NVIDIA drivers share one user-space interface. NVClean implements it on NVIDIA's resource manager (Turing
and later); AnathemaNouveau implements it on nvkm (Maxwell and Pascal). One Darwin backend for Mesa's NVK drives both,
and AnathemaMetal runs on NVK. The binding part is the header [`src/uapi/AnathemaGPU.h`](../src/uapi/AnathemaGPU.h):
when this text and the header disagree, the header wins and this text is fixed.

Owner decisions this follows (2026-12-18):
- Turing acceleration on NVClean shapes the interface; Maxwell follows and adapts.
- Timeline sync objects from the first version: wait, signal and query on 64-bit points, export and import across
  processes (MTLSharedEvent, IOSurface sync).
- A version number and a feature query from the first version.
- The semantics of nouveau's uAPI (`include/uapi/drm/nouveau_drm.h`, MIT): buffer objects, VM_INIT/VM_BIND with
  sparse ranges, EXEC with push buffers. A native IOKit user client, IOSurface-aware: no DRM code, no Linux uAPI
  emulation, no file descriptors.

Sources: nouveau's uAPI as Mesa ships it (`include/drm-uapi/nouveau_drm.h`), Mesa NVK's kernel boundary
(`src/nouveau/vulkan/nvkmd/`, Mesa main 41b693e), AnathemaVirtGPU's sync ABI (`AnathemaVirtGPU.h`, destinal
`agent/gpu-metal`), NVIDIA's open modules 620.70.06 (RM objects), the AnathemaNouveau design draft (section 5), and
`nv-cleanroom/spec/03` (facts from a separate team that read another driver; this interface follows the owner's choice
of nouveau semantics instead of that document's RM-passthrough recommendation, see "Choices").

## 1. Finding, opening, versioning

- The driver publishes the property `AnathemaGPUInterface` (the ABI major, a number) on the service that takes the user
  client: NVClean's `NVCleanGPU`, AnathemaNouveau's `AnathemaNouveauGPU`. It appears only once the GPU can take clients.
- User space matches on that property, `IOServiceOpen(type = AGPU_CLIENT_TYPE = 0x4e564b00)`. Allowed: root,
  WindowServer's user (88) and the console user's tasks (as AnathemaVirtGPU). Others get `kIOReturnNotPrivileged`.
- The driver may limit connections, and what a program takes through all of its connections: `kIOReturnNoResources` (NVClean's limits: README, "Before anyone else runs it").
- First calls, always: `GETPARAM(ABI_VERSION)` and `GETPARAM(FEATURES)`.
  - `ABI_VERSION` = major 31:16, minor 15:0. A different **major** is incompatible: user space must not go on.
  - A **minor** bump only adds: selectors, GETPARAM parameters, feature bits, fields at the end of a structure.
  - **Feature bits** say what works on this device with this driver. User space tests bits, never the driver, the
    chip or the minor version. Bits are never reused. A call whose bit is clear returns `kIOReturnUnsupported`.
- Structures grow only at their end. The kernel takes the size from the call: an older, shorter structure is accepted
  with the rest zero; a longer one than the kernel knows is refused (`kIOReturnBadArgument`). Every structure is at
  its first size in 1.0.
- One connection is one device context, what a DRM file is on Linux: its handles (u32, 0 is never valid), VA space,
  channels and sync objects are its own. Closing it, or its task dying, ends its channels (work in flight finishes,
  bounded, or the channel is killed), unmaps its VA space and frees everything.

## 2. Calls

`in`/`out`: scalar arguments of `IOConnectCallMethod`; `struct`: structure arguments. Pointers inside structures are
addresses in the caller's task. Numbers follow nouveau's ioctl numbers where one exists, AnathemaVirtGPU's for the
sync block.

| Sel | Call | Arguments | nouveau / Linux equivalent |
|---|---|---|---|
| 0x00 | GETPARAM | in: param; out: value | `DRM_NOUVEAU_GETPARAM` |
| 0x02 | CHANNEL_ALLOC | struct in/out `agpu_channel_alloc` | `DRM_NOUVEAU_CHANNEL_ALLOC` |
| 0x03 | CHANNEL_FREE | in: channel | `DRM_NOUVEAU_CHANNEL_FREE` |
| 0x07 | DEVICE_INFO | struct out `agpu_device_info` | NVIF `NV_DEVICE_V0_INFO` |
| 0x08 | CLASS_LIST | in: engine mask; struct out `u32 classes[]` | NVIF SCLASS on a channel |
| 0x0a | SYNC_CREATE | in: initial value; out: handle | `DRM_IOCTL_SYNCOBJ_CREATE` (+ timeline signal) |
| 0x0b | SYNC_DESTROY | in: handle | `SYNCOBJ_DESTROY` |
| 0x0c | SYNC_SIGNAL | struct in `agpu_sync_point[n]` | `SYNCOBJ_SIGNAL` / `TIMELINE_SIGNAL` |
| 0x0d | SYNC_QUERY | struct in `u32 handles[n]`; struct out `u64 values[n]` | `SYNCOBJ_QUERY` |
| 0x0e | SYNC_RESET | struct in `u32 handles[n]` | `SYNCOBJ_RESET` |
| 0x0f | SYNC_WAIT | struct in `agpu_sync_wait` + `agpu_sync_point[n]`; out: index | `SYNCOBJ_WAIT` / `TIMELINE_WAIT` |
| 0x10 | VM_INIT | struct in `agpu_vm_init` | `DRM_NOUVEAU_VM_INIT` |
| 0x11 | VM_BIND | struct in `agpu_vm_bind` | `DRM_NOUVEAU_VM_BIND` |
| 0x12 | EXEC | struct in `agpu_exec` | `DRM_NOUVEAU_EXEC` |
| 0x13 | GET_ZCULL_INFO | struct out `agpu_zcull_info` | `DRM_NOUVEAU_GET_ZCULL_INFO` |
| 0x20 | SYNC_TRANSFER | struct in `agpu_sync_transfer` | `SYNCOBJ_TRANSFER` |
| 0x21 | SYNC_EXPORT | in: handle; struct out `agpu_token` | `SYNCOBJ_HANDLE_TO_FD` (opaque) |
| 0x22 | SYNC_IMPORT | struct in `agpu_token`; out: handle | `SYNCOBJ_FD_TO_HANDLE` (opaque) |
| 0x40 | BO_NEW | struct in/out `agpu_bo_new` | `DRM_NOUVEAU_GEM_NEW` |
| 0x42 | BO_CPU_PREP | in: handle, flags | `DRM_NOUVEAU_GEM_CPU_PREP` |
| 0x44 | BO_INFO | in: handle; struct out `agpu_bo_info` | `DRM_NOUVEAU_GEM_INFO` |
| 0x45 | BO_CLOSE | in: handle | `GEM_CLOSE` |
| 0x46 | BO_EXPORT | in: handle; struct out `agpu_token` | `PRIME_HANDLE_TO_FD` |
| 0x47 | BO_IMPORT | struct in `agpu_token`; struct out `agpu_bo_info` | `PRIME_FD_TO_HANDLE` |
| 0x48 | BO_FROM_IOSURFACE | struct in `agpu_bo_from_iosurface`; struct out `agpu_bo_info` | (none) |
| 0x49 | BO_FROM_USER | struct in `agpu_bo_from_user`; struct out `agpu_bo_info` | (none: `VK_EXT_external_memory_host`) |
| 0x4a | SURFACE_WRITE_FENCE (1.1) | struct in `agpu_surface_write_fence[n]`, 1 <= n <= SYNC_MAX | (none: implicit sync of dma-bufs) |
| map | CPU mapping | `IOConnectMapMemory64(type = map_handle)`; `kIOMapFixedAddress` for placed maps | `mmap(fd, map_handle)` |

### GETPARAM
1-0xff have nouveau's meanings: PCI_VENDOR 3, PCI_DEVICE 4, BUS_TYPE 5, FB_SIZE 8, CHIPSET_ID 11 (`PMC_BOOT_0`
29:20: TU116 0x168, GB206 0x1b6), GRAPH_UNITS 13 (GPCs 7:0, TPCs 23:8), PTIMER_TIME 14, EXEC_PUSH_MAX 17,
VRAM_BAR_SIZE 18, VRAM_USED 19, HAS_VMA_TILEMODE 20. Ours from 0x100: ABI_VERSION, FEATURES, DRIVER (1 NVClean,
2 AnathemaNouveau), VA_KERNEL_START (lowest `kernel_managed_addr` VM_INIT takes), VA_BITS, BIND_ALIGN (4096),
GPFIFO_ENTRIES, SYNC_MAX (256 waits or signals per call), BIND_OPS_MAX (4096); 1.1: SURFACE_FENCE_BUDGET_NS
(0x109, how long the display waits for a frame's write fences) and SURFACE_FENCE_PENALTY_NS (0x10a, how long a late
writer is then not waited for).

### Feature bits (`AGPU_FEATURE_*`)
SPARSE, ASYNC_BIND, TILED (= HAS_VMA_TILEMODE), COMPRESSION, MAP_FIXED, VRAM_USED, ZCULL, COPY_QUEUE (CE runlist
channels), VIDEO (NVDEC runlist), SYNC_TIMELINE (always), SYNC_EXPORT, SYNC_TRANSFER, WAIT_SUBMITTED, BO_EXPORT,
IOSURFACE, USER_MEMORY, EXEC (channels and EXEC work), USER_SUBMIT (reserved: user-mode GPFIFO and doorbell maps),
SURFACE_WRITE_FENCE (1.1, bit 18: whenever this driver's display shows an IOSurface it first waits for its write
fences), VRAM_MAP (1.2, bit 19: this connection may map video memory for the CPU, section 3).

## 3. Memory

- **BO_NEW** (`drm_nouveau_gem_new`): `domain` VRAM and/or GART (system memory), MAPPABLE, NO_SHARE; `tile_mode`;
  `tile_flags` with the PTE kind in 15:8; `align` (power of two). VRAM|GART takes VRAM and falls back to system memory
  only when VRAM is full, as nouveau. With MAPPABLE and no VRAM_MAP bit the buffer is in system memory, and VRAM|MAPPABLE
  without GART is refused (`kIOReturnUnsupported`). Out: `handle`, final `domain` (read it: it says where the buffer
  is), `size` (page-rounded), `map_handle` (a number of its own, never that of a later buffer under the same handle; 0 if not mappable). There is no eviction: VRAM is allocated or refused (`kIOReturnNoResources`). "Full" is
  also the caller's limit, so VRAM|GART then falls back too.
- **CPU mapping**: `IOConnectMapMemory64(connection, map_handle, task, &addr, &size, options)`. System memory is
  mapped cached. VRAM is mapped (through BAR1, write-combined) only if the feature bit VRAM_MAP is set; otherwise its
  `map_handle` is 0, VRAM_BAR_SIZE and `vram_bar_size` are 0, and the CPU reaches it through copies by the GPU. With MAP_FIXED, `kIOMapFixedAddress` places it (`VK_EXT_map_memory_placed`). Overmap (replacing a
  mapping with PROT_NONE) is not offered in 1.0. Unmap with `IOConnectUnmapMemory64`.
  One mapping per buffer per program: IOKit gives every map of a buffer in one task the same mapping (`kIOMapUnique` is not
  among the options a program may pass), and `IOConnectUnmapMemory64` takes it whatever address it is given, also from under
  another thread. Map a buffer once and share the address between threads, as libdrm's `bo->map`.
- **BO_CLOSE** drops the handle. The memory is freed when no VA mapping and no CPU mapping of it remains (as GEM with
  VM_BIND). Unmap before closing: `IOConnectUnmapMemory64` finds a mapping by its handle, so one left over stays, with its
  memory, until the connection's port is gone.
- **Why VRAM_MAP is clear on NVClean.** A CPU mapping of video memory shows a range of BAR1, not pages of its own: when
  the buffer is freed, the range shows the next one, maybe another program's. A driver can hold a buffer while IOKit
  still has a mapping of it, but a program can copy a mapping (`mach_vm_remap`), and nothing tells a driver when the last
  copy is gone. A system memory buffer has a VM object of its own, which every mapping and copy keeps alive, so it has no
  such problem. (From XNU's source, xnu-12377.121.6: `kernel_memory_allocate` without `KMA_KOBJECT`.) **A driver that sets
  VRAM_MAP has to solve this first.** The bit is per connection, so that it could later be set for root and WindowServer
  only, if copying turns out to cost too much.
- **BO_CPU_PREP**: with VM_BIND the kernel does not know which BOs a job uses (nouveau is the same), so it returns at
  once; NVK never calls it. Kept for completeness.
- **Export/import**: BO_EXPORT returns a token: 16 random bytes naming the object for any connection of any task while
  the object lives. BO_IMPORT in another connection returns a handle to the same memory. Tokens are capabilities:
  whoever has the bytes may import, so pass them only to whom you would pass a dma-buf fd. NO_SHARE BOs refuse export.
- **IOSurface**: BO_FROM_IOSURFACE `{surface_id, plane}` looks the surface up in the kernel (`IOSurfaceRoot`), refuses
  non-linear or compressed planes (`IOSurface::getPlaneAddressFormat`/`getCompressionTypeOfPlane` non-zero), wires its
  pages and wraps them as system memory (RM: an OS page-array descriptor; nvkm: host memory). The import is cached per
  (surface ID, trace ID) and per connection and released one second after its last use. Surfaces stay in system
  memory in 1.0 (IOAccelerator resource type 0x80): the GPU reads and writes them over PCIe and no VRAM copy has to be
  kept coherent. BO_FROM_USER `{address, size}` wraps a page-aligned range of the caller's memory the same way.

## 4. GPU virtual memory

- **VM_INIT** `{kernel_managed_addr, kernel_managed_size}` (nouveau's struct and rule): must come first; BO_NEW,
  VM_BIND and CHANNEL_ALLOC before it return `kIOReturnNotReady`. User space manages `[0, kernel_managed_addr)`
  itself (NVK: a heap from 4 KiB and a replay heap up to 2^39); the kernel puts channel memory in the kernel range.
  NVK passes `1 << 39, 1 << 39`.
- **VM_BIND** (`drm_nouveau_vm_bind`): `op_count` ops of `agpu_vm_bind_op` `{op, flags, handle, addr, bo_offset,
  range}`, all 4 KiB aligned. On NVClean no card has passed this yet (README): until one has, use 64 KiB aligned addresses, offsets and
  ranges, and for 2 MiB or more a 2 MiB aligned address with the rest of the last 2 MiB left free.
  - MAP with a handle: map that BO range at `addr`; the PTE kind is the low byte of `flags`. Overlapping an existing
    mapping is refused (`kIOReturnExclusiveAccess`).
  - MAP with `AGPU_VM_BIND_SPARSE` (no handle): make `[addr, addr+range)` a sparse range: unmapped pages read zero and
    drop writes instead of faulting. Later MAPs inside it fill it; UNMAPs inside it make the pages sparse again.
  - UNMAP: unmap whatever is mapped in the range (parts of mappings are cut, the rest stays mapped); with SPARSE it also
    removes the sparse range.
  - Without `RUN_ASYNC`: done when the call returns; waits and signals are refused. With `RUN_ASYNC`: the ops run after
    every wait is reached, in order with this connection's other binds, then the signals are set. (NVClean 1.0 runs
    them in the calling thread; a bind worker can take them later without a change to the interface.)

## 5. Channels and submission

- **CHANNEL_ALLOC** (`drm_nouveau_channel_alloc`): `tt_ctxdma_handle` picks the runlist (`AGPU_ENGINE_RUNLIST_GR`,
  `_CE`, `_NVDEC`: nouveau's `NOUVEAU_FIFO_ENGINE_*`). `subchan[i] = {handle, grclass}`: the kernel makes an engine
  object of each class (from CLASS_LIST) and, when `handle` is 0-7, binds it to that subchannel with SET_OBJECT in the
  channel's prologue (NVK sets 3D and compute itself but expects copy on subchannel 4). Out: `channel`.
- **EXEC** (`drm_nouveau_exec`): `push[i] = {va, va_len, flags}` become GPFIFO entries in order (`va_len` 4-aligned,
  under 2^23; NO_PREFETCH sets the entry's SYNC_WAIT). The kernel appends its own completion release. Waits
  (`agpu_sync`: binary, or timeline at `timeline_value`) are reached before the pushes reach the GPU; signals are set
  when the GPU has finished this EXEC's work. The call does not wait for the GPU. Limits: EXEC_PUSH_MAX pushes,
  SYNC_MAX waits and signals; a full ring makes the call wait for room. A dead channel (GPU error, device lost):
  `kIOReturnNoDevice` = `VK_ERROR_DEVICE_LOST`, for this connection only.
- **Waits inside EXEC**: NVK's submit thread only passes waits whose fences exist already. The kernel resolves them
  before writing the GPFIFO entries: version 1.0 sleeps on the CPU; later, waits on this device's own channels become
  GPU semaphore acquires, invisibly to user space.
  An object that came from another program, or hears from one through a transfer, holds the call for a second at most if no submitted work has promised
  the point, for ten else; then the point counts as reached. The same for an asynchronous VM_BIND. A program's own objects hold it as long as it takes.

## 6. Sync objects

- A sync object is a 64-bit counter that only goes up. A binary sync object is one used at point 1 and reset to 0;
  there is no separate binary type (Mesa's `vk_sync_timeline` treats binary the same way).
- Signalled by: SYNC_SIGNAL (the CPU), an EXEC signal (the GPU finishing that job), an async VM_BIND signal, SYNC_TRANSFER.
- **SYNC_WAIT** `{timeout_ns (relative; 0 polls; UINT64_MAX for ever), flags, count}` + points: any (default) or all
  (`AGPU_SYNC_WAIT_ALL`). With `AGPU_SYNC_WAIT_SUBMITTED` it waits only until a signal is known to come for each point
  (an EXEC or bind was submitted with it, or it is reached): DRM's WAIT_FOR_SUBMIT/WAIT_AVAILABLE, which Mesa's
  assisted timelines use. Returns the index of a reached point. `kIOReturnTimeout`; `kIOReturnAborted` when the thread
  is interrupted (the task is being killed): retry.
- **SYNC_TRANSFER** `{src_handle, dst_handle, src_point, dst_point}`: when src reaches src_point, dst goes to dst_point.
  A point 0 means the binary point: dst_point 0 resets dst first and then signals it at 1. This is what Mesa's
  `copy_sync_payloads` and binary/timeline conversions need.
  Refused with `kIOReturnNoResources`: more than 64 pending from one source, and one that leads back to its source through other
  pending transfers (a ring could never be freed; more than 1024 objects behind the destination count as one).
- **SYNC_EXPORT / SYNC_IMPORT**: tokens as for BOs. The token stays valid while any connection holds the object.
  This is how MTLSharedEvent crosses processes. There is no sync_file: Mesa's sync_file paths are compiled out on
  Darwin, and a sync_file export is a transfer into a fresh exported object.
- **AnathemaVirtGPU**: SYNC_CREATE..SYNC_WAIT have its selectors (10-15), structures (`anvgpu_sync_point`,
  `anvgpu_sync_wait`) and meaning, so AnathemaMetal's sync code runs unchanged on every GPU; the 1.0 additions are
  WAIT_SUBMITTED, TRANSFER, EXPORT and IMPORT.
- Waiters sleep on the completion event; nobody polls in user space. (NVClean 1.0 learns completions from a kernel
  thread that reads each busy channel's completion value every millisecond while work is out; RM's non-stall
  completion event replaces it, with no change here.)
- A RESET does not touch what was submitted before it: an EXEC wait, an EXEC signal or a VM_BIND already accepted keeps the
  point it was given. Mesa resets a binary semaphore right after the submission that waits for it. NVClean meets this because
  EXEC and VM_BIND wait in the calling thread; a driver that hands waits to the GPU or to a worker must take the point along.
  A pending SYNC_TRANSFER is different: resetting its source or destination drops it, so wait before the reset.

## 6a. Surface write fences (1.1)

The accelerator family waits for a display plane's last-write event before it performs a transaction, but only its
own channels arm those events, and CoreDisplay passes no fence with a transaction. So the producer tells the kernel
which GPU work writes which IOSurface: SURFACE_WRITE_FENCE `{surface_id, plane (0), sync}` says the writes are done
when that sync point is reached (handle 0: forget this connection's fences on the surface). The display takes a
snapshot of the surface's fences when it is handed a plane and waits for them on its own worker, bounded by
SURFACE_FENCE_BUDGET_NS; after that the frame is shown as it is and the late writers are not waited for for
SURFACE_FENCE_PENALTY_NS. Up to 4 writers (sync objects) per surface, a later point on a listed sync replaces the
earlier one; entries go when reached, cleared, at close, after 5 s, or when the surface ID is reused. Limits: 4096
surfaces per device, 1024 writer entries per connection (`kIOReturnNoResources`). All entries are checked before any is
set. The registry (`src/kext/surffence.cpp`, shared with AnathemaNouveau) holds sync references only, never pages, so a
wrong or hostile entry can delay a frame by one budget at most.

Decisions on the proposal's open points: a separate call rather than an array in EXEC (it also covers writes signalled
by VM_BIND, SYNC_SIGNAL and imported syncs); budget and penalty readable as parameters; no WAIT_SUBMITTED-style rule
(a fence may be set before the EXEC that signals it). Where the driver can look IOSurfaces up, the surface must be one
the caller's task can look up (as BO_FROM_IOSURFACE); otherwise the open rules (section 1) are the check.
NVClean sets the bit: its display shows no IOSurface yet, so nothing waits yet, and AnathemaGA on NVClean will read the
same registry.

## 7. Errors

| IOReturn | When | errno it replaces |
|---|---|---|
| `kIOReturnBadArgument` | bad sizes, alignment, flags, counts; unknown selector or parameter | EINVAL |
| `kIOReturnNotFound` | a handle or token that names nothing | ENOENT |
| `kIOReturnNoMemory` | kernel memory | ENOMEM |
| `kIOReturnNoResources` | VRAM, VA or channels exhausted; a limit of the program's or of all programs reached; a SYNC_TRANSFER too many (section 6) | ENOSPC |
| `kIOReturnExclusiveAccess` | VM_BIND MAP over a mapping | EEXIST |
| `kIOReturnNotReady` | before VM_INIT; GPU not up yet | ENOSYS (nouveau's VM_INIT rule) |
| `kIOReturnUnsupported` | the call's feature bit is clear; BO_NEW of VRAM with MAPPABLE, or a map of VRAM, without VRAM_MAP | EOPNOTSUPP |
| `kIOReturnNoDevice` | channel dead, device lost, GPU gone | ENODEV |
| `kIOReturnTimeout` | a wait ran out | ETIME |
| `kIOReturnAborted` | interrupted wait | EINTR |
| `kIOReturnBusy` | BO_CPU_PREP with NOWAIT on a busy BO | EBUSY |
| `kIOReturnNotPrivileged` | not root, 88 or the console user (NVClean with `nvc_gpuclient=0`: not root or 88) | EACCES |
| `kIOReturnIOError` | the driver's lower layer refused (logged with its status) | EIO |

A failed call changes nothing it did not report (VM_BIND: ops before the failing one stay done, as nouveau).

## 8. NVK's calls and this interface

| NVK (Linux) | here | NVClean (RM) | AnathemaNouveau (nvkm) |
|---|---|---|---|
| open render node, `drmGetVersion` (>= 1.3.1) | match `AnathemaGPUInterface`, `IOServiceOpen`, ABI_VERSION | one RM client per connection, user privilege | client state |
| `VM_INIT {1<<39, 1<<39}` (mandatory) | VM_INIT | `FERMI_VASPACE_A`, 64K big pages | `nvkm_uvmm` raw |
| NVIF `NV_DEVICE_V0_INFO` | DEVICE_INFO | PCI ids, `PMC_BOOT_0`, FB info, GR masks | `nvkm_device` |
| GETPARAM 4, 13, 14, 17, 18, 19, 20 | GETPARAM | `NV2080_CTRL_CMD_GR_GET_GPC/TPC_MASK`, `TIMER_GET_TIME`, `FB_GET_INFO_V2` | nvkm |
| `GET_ZCULL_INFO` | GET_ZCULL_INFO | `NV2080_CTRL_CMD_GR_GET_ZCULL_INFO` | gr |
| `CHANNEL_ALLOC` + NVIF SCLASS + NVIF NEW per class | CLASS_LIST, CHANNEL_ALLOC with `subchan[]` | `TURING_CHANNEL_GPFIFO_A` + engine objects + `GPFIFO_SCHEDULE` + work-submit token | fifo channel + objects |
| `CHANNEL_FREE` | CHANNEL_FREE | RM free after idle | nvkm |
| `GEM_NEW` (domain, tile_flags kind, tile_mode, align) | BO_NEW | `NV01_MEMORY_LOCAL_USER`; system memory: wired pages as `NV01_MEMORY_SYSTEM_OS_DESCRIPTOR` (page array) | `nvkm_ram` / host memory |
| `mmap(map_handle)` (+ `MAP_FIXED`) | `IOConnectMapMemory64` (+ `kIOMapFixedAddress`) | the buffer's own pages; VRAM: refused (no VRAM_MAP) | BAR1 window / pages |
| `GEM_INFO` (import) | BO_INFO | | |
| `GEM_CLOSE` | BO_CLOSE | RM free after the last unmap | |
| PRIME fd export/import | BO_EXPORT / BO_IMPORT (tokens) | `DUP_OBJECT` into the importer's client | same nvkm object |
| (none) | BO_FROM_IOSURFACE, BO_FROM_USER | page array of the wired surface/range | host memory |
| `VM_BIND` MAP/UNMAP, SPARSE, RUN_ASYNC + syncs | VM_BIND | `NV50_MEMORY_VIRTUAL` (sparse: `VIRTUAL|SPARSE`) + `NV04_MAP_MEMORY_DMA` fixed offset, kind override; unmap returns sparse pages | raw VMM ops |
| `EXEC {push[], wait[], sig[]}` | EXEC | GPFIFO entries + kernel push: 64-bit host semaphore release, non-stall interrupt; GP_PUT; doorbell (`NOTIFY_CHANNEL_PENDING` with the work-submit token) | GPFIFO + GP_PUT |
| syncobj create/destroy/signal/timeline_signal/reset/query/wait/timeline_wait (WAIT_FOR_SUBMIT, WAIT_AVAILABLE)/transfer | SYNC_* | shared kit (`gpusync`) | shared kit |
| syncobj `HANDLE_TO_FD`/`FD_TO_HANDLE` | SYNC_EXPORT / SYNC_IMPORT | shared kit | shared kit |
| `GEM_CPU_PREP` (never called) | BO_CPU_PREP | | |
| `GEM_PUSHBUF` (old path) | not offered | | |

## 9. The NVK Darwin backend (plan; written after the kernel side runs)

NVK already hides its kernel behind `nvkmd` (`src/nouveau/vulkan/nvkmd/nvkmd.h`): pdev, dev, mem, va, ctx function
tables. The nouveau backend is `nvkmd/nouveau/*` + `src/nouveau/winsys/*`, about 1500 lines.

1. `nvkmd/darwin/`: a copy of `nvkmd/nouveau` + the winsys parts it uses, with every `drmCommand*`/`mmap` replaced by
   the calls above. Structures are copied field for field (same layouts, checked by `tools/hostcheck.c`).
   - pdev: IOKit matching instead of `drmDevice`; `kmd_info`: `has_dma_buf` false (BO tokens are a Darwin external
     memory handle type later), `has_get_vram_used` from VRAM_USED, `has_alloc_tiled` from TILED, `has_map_fixed` from
     MAP_FIXED, `has_overmap` false, `has_compression` from COMPRESSION. `drm.render_dev/primary_dev` 0
     (`VK_EXT_physical_device_drm` off). `get_drm_fd`/`get_drm_primary_fd` NULL.
   - dev/mem/va/ctx: as `nvkmd_nouveau`, over BO_NEW/BO_CLOSE/map, VM_BIND (sync for `bind_mem`/sparse alloc, async
     for the bind context), CHANNEL_ALLOC + CLASS_LIST, EXEC.
   - memory types without VRAM_MAP: NVK puts command pools, descriptor sets and its event heap in `NVKMD_MEM_LOCAL` memory
     that it maps. The backend asks for `LOCAL | CAN_MAP` as GART | MAPPABLE, so those live in system memory, and
     `nvk_physical_device.c` must not offer its DEVICE_LOCAL | HOST_VISIBLE type (it does so even with a window of 0).
     Shader uploads go through the queue when the window is smaller than VRAM, which 0 is.
2. Sync: a `util_sync_provider` (`src/util/u_sync_provider.h`) over SYNC_* (create, destroy, signal,
   timeline_signal, reset, query, wait/timeline_wait with WAIT_FOR_SUBMIT/AVAILABLE, transfer), with `handle_to_fd`/
   `fd_to_handle` and sync_file left out. `vk_drm_syncobj_get_type_from_provider()` then gives NVK its sync type and
   the runtime's assisted timelines work unchanged.
3. Enumeration: `nvkmd_try_create_pdev_for_iokit()` wired to the instance's enumerate hook instead of
   `try_create_for_drm`.
4. External memory and semaphores for AnathemaMetal: `VK_EXT_metal_objects` (`VkImportMetalIOSurfaceInfoEXT` ->
   BO_FROM_IOSURFACE; `VkExportMetalSharedEventInfoEXT`/`VkImportMetalSharedEventInfoEXT` -> SYNC_EXPORT/IMPORT
   tokens) and `VK_EXT_external_memory_host` -> BO_FROM_USER.
5. WSI: AnathemaMetal presents through IOSurfaces; NVK's WSI is compiled out as in the Venus port
   (`tools/m27/virtio3d/mesa`).
6. Test first against `src/nouveau/drm-shim/nouveau_noop.c`'s answers (the smallest model of the contract), then on the
   mock (sync calls only) and on a GTX 1650.

## 10. Choices, and why

- **Nouveau semantics over an RM passthrough.** nv-cleanroom/spec/03 recommends exposing RM's own API to user space
  (Option R): user-mode submission, RM's memory model, no second API layer. The owner chose one interface for both
  drivers instead, so that one NVK backend serves Maxwell (no RM) and Turing+ (RM). The cost is a kernel call per
  EXEC on NVClean too; `AGPU_FEATURE_USER_SUBMIT` keeps room for mapping the GPFIFO, USERD and doorbell later.
- **User privilege for RM objects.** NVIDIA's kernel RM API makes privileged objects; a privileged GPFIFO channel would
  run a user's pushbuffers with privileged host methods. NVClean allocates each connection's RM client and everything
  under it at user privilege (`src/rm/accel_rm.c`, as Linux's ioctl path does), never USER_ROOT, which RM treats as
  admin. Only the kernel's own CPU mappings (a channel's block and error notifier) use the kernel path.
- **Tokens instead of file descriptors.** No fds on IOKit. A 128-bit random token is a capability like an fd number
  that cannot be guessed; Mach ports could replace it in a minor version (a new selector).
- **System memory for IOSurfaces in 1.0.** spec/03 4.2: a VRAM device cache needs stable VRAM identity across page
  off/on, CPU locks that wait for GPU writes and sleep handling. Measure first.
- **One lock per connection, none per device on the submit path** (spec/03 5.4).

## 11. Status in NVClean (branch agent/nvclean-accel)

On a card (GB206, in a VM) the
smoke test passes: buffers, bindings, sparse ranges, a compute program, a 3D clear, tiled copies, a full ring, two channels, two
programs and the completion event, one short run of each engine test (docs/VFIO-TESTPLAN.md). Nothing has been drawn yet. Done: the user client (all calls above except BO_EXPORT/IMPORT, BO_FROM_IOSURFACE,
BO_FROM_USER: `kIOReturnUnsupported`, feature bits clear), sync objects with transfer, export/import and
wait-submitted (`src/kext/gpusync.cpp`, driver-neutral), RM backend (`src/nvos/accel.c`): user-privilege RM client,
VA space, VRAM and system-memory BOs, CPU maps of system memory, VM_BIND incl. sparse, GR channels with engine objects, EXEC with a
kernel completion release, doorbell.
- **Families** (`family.c`, checked by `tools/hostcheck.c`): Turing (TURING_CHANNEL_GPFIFO_A 0xc46f, doorbell BAR0
  0xBB0090, 64-bit release; one boot on a GTX 1650) and Blackwell GB20x (BLACKWELL_CHANNEL_GPFIFO_B 0xca6f, doorbell BAR0 0xBB0090, 32-bit release
  widened by the kernel because clca6f.h publishes only the 32-bit payload). Engine classes come from RM's class list
  (GB20x: BLACKWELL_B 0xce97, BLACKWELL_COMPUTE_B 0xcec0, BLACKWELL_DMA_COPY_B 0xcab5, FERMI_TWOD_A). Ampere/Ada:
  AMPERE_CHANNEL_GPFIFO_A 0xc56f, otherwise as Turing; run on a GA107. Ada's 3D is 0xc997 and its compute 0xc9c0; no Ada card has run. Blackwell's USERD has no GP_GET: how far the ring was read follows
  from completions. Host NON_STALL_INTERRUPT at 0x20, as nvidia-push uses it on Blackwell; seen on GB206.
- **Turing's channels have run in one boot** (TU116, build a5ccea33a663, `nvc_gputest=1`: semaphore, copies, compute), and through the user client in another (build 0115a4f4c01d, `agpu-smoke` basics, limits, speed). Their doorbell (RM rings 0xBB0090 there too, `gpuGetRegBaseOffset_TU102`), `snoop` and
  `ce_partner` follow the rules GB206 confirmed; `FAMILY=turing`, `FAMILY=ampere` and `FAMILY=ada` run the host test over a model of such a card.
  The comparison with RM's doorbell in CHANNEL_ALLOC is made on every family. Each Turing value has its public source in
  [SOURCES.md](SOURCES.md). The compute program exists for 0xc5c0, 0xc7c0, 0xc9c0 and 0xcec0 (`tools/agpu-shader.h`).
- **The driver's own test** (`nvc_gputest=1`, `src/nvos/gputest.c`, README "The GPU test") uses this backend without the user client:
  channel, semaphore, copies, compute. `nvc_gputest=3` adds a 3D clear, copies in blocks, a full ring, two channels, large copies and
  100 repeats, and with `nvc_gputest_fault=1` an MMU fault. `tools/gputestcheck.c` runs both over the host model.
- **Handles and threads.** Any object may lose its handle while another thread's call uses it. That call works or is refused (`kIOReturnNotFound`, and for an EXEC on a channel
  freed under it `kIOReturnNoDevice`); the object goes with its last user. `agpu-smoke --race` tries it for channels, buffers and sync objects.
- **CPU writes through BAR1 before a doorbell** need a flush on Hopper and later (RM reads BAR1 or sends a barrier first,
  `kfifoUpdateUsermodeDoorbell`). Without VRAM_MAP there are none: pushes are in system memory. Setting the bit needs it.
- **What ran on a card is 1.2**, build 326bdddb99c2 on GB206. A killed channel and its waiter were seen on the version before it.
- **Completion**: RM's non-stall event (`NV01_EVENT_KERNEL_CALLBACK_EX`, `NV2080_NOTIFIERS_FIFO_EVENT_MTHD`) wakes the
  completion thread; a 2 ms fallback while work is out.
- **Channel errors**: the channel's error notifier (status 0xffff, Xid in info32) is read with every completion check;
  a killed channel signals every point bound to it and its next EXEC returns `kIOReturnNoDevice`.
- Under `nvc_mock=1` the user client opens with parameters and syncs only.
Next: repeats, the fault test, then compute and 3D on a card (docs/VFIO-TESTPLAN.md); GPU-side waits; copy runlist;
exports and IOSurface import.
