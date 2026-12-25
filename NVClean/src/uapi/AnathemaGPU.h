/*
 * AnathemaGPU.h: the GPU user-client interface shared by Anathema's NVIDIA drivers (NVClean on NVIDIA's resource
 * manager, AnathemaNouveau on nvkm), as user space (Mesa NVK's Darwin backend, AnathemaMetal, tests) sees it.
 * The specification is docs/GPU-INTERFACE.md next to this driver; this header is its binding part.
 *
 * Shape: the semantics of nouveau's DRM uAPI (Linux include/uapi/drm/nouveau_drm.h, as Mesa ships it in
 * include/drm-uapi/nouveau_drm.h, MIT): buffer objects, VM_INIT/VM_BIND with sparse ranges, EXEC with push buffers,
 * timeline sync objects. The structures are laid out field for field like nouveau's where one exists, so NVK's
 * nouveau backend copies arguments instead of translating them, and selectors carry nouveau's ioctl numbers where one
 * exists. It is a native IOKit user client: no DRM, no file descriptors. The sync block keeps the selectors, structures
 * and meaning of AnathemaVirtGPU's (ANVGPU_SYNC_*), so AnathemaMetal's MTLSharedEvent code runs on every GPU.
 *
 * Plain C, no kernel or IOKit types: the kernel, Mesa and tests include it. MIT licence, like the rest of Anathema.
 */
#ifndef ANATHEMA_GPU_H
#define ANATHEMA_GPU_H

#include <stdint.h>

/* ---- finding and opening the device ------------------------------------------------------------------------------
 * Every driver that implements this interface publishes, on the IOService that takes the user client (NVClean:
 * NVCleanGPU; AnathemaNouveau: AnathemaNouveauGPU), the property AGPU_SERVICE_PROPERTY with the ABI major version as
 * a number. User space matches on that property (IOServiceMatching(any) + property match), opens user-client type
 * AGPU_CLIENT_TYPE, and calls GETPARAM(AGPU_PARAM_ABI_VERSION) and GETPARAM(AGPU_PARAM_FEATURES) before anything
 * else. One connection is what a DRM file is on Linux: its handles, VM, channels and syncs are its own and are
 * destroyed when it closes or its task dies. */
#define AGPU_SERVICE_PROPERTY "AnathemaGPUInterface"
#define AGPU_CLIENT_TYPE 0x4e564b00u            /* 'NVK\0' */

#define AGPU_ABI_MAJOR 1                        /* an incompatible change bumps it; user space refuses another major */
#define AGPU_ABI_MINOR 5                        /* additions only: selectors, parameters, feature bits, struct tails */
/* What each number brought, for good: a line is only ever added at the end, with the next number, and never changed or used again (1.4 once
 * meant two things in two builds, and the marks of the one were refused by the other). So user space asks for "this number or higher".
 * tools/abicheck.sh compares this list, line by line, with tools/abinumbers.txt and with the copy in metal/runtime/agpu.h.
 * 1.1 AGPU_SURFACE_WRITE_FENCE=0x4a
 * 1.2 AGPU_FEATURE_VRAM_MAP=0x80000
 * 1.3 AGPU_SURFACE_TWIN=0x4b AGPU_TWIN_QUERY=0 AGPU_TWIN_SET=1 AGPU_TWIN_CLEAR=2
 * 1.4 AGPU_TWIN_BUSY=3 AGPU_TWIN_IDLE=4
 * 1.5 AGPU_METAL_OFF=0x4c AGPU_METAL_NO_DEVICE=0 AGPU_METAL_NO_ANSWER=1
 */
#define AGPU_ABI_VERSION ((AGPU_ABI_MAJOR << 16) | AGPU_ABI_MINOR)

/* ---- selectors (IOConnectCallMethod) -----------------------------------------------------------------------------
 * Numbers 0x00-0x7f follow nouveau's DRM_NOUVEAU_* ioctl numbers where one exists; 0x0a-0x0f are AnathemaVirtGPU's
 * sync selectors; the rest are ours. "in"/"out" are scalar arguments; "struct" structure arguments. Pointers inside
 * structures are user addresses in the caller's task. */
