/* svga3dtool: AnathemaSVGA3D from a program in macOS, without Mesa.
 *   svga3dtool info
 *   svga3dtool replay FILE SURFACE [OUT.ppm] [TIMES]     a recording of the Vulkan front (tests/README of svga3d: "ANASVGA1"), then the surface read back
 *   svga3dtool leave FILE                                the same, and killed in the middle of work, again and again until it is killed
 * The recording's numbers are used as they are: filler objects keep the kernel's lowest free number in step with them.
 * SPDX-License-Identifier: MIT */
#include <IOKit/IOKitLib.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../AnathemaSVGA3D.h"

static io_connect_t con;
static const char *what;
static int bad(kern_return_t rc)
{
	uint64_t in, out[3] = {0}; uint32_t n;
	for (int i = 0; i < 3; i++) { in = ANSVGA_PARAM_REFUSED_AT + i; n = 1; IOConnectCallScalarMethod(con, ANSVGA_GETPARAM, &in, 1, &out[i], &n); }
	printf("FAIL %s: 0x%x (refused at %llu, command %llu, why %llu)\n", what, rc, out[0], out[1], out[2]);
	exit(1);
}
static kern_return_t call(uint32_t sel, const uint64_t *in, uint32_t nin, uint64_t *out, uint32_t nout)
{
	uint32_t n = nout;
	return IOConnectCallScalarMethod(con, sel, in, nin, out, &n);
}
static void open_it(void)
{
	io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(ANSVGA_SERVICE));
	if (!s) { printf("FAIL no service %s\n", ANSVGA_SERVICE); exit(2); }
	kern_return_t rc = IOServiceOpen(s, mach_task_self(), 0, &con);
	IOObjectRelease(s);
	if (rc) { printf("FAIL open: 0x%x\n", rc); exit(2); }
}
static uint64_t param(uint64_t p) { uint64_t v = 0; what = "getparam"; kern_return_t rc = call(ANSVGA_GETPARAM, &p, 1, &v, 1); if (rc) bad(rc); return v; }
static void info(void)
{
	static uint32_t caps[262];
	size_t n = sizeof caps;
	what = "get_caps";
	kern_return_t rc = IOConnectCallStructMethod(con, ANSVGA_GET_CAPS, 0, 0, caps, &n);
	if (rc) bad(rc);
	printf("abi %llu, caps 0x%llx 0x%llx, shader model %llu, largest object %llu, memory %llu MiB, lost %llu, objects %llu; devcaps 97:%u 98:%u\n", param(ANSVGA_PARAM_ABI),
	       param(ANSVGA_PARAM_HW_CAPS), param(ANSVGA_PARAM_HW_CAPS2), param(ANSVGA_PARAM_SM), param(ANSVGA_PARAM_MAX_BO), param(ANSVGA_PARAM_MAX_MEMORY) >> 20,
	       param(ANSVGA_PARAM_LOST), param(ANSVGA_PARAM_OBJECTS), caps[97], caps[98]);
}

enum { MOST = 4096 };
static struct { uint8_t *at; uint64_t bytes; int filler, live; } bo[MOST];
static struct { int filler, live, bo, w, h; } surf[MOST];
static int ctx[ANSVGA_MAX_CONTEXTS];
static uint64_t last_fence;

