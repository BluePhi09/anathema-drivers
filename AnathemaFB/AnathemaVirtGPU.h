// AnathemaVirtGPU: the 3D side of AnathemaFB's virtio-gpu backend, as user space sees it.
//
// Service "AnathemaVirtGPU" (published under the AnathemaFB of output 0 when the device offers VIRTIO_GPU_F_VIRGL),
// user client type 0. One connection is what a DRM file is on Linux: it has at most one 3D context, its own
// resource handles and its own sync objects, and everything it made is destroyed when it is closed or its task dies.
// The operations follow Linux's virtgpu uapi (getparam, get_caps, context_init, resource_create_blob, map,
// execbuffer, wait, resource_info, gem close) plus timeline sync objects in the kernel (what Linux's drm_syncobj gives
// Mesa), so Mesa's Venus driver needs only a thin backend. Selectors, structures and numbers are ours; the parameter,
// capset, blob and context-parameter values are the virtio-gpu ones (VIRTIO 1.2 section 5.7) Linux also uses.
//
// The header is plain C: the kernel side (virtgpu3d.cpp), the test program and Mesa's backend all include it.
// Without KERNEL it also has small inline wrappers over IOConnectCallMethod. MIT licence, like the rest of Anathema.
#ifndef ANATHEMA_VIRTGPU_H
#define ANATHEMA_VIRTGPU_H

#include <stdint.h>

#define ANVGPU_SERVICE "AnathemaVirtGPU"
#define ANVGPU_ABI 1                   /* ANVGPU_PARAM_ABI: bumped on any incompatible change */

enum {
	ANVGPU_GETPARAM = 0,           /* in: param            out: value */
	ANVGPU_GET_CAPS = 1,           /* in: capset id, version  struct out: the capset (size = what the caller asks, up to 4096) */
	ANVGPU_CONTEXT_INIT = 2,       /* struct in: anvgpu_ctx_param[n] (n <= 8) */
	ANVGPU_CREATE_BLOB = 3,        /* struct in: anvgpu_create_blob  struct out: anvgpu_create_blob_out */
	ANVGPU_MAP = 4,                /* in: handle           out: address in the caller's task, size */
	ANVGPU_UNMAP = 5,              /* in: handle */
	ANVGPU_EXECBUFFER = 6,         /* struct in: anvgpu_execbuffer   out: the fence id */
	ANVGPU_WAIT = 7,               /* in: handle, flags (ANVGPU_WAIT_NOWAIT)   kIOReturnBusy: still in use */
	ANVGPU_RESOURCE_INFO = 8,      /* in: handle           out: res id, size, blob_mem, blob_flags */
	ANVGPU_RESOURCE_DESTROY = 9,   /* in: handle */
	ANVGPU_SYNC_CREATE = 10,       /* in: initial value    out: sync handle */
	ANVGPU_SYNC_DESTROY = 11,      /* in: sync handle */
	ANVGPU_SYNC_SIGNAL = 12,       /* struct in: anvgpu_sync_point[n]: the counter goes up to each value (never down) */
	ANVGPU_SYNC_QUERY = 13,        /* struct in: uint32_t handles[n]  struct out: uint64_t values[n] */
	ANVGPU_SYNC_RESET = 14,        /* struct in: uint32_t handles[n]: back to 0 */
	ANVGPU_SYNC_WAIT = 15,         /* struct in: anvgpu_sync_wait + anvgpu_sync_point[n]  out: index of a signalled one */
	ANVGPU_SCANOUT = 16,           /* struct in: anvgpu_scanout: show a blob on a display output, or give it back */
	ANVGPU_SYNC_EXPORT = 17,       /* scalar in: handle  out: token lo, hi (128 bits; the same for every export) */
	ANVGPU_SYNC_IMPORT = 18,       /* scalar in: token lo, hi  out: handle (a new one, in this connection) */
	/* 19, 20: not used (an earlier IOSurface binding, removed; refused as unknown selectors) */
	ANVGPU_BLOB_FROM_MEMORY = 21,  /* struct in: anvgpu_blob_from_memory  struct out: anvgpu_create_blob_out */
	ANVGPU_METAL_CPU = 22,         /* root or WindowServer only: the Vulkan device behind this GPU is the host's CPU, so
	                                  the Metal layer and the display pipes go off (anametal=0 from now). Optional scalar
	                                  out: 1 if this call turned them off, 0 if they already were */
	ANVGPU_SURFACE_TWIN = 23,      /* struct in: anvgpu_surface_twin  out: ANVGPU_TWIN_* */
	ANVGPU_SELECTOR_COUNT
};