enum agpu_selector {
    AGPU_GETPARAM          = 0x00, /* in: param  out: value                                     (DRM_NOUVEAU_GETPARAM) */
    AGPU_CHANNEL_ALLOC     = 0x02, /* struct in/out: agpu_channel_alloc                  (DRM_NOUVEAU_CHANNEL_ALLOC) */
    AGPU_CHANNEL_FREE      = 0x03, /* in: channel                                         (DRM_NOUVEAU_CHANNEL_FREE) */
    AGPU_DEVICE_INFO       = 0x07, /* struct out: agpu_device_info          (NVIF NV_DEVICE_V0_INFO, in DRM_NOUVEAU_NVIF) */
    AGPU_CLASS_LIST        = 0x08, /* in: engines mask  struct out: uint32_t classes[n]     (NVIF SCLASS of a channel) */
    AGPU_SYNC_CREATE       = 0x0a, /* in: initial value  out: handle                        (ANVGPU_SYNC_CREATE) */
    AGPU_SYNC_DESTROY      = 0x0b, /* in: handle                                            (ANVGPU_SYNC_DESTROY) */
    AGPU_SYNC_SIGNAL       = 0x0c, /* struct in: agpu_sync_point[n]: counters go up to each value, never down */
    AGPU_SYNC_QUERY        = 0x0d, /* struct in: uint32_t handles[n]  struct out: uint64_t values[n] */
    AGPU_SYNC_RESET        = 0x0e, /* struct in: uint32_t handles[n]: back to 0 */
    AGPU_SYNC_WAIT         = 0x0f, /* struct in: agpu_sync_wait + agpu_sync_point[n]  out: index of a reached point */
    AGPU_VM_INIT           = 0x10, /* struct in: agpu_vm_init                                  (DRM_NOUVEAU_VM_INIT) */
    AGPU_VM_BIND           = 0x11, /* struct in: agpu_vm_bind                                  (DRM_NOUVEAU_VM_BIND) */
    AGPU_EXEC              = 0x12, /* struct in: agpu_exec                                        (DRM_NOUVEAU_EXEC) */
    AGPU_GET_ZCULL_INFO    = 0x13, /* struct out: agpu_zcull_info                       (DRM_NOUVEAU_GET_ZCULL_INFO) */
    AGPU_SYNC_TRANSFER     = 0x20, /* struct in: agpu_sync_transfer                           (DRM_IOCTL_SYNCOBJ_TRANSFER) */
    AGPU_SYNC_EXPORT       = 0x21, /* in: handle  struct out: agpu_token                (SYNCOBJ_HANDLE_TO_FD, opaque) */
    AGPU_SYNC_IMPORT       = 0x22, /* struct in: agpu_token  out: handle                (SYNCOBJ_FD_TO_HANDLE, opaque) */
    AGPU_BO_NEW            = 0x40, /* struct in/out: agpu_bo_new                               (DRM_NOUVEAU_GEM_NEW) */
    AGPU_BO_CPU_PREP       = 0x42, /* in: handle, flags (AGPU_BO_CPU_PREP_*)              (DRM_NOUVEAU_GEM_CPU_PREP) */
    AGPU_BO_INFO           = 0x44, /* in: handle  struct out: agpu_bo_info                    (DRM_NOUVEAU_GEM_INFO) */
    AGPU_BO_CLOSE          = 0x45, /* in: handle                                                       (GEM_CLOSE) */
    AGPU_BO_EXPORT         = 0x46, /* in: handle  struct out: agpu_token                    (PRIME_HANDLE_TO_FD) */
    AGPU_BO_IMPORT         = 0x47, /* struct in: agpu_token  struct out: agpu_bo_info       (PRIME_FD_TO_HANDLE) */
    AGPU_BO_FROM_IOSURFACE = 0x48, /* struct in: agpu_bo_from_iosurface  struct out: agpu_bo_info */
    AGPU_BO_FROM_USER      = 0x49, /* struct in: agpu_bo_from_user  struct out: agpu_bo_info */
    AGPU_SURFACE_WRITE_FENCE = 0x4a, /* 1.1: struct in: agpu_surface_write_fence[n], 1 <= n <= SYNC_MAX */
    AGPU_SURFACE_TWIN      = 0x4b, /* 1.3: struct in: agpu_surface_twin  out: AGPU_TWIN_* */
    AGPU_METAL_OFF         = 0x4c, /* 1.5: in: AGPU_METAL_*  out: 1 when this call did it. WindowServer only: Metal and the
                                      display pipes go off for this start, the desktop is drawn without the card */
    AGPU_SELECTOR_LIMIT    = 0x80
};

