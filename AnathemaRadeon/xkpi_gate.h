/* SPDX-License-Identifier: MIT */
/* Which DRM ioctls the user-space gate lets through (xkpi_gate.c), and what it changes in them. Plain C without kernel headers:
 * tests/gate_rules.c runs it on the host. Command numbers and offsets are the uapi's (drm.h, amdgpu_drm.h); xkpi_gate.c checks
 * them against the headers at compile time. */
#ifndef XKPI_GATE_H
#define XKPI_GATE_H

/* XKG_WAIT: an absolute deadline (uptime ns) at that offset, cut to now + slice. Any other command is refused: what is left out
 * needs file descriptors (PRIME, sync files, eventfd), other people's memory (USERPTR), or a master (SCHED, modesetting) */
/* XKG_CTX: only making, freeing and asking about a context (ops 1 to 4) and reading its power state (5); op 6, SET_STABLE_PSTATE,
 * lets a program fix the GPU's clocks */
/* XKG_LIST: at most XKG_ENTRIES buffers in a list, a number at that offset: amdgpu copies them one by one, and nothing ends that but the last */
/* XKG_NEW: every buffer is made as one that belongs to the program's address space (VM_ALWAYS_VALID, which is for buffers nobody shares, and
 * nobody can here). Then all work of the program holds all its buffers. Without it work holds only those the program names, and the
 * memory of another, unmapped and closed, goes to somebody else while the GPU still writes to it. */
/* 0x52, WAIT_FENCES: at most XKG_FENCES of them. dma_fence_wait_any_timeout() has a record for each and trusts malloc to find room for all */
enum { XKG_NO, XKG_YES, XKG_WAIT, XKG_FENCE, XKG_CTX, XKG_LIST, XKG_NEW };
#define XKG_ALWAYS_VALID (1ull << 6)
enum { XKG_ENTRIES = 128 * 1024, XKG_FENCES = 64 * 1024, XKG_CHUNKS = 64, XKG_CHUNK_DWORDS = 1 << 20 };	/* the last two: xkpi_gate.c, command submission */

struct xkg_rule { unsigned char nr, kind, off; };

static const struct xkg_rule xkg_rules[] = {
	{ 0x00, XKG_YES, 0 },	/* VERSION */
	{ 0x09, XKG_YES, 0 },	/* GEM_CLOSE */
	{ 0x0c, XKG_YES, 0 },	/* GET_CAP */
	{ 0x40, XKG_NEW, 24 },	/* AMDGPU_GEM_CREATE */
	{ 0x41, XKG_YES, 0 },	/* AMDGPU_GEM_MMAP */
	{ 0x42, XKG_CTX, 0 },	/* AMDGPU_CTX */
	{ 0x43, XKG_LIST, 8 },	/* AMDGPU_BO_LIST */
	{ 0x44, XKG_YES, 0 },	/* AMDGPU_CS */
	{ 0x45, XKG_YES, 0 },	/* AMDGPU_INFO */
	{ 0x46, XKG_YES, 0 },	/* AMDGPU_GEM_METADATA */
	{ 0x47, XKG_WAIT, 8 },	/* AMDGPU_GEM_WAIT_IDLE */
	{ 0x48, XKG_YES, 0 },	/* AMDGPU_GEM_VA */
	{ 0x49, XKG_WAIT, 8 },	/* AMDGPU_WAIT_CS */
	{ 0x50, XKG_YES, 0 },	/* AMDGPU_GEM_OP */
	{ 0x52, XKG_WAIT, 16 },	/* AMDGPU_WAIT_FENCES */
	{ 0x53, XKG_YES, 0 },	/* AMDGPU_VM */
	{ 0x54, XKG_FENCE, 24 },	/* AMDGPU_FENCE_TO_HANDLE: only to a sync object, not to a file descriptor */
	{ 0xbf, XKG_YES, 0 },	/* SYNCOBJ_CREATE */
	{ 0xc0, XKG_YES, 0 },	/* SYNCOBJ_DESTROY */
	{ 0xc3, XKG_WAIT, 8 },	/* SYNCOBJ_WAIT */
	{ 0xc4, XKG_YES, 0 },	/* SYNCOBJ_RESET */
	{ 0xc5, XKG_YES, 0 },	/* SYNCOBJ_SIGNAL */
	{ 0xca, XKG_WAIT, 16 },	/* SYNCOBJ_TIMELINE_WAIT */
	{ 0xcb, XKG_YES, 0 },	/* SYNCOBJ_QUERY */
	{ 0xcc, XKG_YES, 0 },	/* SYNCOBJ_TRANSFER */
	{ 0xcd, XKG_YES, 0 },	/* SYNCOBJ_TIMELINE_SIGNAL */
};