/* ANVGPU_GETPARAM: 1..8 are Linux's VIRTGPU_PARAM_* meanings, 0x100 on ours */
enum {
	ANVGPU_PARAM_3D_FEATURES = 1,          /* VIRTIO_GPU_F_VIRGL */
	ANVGPU_PARAM_CAPSET_QUERY_FIX = 2,     /* always 1: capsets are queried by id and version */
	ANVGPU_PARAM_RESOURCE_BLOB = 3,        /* VIRTIO_GPU_F_RESOURCE_BLOB */
	ANVGPU_PARAM_HOST_VISIBLE = 4,         /* a host-visible shared memory region exists (blobs can be mapped) */
	ANVGPU_PARAM_CROSS_DEVICE = 5,         /* 0: not offered */
	ANVGPU_PARAM_CONTEXT_INIT = 6,         /* VIRTIO_GPU_F_CONTEXT_INIT */
	ANVGPU_PARAM_SUPPORTED_CAPSET_IDS = 7, /* bit n: capset id n */
	ANVGPU_PARAM_ABI = 0x100,              /* ANVGPU_ABI */
	ANVGPU_PARAM_HOSTMEM_SIZE = 0x101,     /* bytes in the host-visible region */
	ANVGPU_PARAM_IRQ_MODE = 0x102,         /* 0 polled, 1 INTx, 2 MSI/MSI-X */
	ANVGPU_PARAM_FENCES_DONE = 0x103,      /* fences completed on this connection (tests) */
	ANVGPU_PARAM_INTERRUPTS = 0x104,       /* interrupts taken by the device so far (tests) */
	ANVGPU_PARAM_QUARANTINED = 0x105,      /* bytes of the host-visible region never reused: a task may still map them */
	ANVGPU_PARAM_STRANDED = 0x106,         /* fenced requests of closed contexts the device never returned */
	ANVGPU_PARAM_SCREEN_FLUSHES = 0x107,   /* desktop updates sent to the host so far (all outputs; measurements) */
	ANVGPU_PARAM_SCANOUT_FLUSHES = 0x108,  /* direct-scanout frames flushed so far */
	ANVGPU_PARAM_SYNC_SHARE = 0x10a,       /* 1: ANVGPU_SYNC_EXPORT / ANVGPU_SYNC_IMPORT exist */
	/* 0x10b: not used (the removed IOSurface binding; answers 0) */
	ANVGPU_PARAM_BLOB_FROM_MEMORY = 0x10d, /* 1: ANVGPU_BLOB_FROM_MEMORY exists */
	ANVGPU_PARAM_SURFACE_TWIN = 0x10e,     /* 1: ANVGPU_SURFACE_TWIN exists */
	ANVGPU_PARAM_SURFACE_BUSY = 0x10f,     /* 2: ANVGPU_SURFACE_TWIN takes ANVGPU_TWIN_BUSY / ANVGPU_TWIN_IDLE with a
	                                          submission number (1 was an unnumbered count) */
	ANVGPU_PARAM_PIPE_FLIPS = 0x10c,       /* 1: the display pipe shows surfaces in place on this boot (the host shows
	                                          blob scanouts, or boot-arg anapipeflip=1); 0: every frame is copied from
	                                          the IOSurface's own pages, so they must hold the picture. Can go from
	                                          1 to 0 while running (the host refused a flip, or left one unanswered) */
	ANVGPU_PARAM_SCANOUT_SHOWN = 0x109,    /* 1: the host's display is known to show direct scanout (boot-arg
	                                          anfb_scanout=1, from the VM's launcher); 0: unknown, don't by default */
};

/* capset ids (VIRTIO 1.2 5.7.6.7) */
enum { ANVGPU_CAPSET_VIRGL = 1, ANVGPU_CAPSET_VIRGL2 = 2, ANVGPU_CAPSET_GFXSTREAM = 3, ANVGPU_CAPSET_VENUS = 4,
       ANVGPU_CAPSET_CROSS_DOMAIN = 5, ANVGPU_CAPSET_DRM = 6 };

