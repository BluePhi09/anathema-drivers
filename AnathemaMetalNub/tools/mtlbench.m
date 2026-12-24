// SPDX-License-Identifier: MIT
// mtlbench: how fast is the Metal device? Through the public Metal API only, so that a GPU and the processor (lavapipe) can be compared.
//   mtlbench [compute|draw|copy]   (default compute, which has copy in it, and draw) prints one line per measurement: "bench NAME: VALUE UNIT ..."; exit 1 if a result is wrong or a step fails
// Every result is also checked (the shaders compute values known beforehand), so a fast wrong answer does not count.
//   round trip   an almost empty command buffer, from commit to completed
//   chain        one SIMD group whose instructions each wait for the one before. On a GPU whose latency for a multiply-add is known
//                (Mesa's NAK schedules them 3 cycles apart on GB206) the time per step gives the clock of the shader cores.
//   multiply-add many threads, independent chains: the rate of 32-bit operations (a multiply-add counts as two)
//   copy         in the device's own memory, and from memory the processor sees
//   fill         pixels drawn per second into a 2560x1440 picture, blended
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <mach/mach_time.h>

static double now(void)
{
	static mach_timebase_info_data_t tb;
	if (!tb.denom) mach_timebase_info(&tb);
	return (double)mach_absolute_time() * tb.numer / tb.denom / 1e9;
}
static int fails;
static void bad(NSString *s) { printf("bench FAILED: %s\n", s.UTF8String); fails++; }

static NSString *const kSrc = @"#include <metal_stdlib>\nusing namespace metal;\n"
"#define C4 x = fma(x, k.x, k.y); x = fma(x, k.x, k.y); x = fma(x, k.x, k.y); x = fma(x, k.x, k.y);\n"
"#define C32 C4 C4 C4 C4 C4 C4 C4 C4\n"
"kernel void chain(device float *o [[buffer(0)]], constant float4 &k [[buffer(1)]], constant uint &n [[buffer(2)]], uint i [[thread_position_in_grid]]) {\n"
"  float x = float(i); for (uint r = 0; r < n; r++) { C32 C32 C32 C32 C32 C32 C32 C32 } o[i] = x; }\n"
"#define D a = fma(a, k.x, k.y); b = fma(b, k.x, k.y);\n"
"#define D8 D D D D D D D D\n"
"kernel void rate(device float *o [[buffer(0)]], constant float4 &k [[buffer(1)]], constant uint &n [[buffer(2)]], uint i [[thread_position_in_grid]]) {\n"
"  float4 a = float4(i & 255), b = a + 1; for (uint r = 0; r < n; r++) { D8 D8 D8 D8 } o[i] = a.x + a.y + a.z + a.w + b.x + b.y + b.z + b.w; }\n"
"kernel void one(device uint *o [[buffer(0)]], uint i [[thread_position_in_grid]]) { o[i] += 1; }\n"
"struct V { float4 p [[position]]; };\n"
"vertex V vs(uint v [[vertex_id]]) { V o; o.p = float4(v == 1 ? 3 : -1, v == 2 ? 3 : -1, 0, 1); return o; }\n"
"fragment float4 fs() { return float4(1.0 / 255, 0, 0, 1.0 / 255); }\n";

typedef void (^Enc)(id<MTLCommandBuffer>, uint32_t);
// the time of one command buffer with n repeats, at least `want` seconds long; returns seconds per repeat
static double measure(id<MTLCommandQueue> q, double want, uint32_t n, uint32_t max, uint32_t *used, Enc e)
{
	for (;;) {
		id<MTLCommandBuffer> cb = [q commandBuffer];
		e(cb, n);
		double t0 = now();
		[cb commit];
		[cb waitUntilCompleted];
		double t = now() - t0;
		if (cb.status != MTLCommandBufferStatusCompleted) { bad([NSString stringWithFormat:@"command buffer: %@", cb.error]); return 0; }
		if (t >= want || n >= max) { *used = n; return t / n; }
		double f = t > 1e-4 ? want * 1.3 / t : 16;
		n = MAX(n + 1, (uint32_t)MIN((double)max, n * MAX(1.5, MIN(16, f))));     // 1 * 1.5 is 1 again: it never ended when one repeat took nearly `want`
	}
}