/* Which failures were seen already. Several threads come here at the same time: one of them uses the table, the others go on */
struct xkg_seen { unsigned int busy, n; struct { unsigned int cmd; long r; } s[32]; };

/* 1: the first time this command fails this way. 0 also when the table is full, or another thread is in it (a log line less) */
static inline int
xkg_first(struct xkg_seen *t, unsigned int cmd, long r)
{
	const unsigned int most = sizeof(t->s) / sizeof(t->s[0]);
	unsigned int i;
	int first = 0;

	if (__atomic_exchange_n(&t->busy, 1, __ATOMIC_ACQUIRE) != 0)
		return (0);
	for (i = 0; i < t->n && i < most && (t->s[i].cmd != cmd || t->s[i].r != r); i++)
		;
	if (i == t->n && i < most) {
		t->s[i].cmd = cmd;
		t->s[i].r = r;
		t->n = i + 1;
		first = 1;
	}
	__atomic_store_n(&t->busy, 0, __ATOMIC_RELEASE);
	return (first);
}

/* a command buffer the ring's packets can carry: whole dwords, and a length that fits its 20 bits (soc15d.h, INDIRECT_BUFFER) */
static inline int
xkg_ib_ok(unsigned long long va, unsigned int bytes)
{
	return ((va & 3) == 0 && (bytes & 3) == 0 && bytes / 4 <= 0xfffff);
}

/* 1: let the command through, with data (size bytes, a kernel copy) adjusted; 0: refuse it */
static inline int
xkg_check(unsigned int cmd, void *data, unsigned int size, unsigned long long now, unsigned long long slice)
{
	const struct xkg_rule *r = 0;
	unsigned long long t;
	unsigned int i, what;

	if ((cmd >> 8 & 0xff) != 'd')
		return (0);
	for (i = 0; i < sizeof(xkg_rules) / sizeof(xkg_rules[0]); i++)
		if (xkg_rules[i].nr == (cmd & 0xff))
			r = &xkg_rules[i];
	if (r == 0)
		return (0);
	if (r->kind == XKG_WAIT) {
		if (size < r->off + sizeof(t))
			return (0);
		__builtin_memcpy(&t, (char *)data + r->off, sizeof(t));
		if (t > now + slice) {
			t = now + slice;
			__builtin_memcpy((char *)data + r->off, &t, sizeof(t));
		}
		if (r->nr == 0x52) {
			__builtin_memcpy(&what, (char *)data + 8, sizeof(what));	/* fence_count */
			if (what > XKG_FENCES)
				return (0);
		}
	} else if (r->kind == XKG_FENCE) {
		if (size < r->off + sizeof(what))
			return (0);
		__builtin_memcpy(&what, (char *)data + r->off, sizeof(what));
		if (what != 0)
			return (0);
	} else if (r->kind == XKG_CTX) {
		if (size < r->off + sizeof(what))
			return (0);
		__builtin_memcpy(&what, (char *)data + r->off, sizeof(what));
		if (what < 1 || what > 5)
			return (0);
	} else if (r->kind == XKG_LIST) {
		if (size < r->off + sizeof(what))
			return (0);
		__builtin_memcpy(&what, (char *)data + r->off, sizeof(what));
		if (what > XKG_ENTRIES)
			return (0);
	} else if (r->kind == XKG_NEW) {
		if (size < r->off + sizeof(t))
			return (0);
		__builtin_memcpy(&t, (char *)data + r->off, sizeof(t));
		t |= XKG_ALWAYS_VALID;
		__builtin_memcpy((char *)data + r->off, &t, sizeof(t));
	}
	return (1);
}
#endif