/* ANVGPU_CONTEXT_INIT parameters (Linux's VIRTGPU_CONTEXT_PARAM_* values) */
enum { ANVGPU_CTX_CAPSET_ID = 1, ANVGPU_CTX_NUM_RINGS = 2, ANVGPU_CTX_POLL_RINGS_MASK = 3 };
#define ANVGPU_MAX_RINGS 64

struct anvgpu_ctx_param {
	uint64_t param;
	uint64_t value;
};

/* blob memory and flags: the virtio-gpu values */
enum { ANVGPU_BLOB_MEM_GUEST = 1, ANVGPU_BLOB_MEM_HOST3D = 2, ANVGPU_BLOB_MEM_HOST3D_GUEST = 3 };
enum { ANVGPU_BLOB_FLAG_MAPPABLE = 1, ANVGPU_BLOB_FLAG_SHAREABLE = 2, ANVGPU_BLOB_FLAG_CROSS_DEVICE = 4 };

struct anvgpu_create_blob {
	uint32_t blob_mem;
	uint32_t blob_flags;
	uint64_t size;                 /* bytes, a multiple of the page size */
	uint64_t blob_id;              /* HOST3D(_GUEST): the context's object; GUEST: 0 */
	uint64_t cmd;                  /* optional: a command stream submitted (ring 0, no fence) before the blob is made */
	uint32_t cmd_size;             /* bytes, a multiple of 4 */
	uint32_t pad;
};

struct anvgpu_create_blob_out {
	uint32_t handle;               /* this connection's handle */
	uint32_t res_id;               /* the device's resource id (what command streams name) */
};

#define ANVGPU_EXEC_RING_IDX 0x04      /* ring_idx is valid (otherwise ring 0) */
#define ANVGPU_EXEC_MAX_CMD (1u << 18) /* bytes in one command stream */
#define ANVGPU_EXEC_MAX_BOS 4096
#define ANVGPU_EXEC_MAX_SYNCS 256

struct anvgpu_sync_point {
	uint32_t handle;
	uint32_t pad;
	uint64_t value;
};

struct anvgpu_execbuffer {
	uint32_t flags;                /* ANVGPU_EXEC_* */
	uint32_t ring_idx;
	uint64_t cmd;                  /* user address of the command stream */
	uint32_t cmd_size;             /* bytes, a multiple of 4 */
	uint32_t num_bos;              /* handles that stay busy until the fence (ANVGPU_WAIT) */
	uint64_t bos;                  /* user address of uint32_t handles[num_bos] */
	uint32_t num_out_syncs;        /* sync objects set to their value when the fence completes */
	uint32_t pad;
	uint64_t out_syncs;            /* user address of anvgpu_sync_point[num_out_syncs] */
};

#define ANVGPU_WAIT_NOWAIT 1

/* ANVGPU_SCANOUT: direct scanout. A blob of this connection (in practice a linear image in a HOST3D blob, e.g. a
 * full-screen swapchain's) becomes what a display output shows, with no copy and no compositing; each call also
 * flushes it, so a client calls it once per frame. handle 0 gives the output back to the desktop's framebuffer (so
 * do closing the connection, destroying the blob, a mode change, and the desktop changing while the client has not
 * presented for half a second). Only the console user's tasks may, one connection per output at a time
 * (kIOReturnExclusiveAccess otherwise); kIOReturnUnsupported: the device refuses to scan this blob out. */
enum { ANVGPU_FORMAT_B8G8R8A8 = 1, ANVGPU_FORMAT_B8G8R8X8 = 2 };   /* virtio-gpu formats (VIRTIO 1.2 5.7.6.8) */
struct anvgpu_scanout {
	uint32_t handle;               /* a blob of this connection; 0: give the output back */
	uint32_t output;               /* display output (virtio-gpu scanout index) */
	uint32_t width, height;        /* pixels shown */
	uint32_t format;               /* ANVGPU_FORMAT_* */
	uint32_t stride;               /* bytes per row in the blob */
	uint64_t offset;               /* bytes into the blob of the first pixel */
};

