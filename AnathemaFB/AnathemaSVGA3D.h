// AnathemaSVGA3D: the 3D side of VMware's SVGA3D card (15ad:0405) as programs see it. Service "AnathemaSVGA3D", user client type 0.
// One connection is what a DRM file is on Linux: own handles, own contexts, own fences; all of it goes when the connection closes or
// its task dies. Close to vmwgfx_drm.h, so that Mesa's svga winsys needs little change; selectors, structures and numbers are ours.
// Plain C, for the kext, the winsys and the tests. The words of the contract: INTERFACE.md of the job. SPDX-License-Identifier: MIT
#ifndef ANATHEMA_SVGA3D_H
#define ANATHEMA_SVGA3D_H
#include <stdint.h>

#define ANSVGA_SERVICE "AnathemaSVGA3D"
#define ANSVGA_ABI 1

enum {                                 /* scalars are uint64_t, structs exactly as long as declared */
	ANSVGA_GETPARAM = 0,           /* scalar in: param            scalar out: value */
	ANSVGA_GET_CAPS = 1,           /* struct out: uint32_t caps[n], the card's device capabilities 0..n-1 (n <= 512) */
	ANSVGA_CONTEXT_CREATE = 2,     /* scalar out: cid */
	ANSVGA_CONTEXT_DESTROY = 3,    /* scalar in: cid */
	ANSVGA_BO_CREATE = 4,          /* scalar in: bytes, flags (0) scalar out: handle, bytes (rounded up to pages) */
	ANSVGA_BO_FROM_MEMORY = 5,     /* scalar in: address, bytes, flags (0)   scalar out: handle */
	ANSVGA_BO_MAP = 6,             /* scalar in: handle           scalar out: address, bytes */
	ANSVGA_BO_UNMAP = 7,           /* scalar in: handle */
	ANSVGA_BO_DESTROY = 8,         /* scalar in: handle */
	ANSVGA_BO_WAIT = 9,            /* scalar in: handle, timeout in ns (0: only look) */
	ANSVGA_SURFACE_CREATE = 10,    /* struct in: ansvga_surface_create   struct out: ansvga_surface_created */
	ANSVGA_SURFACE_DESTROY = 11,   /* scalar in: sid */
	ANSVGA_SUBMIT = 12,            /* struct in: ansvga_submit    scalar out: fence */
	ANSVGA_FENCE_WAIT = 13,        /* scalar in: fence, timeout in ns (UINT64_MAX: for ever) */
	ANSVGA_FENCE_DONE = 14,        /* scalar out: the last fence of this connection that is reached */
	ANSVGA_SELECTOR_COUNT
};

enum {                                 /* ANSVGA_GETPARAM; an unknown one: kIOReturnUnsupported */
	ANSVGA_PARAM_ABI = 0,
	ANSVGA_PARAM_HW_CAPS = 1,      /* SVGA_REG_CAPABILITIES */
	ANSVGA_PARAM_HW_CAPS2 = 2,     /* SVGA_REG_CAP2 */
	ANSVGA_PARAM_MAX_BO = 3,       /* bytes in one memory object */
	ANSVGA_PARAM_MAX_MEMORY = 4,   /* bytes this program may have in memory objects */
	ANSVGA_PARAM_MAX_STREAM = 5,   /* bytes in one submit */
	ANSVGA_PARAM_SM = 6,           /* 40, 41, 50; 51 when the card also has what OpenGL 4.3 needs */
	ANSVGA_PARAM_LOST = 7,         /* 1: the card is lost for this connection: open a new one */
	ANSVGA_PARAM_REFUSED_AT = 0x100,   /* byte offset, in the last refused submit, of the command refused */
	ANSVGA_PARAM_REFUSED_CMD = 0x101,  /* its number */
	ANSVGA_PARAM_REFUSED_WHY = 0x102,  /* ANSVGA_WHY_* */
	ANSVGA_PARAM_OBJECTS = 0x103,  /* objects this connection has now, those that wait for the card too (tests) */
};

enum ansvga_why {
	ANSVGA_WHY_NONE = 0,
	ANSVGA_WHY_COMMAND = 1,        /* not in the table of allowed commands */
	ANSVGA_WHY_SIZE = 2,           /* the length does not fit the command, or runs over the end of the stream */
	ANSVGA_WHY_OBJECT = 3,         /* no such surface, memory object or context in this connection */
	ANSVGA_WHY_ID = 4,             /* an id of the context that is not defined, or over the limit */
	ANSVGA_WHY_SLOT = 5,           /* a binding place, shader stage or count over the limit */
	ANSVGA_WHY_RANGE = 6,          /* a range outside its object */
	ANSVGA_WHY_VALUE = 7,          /* another field with a value that is not allowed */
	ANSVGA_WHY_LIMIT = 8,          /* too much for one submit (split it), or no memory for the tables */
};

#define ANSVGA_INVALID 0xffffffffu     /* "none", as SVGA3D_INVALID_ID */
#define ANSVGA_MAX_STREAM (508u << 10)
#define ANSVGA_MAX_CONTEXTS 16u        /* per connection */
#define ANSVGA_MAX_SURFACES 16384u     /* per connection */
#define ANSVGA_MAX_BOS 16384u          /* per connection */
/* ids of a context (they are the program's own choice, from 0): below these */
#define ANSVGA_MAX_VIEWS 16384u        /* each of: shader resource, render target, depth stencil, unordered access views */
#define ANSVGA_MAX_STATES 4096u        /* each of: element layouts, blend, depth stencil, rasterizer, sampler states, stream outputs */
#define ANSVGA_MAX_SHADERS 16384u
#define ANSVGA_MAX_QUERIES 4096u

struct ansvga_surface_create {
	uint64_t flags;                /* SVGA3dSurfaceAllFlags; the allowed ones are in INTERFACE.md */
	uint32_t format;               /* SVGA3dSurfaceFormat */
	uint32_t width, height, depth;
	uint32_t mip_levels;           /* 1.. */
	uint32_t array_size;           /* 1..; cubes: 6 per cube */
	uint32_t samples;              /* 0 or 1, 2, 4, 8 */
	uint32_t byte_stride;          /* structured buffers, else 0 */
	uint32_t bo;                   /* memory object to use, ANSVGA_INVALID: a new one is made */
	uint32_t pad;                  /* 0 */
};
struct ansvga_surface_created {
	uint32_t sid;
	uint32_t bo;                   /* the memory object behind it: map it to fill the surface */
	uint64_t bytes;                /* bytes of it the surface uses */
};

struct ansvga_submit {
	uint64_t stream;               /* user address, multiple of 4 */
	uint32_t bytes;                /* multiple of 4, 0 (only a fence) to ANSVGA_MAX_STREAM */
	uint32_t cid;                  /* the context the commands run in; ANSVGA_INVALID: none (only surface commands) */
	uint32_t flags;                /* 0 */
	uint32_t pad;                  /* 0 */
};
#endif