int main(int argc, char **argv)
{
	@autoreleasepool {
		bool compute = argc < 2 || !strcmp(argv[1], "compute"), draw = argc < 2 || !strcmp(argv[1], "draw"), copies = compute || !strcmp(argv[1], "copy");
		id<MTLDevice> d = MTLCreateSystemDefaultDevice();
		if (!d) { printf("bench FAILED: no Metal device\n"); return 100; }
		printf("bench device: %s\n", d.name.UTF8String);
		id<MTLCommandQueue> q = [d newCommandQueue];
		NSError *e = nil;
		id<MTLLibrary> lib = [d newLibraryWithSource:kSrc options:nil error:&e];
		if (!lib) { bad([NSString stringWithFormat:@"library: %@", e]); return 1; }
		NSMutableDictionary<NSString *, id<MTLComputePipelineState>> *p = [NSMutableDictionary new];
		for (NSString *n in @[@"chain", @"rate", @"one"]) if (!(p[n] = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:n] error:&e])) { bad([NSString stringWithFormat:@"%@: %@", n, e]); return 1; }
		float k[4] = {0.5f, 1.0f, 0, 0}; // x -> x/2 + 1 goes to 2 whatever it starts from
		float *kp = k;
		uint32_t used = 0;

		id<MTLBuffer> cnt = [d newBufferWithLength:4096 options:MTLResourceStorageModeShared];
		const int N = 300;
		double *ts = calloc(N, sizeof *ts);
		for (int i = 0; i < N; i++) ts[i] = measure(q, 0, 1, 1, &used, ^(id<MTLCommandBuffer> cb, uint32_t n) {
			id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder]; [c setComputePipelineState:p[@"one"]]; [c setBuffer:cnt offset:0 atIndex:0];
			[c dispatchThreads:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)]; [c endEncoding]; });
		qsort_b(ts, N, sizeof *ts, ^int(const void *a, const void *b) { double x = *(double *)a, y = *(double *)b; return x < y ? -1 : x > y; });
		if (*(uint32_t *)cnt.contents != (uint32_t)N) bad(@"round trip: wrong count");
		double rt = ts[N / 2];
		printf("bench round trip: %.1f us median, %.1f us worst of %d\n", rt * 1e6, ts[N - 1] * 1e6, N);

		if (compute) {
		const uint32_t T = 1u << 20;
		id<MTLBuffer> o = [d newBufferWithLength:T * 4 options:MTLResourceStorageModeShared];
		void (^check)(NSString *, uint32_t, float) = ^(NSString *what, uint32_t count, float v) {
			float *f = o.contents; uint32_t w = 0; for (uint32_t i = 0; i < count; i++) w += fabsf(f[i] - v) > 1e-3f;
			if (w) bad([NSString stringWithFormat:@"%@: %u of %u values wrong", what, w, count]); memset(o.contents, 0, T * 4); };
		Enc chain = ^(id<MTLCommandBuffer> cb, uint32_t n) {
			id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder]; [c setComputePipelineState:p[@"chain"]]; [c setBuffer:o offset:0 atIndex:0];
			[c setBytes:kp length:16 atIndex:1]; [c setBytes:&n length:4 atIndex:2];
			[c dispatchThreads:MTLSizeMake(32, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)]; [c endEncoding]; };
		double s = measure(q, 0.15, 1000, 1u << 22, &used, chain) / 256;
		check(@"chain", 32, 2);
		if (s > 0) printf("bench chain: %.4f ns per step, %u steps; at 3 cycles a step that is a clock of %.0f MHz (GB206 only)\n", s * 1e9, used * 256, 3 / s / 1e6);

		Enc rate = ^(id<MTLCommandBuffer> cb, uint32_t n) {
			id<MTLComputeCommandEncoder> c = [cb computeCommandEncoder]; [c setComputePipelineState:p[@"rate"]]; [c setBuffer:o offset:0 atIndex:0];
			[c setBytes:kp length:16 atIndex:1]; [c setBytes:&n length:4 atIndex:2];
			[c dispatchThreads:MTLSizeMake(T, 1, 1) threadsPerThreadgroup:MTLSizeMake(256, 1, 1)]; [c endEncoding]; };
		s = measure(q, 0.15, 4, 1u << 20, &used, rate);
		check(@"multiply-add", T, 16);
		if (s > 0) printf("bench multiply-add: %.0f billion operations per second (32-bit)\n", 2.0 * 256 * T / s / 1e9);

		}
		if (copies) {
		double s;
		const NSUInteger M = 128u << 20;
		id<MTLBuffer> a = [d newBufferWithLength:M options:MTLResourceStorageModePrivate], b = [d newBufferWithLength:M options:MTLResourceStorageModePrivate];
		id<MTLBuffer> sh = [d newBufferWithLength:M options:MTLResourceStorageModeShared], back = [d newBufferWithLength:M options:MTLResourceStorageModeShared];
		if (!a || !b || !sh || !back) bad(@"copy: no memory");
		else {
			uint32_t *w = sh.contents; for (NSUInteger i = 0; i < M / 4; i++) w[i] = (uint32_t)i * 2654435761u;
			struct { const char *n; id<MTLBuffer> from, to; } c[3] = {{"from processor memory to the device", sh, a}, {"inside the device", a, b}, {"from the device to processor memory", b, back}};
			for (int i = 0; i < 3; i++) {
				id<MTLBuffer> from = c[i].from, to = c[i].to;
				Enc copy = ^(id<MTLCommandBuffer> cb, uint32_t n) {
					id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder]; for (uint32_t r = 0; r < n; r++) [bl copyFromBuffer:from sourceOffset:0 toBuffer:to destinationOffset:0 size:M]; [bl endEncoding]; };
				(void)measure(q, 0, 1, 1, &used, copy); // the first touch of the pages is not the copy's speed
				s = measure(q, 0.1, 1, 512, &used, copy);
				if (s > 0) printf("bench copy %s: %.1f GB/s\n", c[i].n, M / s / 1e9);
				// the same with the card's copy engine instead of a shader; only NVK knows the switch, elsewhere the figure is the same
				setenv("NVK_COPY", "ce", 1);
				(void)measure(q, 0, 1, 1, &used, copy);
				s = measure(q, 0.1, 1, 512, &used, copy);
				unsetenv("NVK_COPY");
				if (s > 0) printf("bench copy engine %s: %.1f GB/s\n", c[i].n, M / s / 1e9);
			}
			if (memcmp(sh.contents, back.contents, M)) bad(@"copy: wrong data");
		}

		}
		if (draw) {
		MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:2560 height:1440 mipmapped:NO];
		td.usage = MTLTextureUsageRenderTarget; td.storageMode = MTLStorageModePrivate;
		id<MTLTexture> tex = [d newTextureWithDescriptor:td];
		MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
		rd.vertexFunction = [lib newFunctionWithName:@"vs"]; rd.fragmentFunction = [lib newFunctionWithName:@"fs"];
		rd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm; rd.colorAttachments[0].blendingEnabled = YES;
		rd.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOne; rd.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOne;
		id<MTLRenderPipelineState> rp = [d newRenderPipelineStateWithDescriptor:rd error:&e];
		if (!tex || !rp) bad([NSString stringWithFormat:@"fill: %@", e]);
		else {
			double s = measure(q, 0.1, 8, 1u << 15, &used, ^(id<MTLCommandBuffer> cb, uint32_t n) {
				MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
				pd.colorAttachments[0].texture = tex; pd.colorAttachments[0].loadAction = MTLLoadActionClear; pd.colorAttachments[0].storeAction = MTLStoreActionStore;
				id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pd]; [r setRenderPipelineState:rp];
				for (uint32_t i = 0; i < n; i++) [r drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3]; [r endEncoding]; });
			id<MTLBuffer> px = [d newBufferWithLength:2560 * 1440 * 4 options:MTLResourceStorageModeShared];
			id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
			[bl copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(2560, 1440, 1) toBuffer:px destinationOffset:0 destinationBytesPerRow:2560 * 4 destinationBytesPerImage:0];
			[bl endEncoding]; [cb commit]; [cb waitUntilCompleted];
			uint8_t want = (uint8_t)MIN(255, used), *f = px.contents; uint32_t w = 0;
			for (uint32_t i = 0; i < 2560 * 1440; i++) w += f[4 * i + 2] != want;
			if (w) bad([NSString stringWithFormat:@"fill: %u pixels wrong, first %u, want %u", w, f[2], want]);
			if (s > 0) printf("bench fill: %.2f billion blended pixels per second; a whole 2560x1440 picture in %.3f ms\n", 2560 * 1440 / s / 1e9, s * 1e3);
		}
		}
		printf("bench: %d failed\n", fails);
		return fails ? 1 : 0;
	}
}