static void bo_make(uint32_t want, uint64_t bytes)
{
	if (want >= MOST) { printf("FAIL number %u\n", want); exit(1); }
	if (bo[want].filler) { uint64_t h = want; what = "bo_destroy"; kern_return_t rc = call(ANSVGA_BO_DESTROY, &h, 1, 0, 0); if (rc) bad(rc); bo[want].filler = bo[want].live = 0; }
	for (;;) {
		uint32_t next = 0;
		while (bo[next].live) next++;
		uint64_t in[2] = {next == want ? bytes : 4096, 0}, out[2];
		what = "bo_create";
		kern_return_t rc = call(ANSVGA_BO_CREATE, in, 2, out, 2);
		if (rc) bad(rc);
		if (out[0] != next) { printf("FAIL memory object %llu instead of %u\n", out[0], next); exit(1); }
		bo[next].live = 1;
		bo[next].filler = next != want;
		if (next != want) continue;
		uint64_t h = want, m[2];
		what = "bo_map";
		rc = call(ANSVGA_BO_MAP, &h, 1, m, 2);
		if (rc) bad(rc);
		bo[want].at = (uint8_t *)m[0]; bo[want].bytes = m[1];
		return;
	}
}
static void surface_make(const uint32_t *r)
{
	const uint32_t want = r[0];
	if (want >= MOST) { printf("FAIL number %u\n", want); exit(1); }
	if (surf[want].filler) { uint64_t h = want; what = "surface_destroy"; kern_return_t rc = call(ANSVGA_SURFACE_DESTROY, &h, 1, 0, 0); if (rc) bad(rc); surf[want].filler = surf[want].live = 0; }
	for (;;) {
		uint32_t next = 0;
		while (surf[next].live) next++;
		struct ansvga_surface_create c = {.flags = r[1] | (uint64_t)r[2] << 32, .format = r[3], .width = r[8], .height = r[9], .depth = r[10], .mip_levels = r[4],
		                                  .array_size = r[11] ? r[11] : 1, .samples = r[5], .byte_stride = r[12], .bo = r[13]};
		if (next != want) {              /* a filler: the same memory object, 1 by 1 */
			c.width = c.height = c.depth = c.mip_levels = c.array_size = 1; c.samples = c.byte_stride = 0; c.flags = 1u << 5; c.format = 2;        /* a texture, A8R8G8B8 */
		}
		struct ansvga_surface_created made;
		size_t n = sizeof made;
		what = next == want ? "surface_create" : "surface_create (filler)";
		kern_return_t rc = IOConnectCallStructMethod(con, ANSVGA_SURFACE_CREATE, &c, sizeof c, &made, &n);
		if (rc) bad(rc);
		if (made.sid != next) { printf("FAIL surface %u instead of %u\n", made.sid, next); exit(1); }
		surf[next].live = 1;
		surf[next].filler = next != want;
		if (next == want) { surf[want].bo = made.bo; surf[want].w = r[8]; surf[want].h = r[9]; return; }
	}
}
static void submit(const void *p, uint32_t bytes, uint32_t cid)
{
	struct ansvga_submit s = {.stream = (uint64_t)p, .bytes = bytes, .cid = cid};
	uint64_t f = 0;
	uint32_t n = 1;
	what = "submit";
	kern_return_t rc = IOConnectCallMethod(con, ANSVGA_SUBMIT, 0, 0, &s, sizeof s, &f, &n, 0, 0);
	if (rc) bad(rc);
	last_fence = f;
}
static void wait_fence(void)
{
	uint64_t in[2] = {last_fence, 10000000000ull};
	what = "fence_wait";
	kern_return_t rc = call(ANSVGA_FENCE_WAIT, in, 2, 0, 0);
	if (rc) bad(rc);
}
static void play(const uint8_t *d, size_t size)
{
	if (size < 8 || memcmp(d, "ANASVGA1", 8)) { printf("FAIL not a recording\n"); exit(1); }
	for (size_t at = 8; at + 8 <= size;) {
		uint32_t t, n;
		memcpy(&t, d + at, 4); memcpy(&n, d + at + 4, 4);
		const uint32_t *w = (const uint32_t *)(d + at + 8);
		at += 8 + (((size_t)n + 7) & ~(size_t)7);
		if (at > size) { printf("FAIL cut off\n"); exit(1); }
		uint64_t h = w[0];
		kern_return_t rc = 0;
		switch (t) {
		case 2: {
			uint64_t c;
			what = "context_create";
			for (;;) {
				if ((rc = call(ANSVGA_CONTEXT_CREATE, 0, 0, &c, 1))) bad(rc);
				ctx[c] = 1;
				if (c == h) break;
				if (c > h) { printf("FAIL context %llu instead of %llu\n", c, h); exit(1); }
			}
			break;
		}
		case 3: what = "context_destroy"; rc = call(ANSVGA_CONTEXT_DESTROY, &h, 1, 0, 0); ctx[h] = 0; break;
		case 4: surface_make(w); break;
		case 5: what = "surface_destroy"; rc = call(ANSVGA_SURFACE_DESTROY, &h, 1, 0, 0); surf[h].live = 0; break;
		case 6: bo_make(w[0], (uint64_t)w[1] * 4096); break;
		case 7: what = "bo_destroy"; rc = call(ANSVGA_BO_DESTROY, &h, 1, 0, 0); bo[h].live = 0; break;
		case 8: if (h >= MOST || !bo[h].at || (uint64_t)w[1] + n - 8 > bo[h].bytes) { printf("FAIL data outside\n"); exit(1); } memcpy(bo[h].at + w[1], w + 2, n - 8); break;
		case 9: submit(w + 2, n - 8, w[0]); break;
		default: break;
		}
		if (rc) bad(rc);
	}
}
static void look(uint32_t sid, const char *file)
{
	if (sid >= MOST || !surf[sid].live) { printf("FAIL no surface %u\n", sid); exit(1); }
	const uint32_t cmd[3] = {1104, 4, sid};        /* SVGA_3D_CMD_READBACK_GB_SURFACE */
	submit(cmd, sizeof cmd, ANSVGA_INVALID);
	wait_fence();
	const int w = surf[sid].w, h = surf[sid].h;
	const uint8_t *p = bo[surf[sid].bo].at, *c = p + (h / 2 * w + w / 2) * 4;
	const uint8_t *top = p + (h / 3 * w + w / 2) * 4;
	printf("surface %u, %dx%d: corner %u %u %u, middle %u %u %u, upper %u %u %u\n", sid, w, h, p[0], p[1], p[2], c[0], c[1], c[2], top[0], top[1], top[2]);
	if (!file) return;
	FILE *f = fopen(file, "wb");
	if (!f) { perror(file); exit(1); }
	fprintf(f, "P6 %d %d 255\n", w, h);
	for (int i = 0; i < w * h; i++) fwrite(p + i * 4, 1, 3, f);
	fclose(f);
}
int main(int n, char **v)
{
	setvbuf(stdout, 0, _IOLBF, 0);
	if (n < 2) return 2;
	open_it();
	if (!strcmp(v[1], "info")) { info(); return 0; }
	if (n < 3) return 2;
	FILE *f = fopen(v[2], "rb");
	if (!f) { perror(v[2]); return 2; }
	fseek(f, 0, SEEK_END);
	const size_t size = (size_t)ftell(f);
	rewind(f);
	uint8_t *d = malloc(size + 8);
	if (fread(d, 1, size, f) != size) return 2;
	const int leave = !strcmp(v[1], "leave"), times = leave ? 1 << 30 : n > 5 ? atoi(v[5]) : 1;
	mach_timebase_info_data_t tb;
	mach_timebase_info(&tb);
	for (int i = 0; i < times; i++) {
		if (i) { IOServiceClose(con); memset(bo, 0, sizeof bo); memset(surf, 0, sizeof surf); memset(ctx, 0, sizeof ctx); open_it(); }
		const uint64_t t0 = mach_absolute_time();
		play(d, size);
		if (!leave) look((uint32_t)atoi(v[3]), i ? 0 : n > 4 && strcmp(v[4], "-") ? v[4] : 0);
		if (!leave) printf("%llu us\n", (mach_absolute_time() - t0) * tb.numer / tb.denom / 1000);
	}
	info();
	return 0;
}