/* ---- GETPARAM ----------------------------------------------------------------------------------------------------
 * 1..0xff: nouveau's NOUVEAU_GETPARAM_* meanings. 0x100 and up: ours. An unknown parameter: kIOReturnBadArgument. */
enum { AGPU_METAL_NO_DEVICE = 0, AGPU_METAL_NO_ANSWER = 1 };    /* nothing installed that could draw; the card did not do a small job */

enum agpu_param {
    AGPU_PARAM_PCI_VENDOR       = 3,
    AGPU_PARAM_PCI_DEVICE       = 4,
    AGPU_PARAM_BUS_TYPE         = 5,    /* 2: PCIe (NV_PCIE in nouveau) */
    AGPU_PARAM_FB_SIZE          = 8,    /* bytes of VRAM */
    AGPU_PARAM_CHIPSET_ID       = 11,   /* nouveau chipset number: PMC_BOOT_0 29:20 (TU116 0x168, GB206 0x1b6) */
    AGPU_PARAM_GRAPH_UNITS      = 13,   /* GPC count 7:0, TPC count 23:8 (as nouveau) */
    AGPU_PARAM_PTIMER_TIME      = 14,   /* the GPU's timer, ns */
    AGPU_PARAM_EXEC_PUSH_MAX    = 17,   /* most agpu_exec_push entries in one EXEC */
    AGPU_PARAM_VRAM_BAR_SIZE    = 18,   /* bytes of VRAM the CPU can see; 0: none (no AGPU_FEATURE_VRAM_MAP) */
    AGPU_PARAM_VRAM_USED        = 19,   /* bytes of VRAM in use, all clients (VK_EXT_memory_budget) */
    AGPU_PARAM_HAS_VMA_TILEMODE = 20,   /* 1: VM_BIND takes a PTE kind and tiled BO_NEW works (AGPU_FEATURE_TILED) */

    AGPU_PARAM_ABI_VERSION      = 0x100,/* AGPU_ABI_VERSION of the driver: major 31:16, minor 15:0 */
    AGPU_PARAM_FEATURES         = 0x101,/* AGPU_FEATURE_* */
    AGPU_PARAM_DRIVER           = 0x102,/* AGPU_DRIVER_* */
    AGPU_PARAM_VA_KERNEL_START  = 0x103,/* lowest kernel_managed_addr VM_INIT accepts */
    AGPU_PARAM_VA_BITS          = 0x104,/* width of the GPU virtual address space (Turing: 49) */
    AGPU_PARAM_BIND_ALIGN       = 0x105,/* bytes: VM_BIND address, offset and range granule (4096) */
    AGPU_PARAM_GPFIFO_ENTRIES   = 0x106,/* entries of a channel's GPFIFO ring (EXEC waits for room past this) */
    AGPU_PARAM_SYNC_MAX         = 0x107,/* most waits or signals in one EXEC, VM_BIND or SYNC_WAIT (256) */
    AGPU_PARAM_BIND_OPS_MAX     = 0x108,/* most ops in one VM_BIND (4096) */
    AGPU_PARAM_SURFACE_FENCE_BUDGET_NS  = 0x109, /* 1.1: longest a frame waits for its surface's write fences */
    AGPU_PARAM_SURFACE_FENCE_PENALTY_NS = 0x10a, /* 1.1: a late writer is then not waited for this long */
};

enum { AGPU_DRIVER_NVCLEAN = 1, AGPU_DRIVER_NOUVEAU = 2, AGPU_DRIVER_HASWELL = 3 /* AnathemaHSW: batches of Intel's Gen7.5 */ };

/* Feature bits: a bit is set only when the call or behaviour works on this device and driver. User space checks
 * them instead of the driver or the ABI minor. Bits are never reused. */