/* ANVGPU_BLOB_FROM_MEMORY: a GUEST blob over memory the caller already has mapped (an IOSurface's pages, a buffer),
 * page aligned, at most 64 MiB. The pages stay wired, read-write, until the blob is destroyed and the device has let
 * go of them; the caller may unmap or free its memory meanwhile (the pages are kept). Not mappable through
 * ANVGPU_MAP (the caller has them already). Counted with the other guest blobs: all together may have a quarter of
 * physical memory, a program half of that and at most 1 GiB, the programs of one user three quarters of it:
 * kIOReturnNoResources over any, and over 4096 such blobs of a program (16384 of all). kIOReturnBadArgument: not page aligned,
 * not memory the calling task may write, or a page in it twice (mapped at two addresses).
 * kIOReturnNotPermitted: a mapped file (also a private mapping, as long as pages of the file are in it), or what a driver
 * shows: copy it into memory of your own. kIOReturnNotPrivileged: a connection another task opened. Attached to the connection's context when it has one (Venus imports it from there). */
struct anvgpu_blob_from_memory {
	uint64_t address;              /* page aligned, in the caller's task */
	uint64_t size;                 /* bytes, page aligned */
	uint32_t flags;                /* 0 */
	uint32_t pad;
};

/* ANVGPU_SURFACE_TWIN: a display's IOSurface whose picture the host takes from a host blob instead of the surface's pages.
 * The display server's GPU copies each finished picture into a linear buffer in host-visible memory it has mapped, and
 * names that buffer here once, by its address; from then on the display shows it whenever it is handed the surface, and
 * nothing has to be copied into the pages. The caller finishes each copy before it hands the surface over. Only for the
 * task that has the display's framebuffer open (kIOReturnNotPrivileged otherwise), and only memory of its own that lies in
 * one host blob. The twin ends with CLEAR, with its blob, or when the host refuses it: a state without ANVGPU_TWIN_IS_SET
 * means that the pages are shown again; if a twin was set before, the caller writes them and then sends CLEAR. */
#define ANVGPU_TWIN_QUERY 0u
#define ANVGPU_TWIN_SET   1u
#define ANVGPU_TWIN_CLEAR 2u
/* BUSY / IDLE (address: the command buffer's submission number, not 0, rising; size, pitch 0): the caller's GPU starts /
 * has finished a command buffer that draws into the surface, and with twins off its pages hold the result. The display
 * pipe holds a frame of the surface back (at most 100 ms) until every mark submitted before the frame is gone, so the
 * caller may report the command buffer "scheduled" at submission. At most 64 marks; BUSY answers kIOReturnNoResources
 * when they are taken (wait for the GPU instead). A mark older than 1 s, or the server's connection made again, is gone.
 * Works with or without a twin. */
#define ANVGPU_TWIN_BUSY  3u
#define ANVGPU_TWIN_IDLE  4u
#define ANVGPU_TWIN_SHOWN  0x1u        /* out: the display showed this surface lately and can show a twin */
#define ANVGPU_TWIN_IS_SET 0x2u        /* out: it has a twin */
struct anvgpu_surface_twin {
	uint32_t surface_id;           /* IOSurfaceGetID; not 0 */
	uint32_t op;
	uint64_t address, size;        /* of the first pixel, in the caller's task; bytes, at most 64 MiB */
	uint32_t pitch;
	uint32_t pad;                  /* 0 */
};

#define ANVGPU_SYNC_WAIT_ALL 1
struct anvgpu_sync_wait {
	uint64_t timeout_ns;           /* relative; UINT64_MAX: for ever */
	uint32_t flags;                /* ANVGPU_SYNC_WAIT_ALL: every point, else any one */
	uint32_t count;                /* anvgpu_sync_point entries that follow (<= ANVGPU_EXEC_MAX_SYNCS) */
};

#if !defined(KERNEL)
#include <IOKit/IOKitLib.h>
#include <string.h>

/* opens the first AnathemaVirtGPU; 0 on success */
static inline kern_return_t anvgpu_open(io_connect_t *conn)
{
	io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(ANVGPU_SERVICE));
	if (!s) return kIOReturnNotFound;
	kern_return_t kr = IOServiceOpen(s, mach_task_self(), 0, conn);
	IOObjectRelease(s);
	return kr;
}

