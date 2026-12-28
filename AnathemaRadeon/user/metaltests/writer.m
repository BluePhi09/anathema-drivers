// SPDX-License-Identifier: MIT
/* writer: the GPU draws a picture whose every byte is known into an IOSurface; then the surface goes to the reader
 * (reader.m, its parent) over XPC, and both must read the same. Started by reader, not by hand. */
#import "metal-local.h"
#import "share.h"

static NSString *const kSource = @"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"vertex float4 vs(uint v [[vertex_id]]) { return float4(v == 1 ? 3.0 : -1.0, v == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n"
	"fragment float4 fs(float4 p [[position]]) { uint2 q = uint2(p.xy);\n"
	"  return float4(float(q.x), float(q.y), float(q.x ^ q.y), 255.0) / 255.0; }\n";

int main(void) {
	@autoreleasepool {
		id<MTLDevice> dev = testDevice();
		if (!dev) return 1;
		IOSurfaceRef s = IOSurfaceCreate((__bridge CFDictionaryRef)@{ (id)kIOSurfaceWidth: @256, (id)kIOSurfaceHeight: @256,
			(id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA') });
		NSError *err = nil;
		id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:nil error:&err];
		MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
		pd.vertexFunction = [lib newFunctionWithName:@"vs"];
		pd.fragmentFunction = [lib newFunctionWithName:@"fs"];
		pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
		id<MTLRenderPipelineState> pso = lib ? [dev newRenderPipelineStateWithDescriptor:pd error:&err] : nil;
		MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:256 height:256 mipmapped:NO];
		td.usage = MTLTextureUsageRenderTarget;
		id<MTLTexture> tex = s ? [dev newTextureWithDescriptor:td iosurface:s plane:0] : nil;
		if (!pso || !tex) { printf("FAIL setup: %s\n", err.localizedDescription.UTF8String ?: "no surface or texture"); return 2; }
		MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
		rp.colorAttachments[0].texture = tex;
		rp.colorAttachments[0].loadAction = MTLLoadActionClear;
		rp.colorAttachments[0].storeAction = MTLStoreActionStore;
		id<MTLCommandBuffer> cb = [[dev newCommandQueue] commandBuffer];
		id<MTLRenderCommandEncoder> enc = [cb renderCommandEncoderWithDescriptor:rp];
		[enc setRenderPipelineState:pso];
		[enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
		[enc endEncoding];
		[cb commit];
		[cb waitUntilCompleted];
		unsigned wrong = 0;
		if (cb.status != MTLCommandBufferStatusCompleted || IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL)) { puts("FAIL drawing"); return 3; }
		const unsigned char *p = IOSurfaceGetBaseAddress(s);
		for (unsigned y = 0; y < 256; y++)
			for (unsigned x = 0; x < 256; x++) {
				const unsigned char *q = p + y * IOSurfaceGetBytesPerRow(s) + 4 * x;
				wrong += q[0] != (x ^ y) || q[1] != y || q[2] != x || q[3] != 255;
			}
		IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
		printf("%s picture drawn into an IOSurface: %u of 65536 pixels wrong\n", wrong ? "FAIL" : "PASS", wrong);
		bool ok = shareFrame(s);
		printf("%s the same picture read by another process\n", ok ? "PASS" : "FAIL");
		return wrong || !ok ? 4 : 0;
	}
}