#define AGPU_FEATURE_SPARSE            (1ull << 0)  /* VM_BIND MAP with AGPU_VM_BIND_SPARSE */
#define AGPU_FEATURE_ASYNC_BIND        (1ull << 1)  /* VM_BIND with AGPU_VM_BIND_RUN_ASYNC, waits and signals */
#define AGPU_FEATURE_TILED             (1ull << 2)  /* PTE kinds and tile modes (= HAS_VMA_TILEMODE) */
#define AGPU_FEATURE_COMPRESSION       (1ull << 3)  /* compressible kinds */
#define AGPU_FEATURE_MAP_FIXED         (1ull << 4)  /* IOConnectMapMemory64 with kIOMapFixedAddress (VK_EXT_map_memory_placed) */
#define AGPU_FEATURE_VRAM_USED         (1ull << 5)  /* AGPU_PARAM_VRAM_USED is live */
#define AGPU_FEATURE_ZCULL             (1ull << 6)  /* GET_ZCULL_INFO */
#define AGPU_FEATURE_COPY_QUEUE        (1ull << 7)  /* CHANNEL_ALLOC on AGPU_ENGINE_RUNLIST_CE */
#define AGPU_FEATURE_VIDEO             (1ull << 8)  /* CHANNEL_ALLOC on AGPU_ENGINE_RUNLIST_NVDEC */
#define AGPU_FEATURE_SYNC_TIMELINE     (1ull << 9)  /* always set: 64-bit timeline sync objects */
#define AGPU_FEATURE_SYNC_EXPORT       (1ull << 10) /* SYNC_EXPORT / SYNC_IMPORT */
#define AGPU_FEATURE_SYNC_TRANSFER     (1ull << 11) /* SYNC_TRANSFER */
#define AGPU_FEATURE_WAIT_SUBMITTED    (1ull << 12) /* SYNC_WAIT with AGPU_SYNC_WAIT_SUBMITTED */
#define AGPU_FEATURE_BO_EXPORT         (1ull << 13) /* BO_EXPORT / BO_IMPORT */
#define AGPU_FEATURE_IOSURFACE         (1ull << 14) /* BO_FROM_IOSURFACE */
#define AGPU_FEATURE_USER_MEMORY       (1ull << 15) /* BO_FROM_USER (VK_EXT_external_memory_host) */
#define AGPU_FEATURE_EXEC              (1ull << 16) /* CHANNEL_ALLOC and EXEC work (graphics/compute/copy) */
#define AGPU_FEATURE_USER_SUBMIT       (1ull << 17) /* reserved for user-mode submission (GPFIFO + doorbell maps) */
#define AGPU_FEATURE_SURFACE_WRITE_FENCE (1ull << 18) /* 1.1: SURFACE_WRITE_FENCE: whenever this driver's display shows an
                                                         IOSurface, it first waits (bounded) for its write fences */
#define AGPU_FEATURE_VRAM_MAP          (1ull << 19) /* 1.2: this connection may map VRAM for the CPU. Clear: memory the CPU
                                                         maps is system memory, and BO_NEW places MAPPABLE there */

/* ---- device ------------------------------------------------------------------------------------------------------- */
enum { AGPU_PLATFORM_DISCRETE = 0, AGPU_PLATFORM_IGP = 1, AGPU_PLATFORM_SOC = 2 };
struct agpu_device_info {
    uint32_t chipset;               /* = AGPU_PARAM_CHIPSET_ID */
    uint32_t platform;              /* AGPU_PLATFORM_* */
    uint16_t vendor_id, device_id;
    uint16_t subsystem_vendor_id, subsystem_id;
    uint32_t pci_domain;
    uint8_t pci_bus, pci_dev, pci_func, revision;
    uint64_t vram_size;             /* bytes user objects can have (nouveau's ram_user) */
    uint64_t vram_bar_size;         /* = AGPU_PARAM_VRAM_BAR_SIZE */
    uint32_t gpc_count, tpc_count;
    char name[64];                  /* marketing name if the driver knows it, else "NVIDIA <chip> (10de:xxxx)" */
    char chip[16];                  /* "TU116", "GB206" */
};

/* engines for CLASS_LIST and CHANNEL_ALLOC: NVK's nvkmd_engines bits */
enum {
    AGPU_ENGINE_COPY = 1 << 0, AGPU_ENGINE_2D = 1 << 1, AGPU_ENGINE_3D = 1 << 2, AGPU_ENGINE_M2MF = 1 << 3,
    AGPU_ENGINE_COMPUTE = 1 << 4, AGPU_ENGINE_VDEC = 1 << 6,
};