static inline uint64_t anvgpu_getparam(io_connect_t c, uint64_t param)
{
	uint64_t v = 0;
	uint32_t n = 1;
	return IOConnectCallMethod(c, ANVGPU_GETPARAM, &param, 1, NULL, 0, &v, &n, NULL, NULL) ? 0 : v;
}

static inline kern_return_t anvgpu_get_caps(io_connect_t c, uint32_t id, uint32_t ver, void *out, size_t size)
{
	uint64_t in[2] = {id, ver};
	size_t got = size;
	return IOConnectCallMethod(c, ANVGPU_GET_CAPS, in, 2, NULL, 0, NULL, NULL, out, &got);
}

static inline kern_return_t anvgpu_context_init(io_connect_t c, const struct anvgpu_ctx_param *p, uint32_t n)
{
	return IOConnectCallMethod(c, ANVGPU_CONTEXT_INIT, NULL, 0, p, n * sizeof *p, NULL, NULL, NULL, NULL);
}

static inline kern_return_t anvgpu_create_blob(io_connect_t c, const struct anvgpu_create_blob *a,
                                               struct anvgpu_create_blob_out *out)
{
	size_t got = sizeof *out;
	return IOConnectCallMethod(c, ANVGPU_CREATE_BLOB, NULL, 0, a, sizeof *a, NULL, NULL, out, &got);
}

static inline void *anvgpu_map(io_connect_t c, uint32_t handle, uint64_t *size)
{
	uint64_t in = handle, out[2] = {0, 0};
	uint32_t n = 2;
	if (IOConnectCallMethod(c, ANVGPU_MAP, &in, 1, NULL, 0, out, &n, NULL, NULL)) return NULL;
	if (size) *size = out[1];
	return (void *)(uintptr_t)out[0];
}

static inline kern_return_t anvgpu_unmap(io_connect_t c, uint32_t handle)
{
	uint64_t in = handle;
	return IOConnectCallMethod(c, ANVGPU_UNMAP, &in, 1, NULL, 0, NULL, NULL, NULL, NULL);
}

static inline kern_return_t anvgpu_execbuffer(io_connect_t c, const struct anvgpu_execbuffer *e, uint64_t *fence)
{
	uint64_t f = 0;
	uint32_t n = 1;
	kern_return_t kr = IOConnectCallMethod(c, ANVGPU_EXECBUFFER, NULL, 0, e, sizeof *e, &f, &n, NULL, NULL);
	if (fence) *fence = f;
	return kr;
}

static inline kern_return_t anvgpu_wait(io_connect_t c, uint32_t handle, uint32_t flags)
{
	uint64_t in[2] = {handle, flags};
	return IOConnectCallMethod(c, ANVGPU_WAIT, in, 2, NULL, 0, NULL, NULL, NULL, NULL);
}

static inline kern_return_t anvgpu_resource_info(io_connect_t c, uint32_t handle, uint32_t *res_id, uint64_t *size,
                                                 uint32_t *blob_mem, uint32_t *blob_flags)
{
	uint64_t in = handle, out[4] = {0};
	uint32_t n = 4;
	kern_return_t kr = IOConnectCallMethod(c, ANVGPU_RESOURCE_INFO, &in, 1, NULL, 0, out, &n, NULL, NULL);
	if (res_id) *res_id = (uint32_t)out[0];
	if (size) *size = out[1];
	if (blob_mem) *blob_mem = (uint32_t)out[2];
	if (blob_flags) *blob_flags = (uint32_t)out[3];
	return kr;
}

static inline kern_return_t anvgpu_resource_destroy(io_connect_t c, uint32_t handle)
{
	uint64_t in = handle;
	return IOConnectCallMethod(c, ANVGPU_RESOURCE_DESTROY, &in, 1, NULL, 0, NULL, NULL, NULL, NULL);
}

static inline kern_return_t anvgpu_sync_create(io_connect_t c, uint64_t initial, uint32_t *handle)
{
	uint64_t out = 0;
	uint32_t n = 1;
	kern_return_t kr = IOConnectCallMethod(c, ANVGPU_SYNC_CREATE, &initial, 1, NULL, 0, &out, &n, NULL, NULL);
	*handle = (uint32_t)out;
	return kr;
}