/* GET_ZCULL_INFO: drm_nouveau_get_zcull_info's twelve fields, in order */
struct agpu_zcull_info {
    uint32_t width_align_pixels, height_align_pixels, pixel_squares_by_aliquots, aliquot_total;
    uint32_t zcull_region_byte_multiplier, zcull_region_header_size, zcull_subregion_header_size, subregion_count;
    uint32_t subregion_width_align_pixels, subregion_height_align_pixels, ctxsw_size, ctxsw_align;
};

/* ---- buffer objects ------------------------------------------------------------------------------------------------
 * A BO's memory is mapped into the caller with IOConnectMapMemory64(connection, type = map_handle, ...): system memory
 * cached, VRAM write-combined and only with AGPU_FEATURE_VRAM_MAP. Without that bit VRAM has map_handle 0, VRAM | GART |
 * MAPPABLE is system memory, and VRAM | MAPPABLE is refused (kIOReturnUnsupported): the CPU reaches VRAM through copies by
 * the GPU. kIOMapFixedAddress places a mapping (AGPU_FEATURE_MAP_FIXED). A task has one mapping of a BO, which any
 * IOConnectUnmapMemory64 of its map_handle removes: map once per program. map_handle is never that of an earlier BO. */
#define AGPU_BO_DOMAIN_VRAM      (1u << 1)      /* NOUVEAU_GEM_DOMAIN_* values */
#define AGPU_BO_DOMAIN_GART      (1u << 2)      /* system memory the GPU reaches over PCIe */
#define AGPU_BO_DOMAIN_MAPPABLE  (1u << 3)      /* the CPU will map it: see above for VRAM */
#define AGPU_BO_DOMAIN_COHERENT  (1u << 4)
#define AGPU_BO_DOMAIN_NO_SHARE  (1u << 5)      /* never exported */
#define AGPU_BO_DOMAIN_IOSURFACE (1u << 16)     /* ours, in BO_INFO: wraps an IOSurface's pages */
#define AGPU_BO_DOMAIN_USER      (1u << 17)     /* ours, in BO_INFO: wraps a user range */

struct agpu_bo_info {                           /* drm_nouveau_gem_info */
    uint32_t handle;
    uint32_t domain;
    uint64_t size;
    uint64_t offset;                            /* 0: there is no kernel-chosen GPU address (VM_BIND places BOs) */
    uint64_t map_handle;                        /* memory type for IOConnectMapMemory64; 0: not mappable */
    uint32_t tile_mode;
    uint32_t tile_flags;                        /* PTE kind in 15:8 */
};

struct agpu_bo_new {                            /* drm_nouveau_gem_new */
    struct agpu_bo_info info;                   /* in: domain, size, tile_mode, tile_flags; out: the rest */
    uint32_t channel_hint;                      /* ignored */
    uint32_t align;                             /* bytes, power of two; 0: the page size */
};

#define AGPU_BO_CPU_PREP_NOWAIT 0x1             /* kIOReturnBusy if the GPU still uses it */
#define AGPU_BO_CPU_PREP_WRITE  0x4

/* Export/import tokens: 16 random bytes that name one object for any connection, of any task, while the object lives.
 * They are capabilities: whoever has the bytes may import. They replace dma-buf and syncobj file descriptors. */
struct agpu_token { uint8_t bytes[16]; };

struct agpu_bo_from_iosurface {
    uint32_t surface_id;                        /* IOSurfaceGetID */
    uint32_t plane;                             /* 0 for the whole surface */
    uint64_t reserved;
};

struct agpu_bo_from_user {
    uint64_t address;                           /* page-aligned, in the caller's task */
    uint64_t size;                              /* page multiple */
};

/* ---- GPU virtual memory --------------------------------------------------------------------------------------------
 * One VA space per connection. User space manages [0, kernel_managed_addr) itself (NVK: a heap from 4 KiB); the kernel
 * keeps [kernel_managed_addr, + kernel_managed_size) for channel memory. VM_INIT must come before BO_NEW, CHANNEL_ALLOC
 * and VM_BIND (kIOReturnNotReady otherwise), as nouveau requires. */
struct agpu_vm_init { uint64_t kernel_managed_addr, kernel_managed_size; };     /* drm_nouveau_vm_init */

#define AGPU_VM_BIND_OP_MAP   0x0
#define AGPU_VM_BIND_OP_UNMAP 0x1
#define AGPU_VM_BIND_SPARSE   (1u << 8)         /* MAP: a sparse range (unbacked pages read 0, writes dropped); UNMAP:
                                                   remove a sparse range. Without it, UNMAP inside a sparse range puts
                                                   sparse PTEs back. */
#define AGPU_VM_BIND_KIND_MASK 0xffu            /* MAP: the PTE kind, in the low bits of flags (NVK's use) */
struct agpu_vm_bind_op {                        /* drm_nouveau_vm_bind_op */
    uint32_t op;
    uint32_t flags;
    uint32_t handle;                            /* BO; 0 for sparse */
    uint32_t pad;
    uint64_t addr;                              /* GPU VA, AGPU_PARAM_BIND_ALIGN aligned */
    uint64_t bo_offset;
    uint64_t range;
};

#define AGPU_SYNC_BINARY   0x0                  /* drm_nouveau_sync flags: a sync used at point 1 */
#define AGPU_SYNC_TIMELINE 0x1                  /* at timeline_value */
#define AGPU_SYNC_TYPE_MASK 0xf
struct agpu_sync {                              /* drm_nouveau_sync */
    uint32_t flags;
    uint32_t handle;                            /* a sync object of this connection */
    uint64_t timeline_value;
};

#define AGPU_VM_BIND_RUN_ASYNC 0x1              /* queued behind its waits; signals when the page tables are written.
                                                   Without it: done on return, and syncs are refused */
struct agpu_vm_bind {                           /* drm_nouveau_vm_bind */
    uint32_t op_count;
    uint32_t flags;
    uint32_t wait_count;
    uint32_t sig_count;
    uint64_t wait_ptr;                          /* agpu_sync[wait_count] */
    uint64_t sig_ptr;                           /* agpu_sync[sig_count] */
    uint64_t op_ptr;                            /* agpu_vm_bind_op[op_count] */
};

/* SURFACE_WRITE_FENCE (1.1, proposed by AnathemaNouveau): the writes a submission makes into an IOSurface are done
 * when sync reaches its point. The display waits for them, bounded, before it shows the surface. Call it after (or
 * before) the EXEC, VM_BIND or SYNC_SIGNAL whose signal ends the writes, before the surface is handed to the display.
 * Entries are all checked first; a failed call changes nothing. Up to 4 writers (sync objects) per surface; a later
 * point on a listed sync replaces the earlier one. Entries go when reached, cleared (sync.handle 0), at close, or
 * after 5 s. */
struct agpu_surface_write_fence {
    uint32_t surface_id;                        /* IOSurfaceGetID; 0 is refused */
    uint32_t plane;                             /* 0: the whole surface (the only value 1.1 takes) */
    struct agpu_sync sync;                      /* BINARY = point 1, TIMELINE = timeline_value (not 0); handle 0:
                                                   forget this connection's write fences on the surface */
};

/* SURFACE_TWIN (1.3): a frame stays in video memory on its way to the screen. The display server draws a display's
 * IOSurface in an image of its own; instead of bringing it back into the surface's pages, from where the display would fetch
 * it again, it copies it into a linear buffer in VRAM, the surface's twin, and names that buffer here once. From then on
 * the display shows the twin whenever it is handed the surface. The caller finishes each copy into the twin before it
 * hands the surface over. Only for the process that has the display's framebuffer open. The buffer is named by its GPU
 * address in any AnathemaGPU connection of the same process, so whoever draws needs no handle of the memory.
 * Every op returns what holds after it: SHOWN without SET asks for a twin; SET gone (the display's card copy ended)
 * means the surface's pages are what is shown again. */