static inline kern_return_t anvgpu_sync_destroy(io_connect_t c, uint32_t handle)
{
	uint64_t in = handle;
	return IOConnectCallMethod(c, ANVGPU_SYNC_DESTROY, &in, 1, NULL, 0, NULL, NULL, NULL, NULL);
}

static inline kern_return_t anvgpu_sync_signal(io_connect_t c, const struct anvgpu_sync_point *p, uint32_t n)
{
	return IOConnectCallMethod(c, ANVGPU_SYNC_SIGNAL, NULL, 0, p, n * sizeof *p, NULL, NULL, NULL, NULL);
}

static inline kern_return_t anvgpu_sync_query(io_connect_t c, const uint32_t *h, uint64_t *v, uint32_t n)
{
	size_t got = n * sizeof *v;
	return IOConnectCallMethod(c, ANVGPU_SYNC_QUERY, NULL, 0, h, n * sizeof *h, NULL, NULL, v, &got);
}

static inline kern_return_t anvgpu_sync_reset(io_connect_t c, const uint32_t *h, uint32_t n)
{
	return IOConnectCallMethod(c, ANVGPU_SYNC_RESET, NULL, 0, h, n * sizeof *h, NULL, NULL, NULL, NULL);
}

/* Sync objects shared between connections, of any task and any user (e.g. an app and WindowServer): EXPORT gives
 * the sync's token, IMPORT makes a handle in another connection for the same sync. The token is a capability:
 * whoever holds it can wait on the sync and raise its value, so hand it only to who should (a wrongly raised value
 * makes the waiter go on early: wrong pictures, not memory exposure). An exported sync never goes back (RESET is
 * refused); the token dies with the sync's last reference. 64 failed imports and the connection imports no more. */
static inline kern_return_t anvgpu_sync_export(io_connect_t c, uint32_t handle, uint64_t token[2])
{
	uint64_t in = handle;
	uint32_t n = 2;
	return IOConnectCallScalarMethod(c, ANVGPU_SYNC_EXPORT, &in, 1, token, &n);
}

static inline kern_return_t anvgpu_sync_import(io_connect_t c, const uint64_t token[2], uint32_t *handle)
{
	uint64_t out = 0;
	uint32_t n = 1;
	kern_return_t kr = IOConnectCallScalarMethod(c, ANVGPU_SYNC_IMPORT, token, 2, &out, &n);
	*handle = (uint32_t)out;
	return kr;
}

static inline kern_return_t anvgpu_create_blob_from_memory(io_connect_t c, uint64_t address, uint64_t size,
                                                    struct anvgpu_create_blob_out *out)
{
	struct anvgpu_blob_from_memory m = {address, size, 0, 0};
	size_t got = sizeof *out;
	return IOConnectCallMethod(c, ANVGPU_BLOB_FROM_MEMORY, NULL, 0, &m, sizeof m, NULL, NULL, out, &got);
}

static inline kern_return_t anvgpu_scanout(io_connect_t c, const struct anvgpu_scanout *s)
{
	return IOConnectCallMethod(c, ANVGPU_SCANOUT, NULL, 0, s, sizeof *s, NULL, NULL, NULL, NULL);
}

/* kIOReturnSuccess: done (*first: a signalled entry); kIOReturnTimeout: not within the time */
static inline kern_return_t anvgpu_sync_wait(io_connect_t c, const struct anvgpu_sync_point *p, uint32_t n,
                                             int all, uint64_t timeout_ns, uint32_t *first)
{
	if (n > ANVGPU_EXEC_MAX_SYNCS) return kIOReturnBadArgument;
	struct { struct anvgpu_sync_wait w; struct anvgpu_sync_point p[ANVGPU_EXEC_MAX_SYNCS]; } a;
	a.w.timeout_ns = timeout_ns;
	a.w.flags = all ? ANVGPU_SYNC_WAIT_ALL : 0;
	a.w.count = n;
	memcpy(a.p, p, n * sizeof *p);
	uint64_t out = 0;
	uint32_t no = 1;
	kern_return_t kr = IOConnectCallMethod(c, ANVGPU_SYNC_WAIT, NULL, 0, &a, sizeof a.w + n * sizeof *p, &out, &no,
	                                       NULL, NULL);
	if (first) *first = (uint32_t)out;
	return kr;
}
#endif /* !KERNEL */

#endif