#define AGPU_TWIN_QUERY 0u
#define AGPU_TWIN_SET   1u                      /* va, size, pitch; replaces an earlier twin */
#define AGPU_TWIN_CLEAR 2u                      /* the pages hold the picture again */
/* 1.4. BUSY / IDLE (va: the command buffer's submission number, not 0, rising; size, pitch 0): the display server's GPU
 * starts / has finished a command buffer that draws into the surface, which it reported "scheduled" at submission. The
 * display pipe holds a frame of the surface back (at most 250 ms) until every mark submitted before the frame is gone.
 * At most 64 marks: BUSY answers kIOReturnNoResources when they are taken, or when no display pipe runs (then wait for
 * the GPU before "scheduled"). A mark older than 1 s, or a new display server, is gone. Works with or without a twin. */
#define AGPU_TWIN_BUSY  3u
#define AGPU_TWIN_IDLE  4u
#define AGPU_TWIN_SHOWN  0x1u                   /* out: the display showed this surface lately and can show a twin */
#define AGPU_TWIN_IS_SET 0x2u                   /* out: it has a twin */
struct agpu_surface_twin {
    uint32_t surface_id;                        /* IOSurfaceGetID; 0 is refused */
    uint32_t op;
    uint64_t va, size;                          /* bytes from the first pixel; 4-byte aligned */
    uint32_t pitch;
    uint32_t pad;                               /* 0 */
};

/* ---- channels and submission --------------------------------------------------------------------------------------- */
#define AGPU_ENGINE_RUNLIST_GR    0x001         /* NOUVEAU_FIFO_ENGINE_* values, in tt_ctxdma_handle */
#define AGPU_ENGINE_RUNLIST_CE    0x030
#define AGPU_ENGINE_RUNLIST_NVDEC 0x300
struct agpu_channel_alloc {                     /* drm_nouveau_channel_alloc */
    uint32_t fb_ctxdma_handle;                  /* ignored (NVK passes ~0) */
    uint32_t tt_ctxdma_handle;                  /* runlist: AGPU_ENGINE_RUNLIST_* */
    int32_t channel;                            /* out */
    uint32_t pushbuf_domains;                   /* ignored */
    uint32_t notifier_handle;                   /* ignored */
    struct { uint32_t handle; uint32_t grclass; } subchan[8];
                                                /* in: engine objects to make, handle = the subchannel the kernel binds
                                                   it to with SET_OBJECT in the channel's prologue (0xffffffff: make it,
                                                   bind none); out: unchanged */
    uint32_t nr_subchan;
};

#define AGPU_EXEC_PUSH_NO_PREFETCH 0x1
struct agpu_exec_push {                         /* drm_nouveau_exec_push */
    uint64_t va;
    uint32_t va_len;                            /* bytes, 4-aligned, < 1 << 23 */
    uint32_t flags;
};

struct agpu_exec {                              /* drm_nouveau_exec */
    uint32_t channel;
    uint32_t push_count;                        /* <= AGPU_PARAM_EXEC_PUSH_MAX */
    uint32_t wait_count;
    uint32_t sig_count;
    uint64_t wait_ptr;                          /* agpu_sync[wait_count] */
    uint64_t sig_ptr;                           /* agpu_sync[sig_count] */
    uint64_t push_ptr;                          /* agpu_exec_push[push_count] */
};

/* ---- sync objects (AnathemaVirtGPU's layout) ----------------------------------------------------------------------- */
struct agpu_sync_point {                        /* anvgpu_sync_point */
    uint32_t handle;
    uint32_t pad;
    uint64_t value;
};

#define AGPU_SYNC_WAIT_ALL       1              /* every point, else any one (ANVGPU_SYNC_WAIT_ALL) */
#define AGPU_SYNC_WAIT_SUBMITTED 2              /* wait until a signal is known to come for each point, not for the
                                                   point itself (DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT/AVAILABLE) */
struct agpu_sync_wait {                         /* anvgpu_sync_wait */
    uint64_t timeout_ns;                        /* relative; 0: poll; UINT64_MAX: for ever */
    uint32_t flags;
    uint32_t count;                             /* agpu_sync_point entries that follow (<= AGPU_PARAM_SYNC_MAX) */
};

struct agpu_sync_transfer {                     /* drm_syncobj_transfer */
    uint32_t src_handle, dst_handle;
    uint64_t src_point, dst_point;              /* 0: the binary point 1 */
    uint32_t flags;                             /* 0 */
    uint32_t pad;
};

#endif
