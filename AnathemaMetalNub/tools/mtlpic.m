// SPDX-License-Identifier: MIT
// mtlpic FILE.png [WIDTH HEIGHT]: draws a picture with the Metal device and reads it back: shapes, and the device's own name as text. Public API only.
// The text is made by Core Text on the processor and reaches the picture as a texture; everything else comes out of shaders. Prints "pic ..." lines.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreText/CoreText.h>
#import <ImageIO/ImageIO.h>

static NSString *const kSrc = @"#include <metal_stdlib>\nusing namespace metal;\n"
"struct U { float4 rect; float4 a; float4 b; float2 size; int kind; float turn; };\n"
"struct V { float4 p [[position]]; float2 q; float2 t; };\n"
"vertex V vs(uint v [[vertex_id]], constant U &u [[buffer(0)]]) {\n"
"  float2 c = float2(v & 1, v >> 1), px = u.rect.xy + c * u.rect.zw; V o; o.t = c; o.q = (c * 2 - 1) * float2(u.rect.z / u.rect.w, 1);\n"
"  o.p = float4(px.x / u.size.x * 2 - 1, 1 - px.y / u.size.y * 2, 0, 1); return o; }\n"
"static float3 hue(float h) { return clamp(abs(fract(h + float3(0, 2.0 / 3, 1.0 / 3)) * 6 - 3) - 1, 0.0, 1.0); }\n"
"static float cover(float d) { return clamp(0.5 - d / max(fwidth(d), 1e-5), 0.0, 1.0); }\n"
"static float poly(float2 q, float n, float r) { float a = atan2(q.x, q.y), s = 6.2831853 / n; return cos(floor(0.5 + a / s) * s - a) * length(q) - r; }\n"
"fragment float4 fs(V in [[stage_in]], constant U &u [[buffer(0)]], texture2d<float> tx [[texture(0)]], sampler sm [[sampler(0)]]) {\n"
"  float c = cos(u.turn), s = sin(u.turn); float2 q = float2(c * in.q.x - s * in.q.y, s * in.q.x + c * in.q.y);\n"
"  switch (u.kind) {\n"
"  case 0: { float3 k = mix(u.a.rgb, u.b.rgb, in.t.y); float g = exp(-3 * length(in.q - float2(0.9, -0.5))); return float4(k + g * float3(0.25, 0.2, 0.35), 1); }\n"
"  case 1: { float d = length(q) - 0.95; float z = sqrt(max(0.0, 0.9025 - dot(q, q))); float3 n = normalize(float3(q.x, -q.y, z) + 1e-5); float l = max(0.0, dot(n, normalize(float3(-0.5, 0.6, 0.7))));\n"
"            return float4(u.a.rgb * (0.15 + 0.85 * l) + pow(l, 40) * 0.8, cover(d)); }\n"
"  case 2: { float d = poly(q, 3, 0.47); float3 k = float3(saturate(0.5 - q.y), saturate(0.5 + 0.8 * q.x), saturate(0.5 - 0.8 * q.x)); return float4(k * 1.2, cover(d)); }\n"
"  case 3: { float d = abs(length(q) - 0.72) - 0.2; return float4(hue(atan2(q.y, q.x) / 6.2831853), cover(d)); }\n"
"  case 4: { float2 r = abs(q) - 0.45; float d = length(max(r, 0.0)) + min(max(r.x, r.y), 0.0) - 0.2; return float4(mix(u.a.rgb, u.b.rgb, saturate(0.5 + 0.5 * (q.x + q.y))), cover(d)); }\n"
"  case 5: { float d = poly(q, 6, 0.8); float g = 0.5 + 0.5 * cos(40 * poly(q, 6, 0.0)); return float4(mix(u.a.rgb, u.b.rgb, g), cover(d)); }\n"
"  default: return tx.sample(sm, in.t) * u.a; } }\n";
typedef struct { float rect[4], a[4], b[4], size[2]; int kind; float turn; } U; // 64 bytes, as in the shader

static int fail(NSString *s) { printf("pic FAILED: %s\n", s.UTF8String); return 1; }

int main(int argc, char **argv)
{
	@autoreleasepool {
		if (argc < 2) { puts("mtlpic FILE.png [WIDTH HEIGHT]"); return 2; }
		const uint32_t w = argc > 3 ? atoi(argv[2]) : 1920, h = argc > 3 ? atoi(argv[3]) : 1200;
		id<MTLDevice> d = MTLCreateSystemDefaultDevice();
		if (!d) return fail(@"no Metal device");
		printf("pic device: %s\n", d.name.UTF8String);
		NSError *e = nil; id<MTLCommandQueue> q = [d newCommandQueue];
		id<MTLLibrary> lib = [d newLibraryWithSource:kSrc options:nil error:&e];
		if (!lib) return fail([NSString stringWithFormat:@"library: %@", e]);
		MTLRenderPipelineDescriptor *rd = [MTLRenderPipelineDescriptor new];
		rd.vertexFunction = [lib newFunctionWithName:@"vs"]; rd.fragmentFunction = [lib newFunctionWithName:@"fs"];
		MTLRenderPipelineColorAttachmentDescriptor *ca = rd.colorAttachments[0];
		ca.pixelFormat = MTLPixelFormatBGRA8Unorm; ca.blendingEnabled = YES; ca.sourceRGBBlendFactor = MTLBlendFactorSourceAlpha; ca.destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
		ca.sourceAlphaBlendFactor = MTLBlendFactorOne; ca.destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
		id<MTLRenderPipelineState> ps = [d newRenderPipelineStateWithDescriptor:rd error:&e];
		if (!ps) return fail([NSString stringWithFormat:@"pipeline: %@", e]);

		// the text: white letters, their cover in the alpha
		const uint32_t tw = w, th = h / 4; CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB(); NSMutableData *td = [NSMutableData dataWithLength:tw * th * 4];
		CGContextRef tc = CGBitmapContextCreate(td.mutableBytes, tw, th, 8, tw * 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
		NSArray<NSString *> *lines = @[d.name, [NSString stringWithFormat:@"macOS %@, drawn through Metal and read back", NSProcessInfo.processInfo.operatingSystemVersionString]];
		for (int i = 0; i < 2; i++) {
			CTFontRef f = CTFontCreateWithName(CFSTR("Helvetica-Bold"), i ? th * 0.13 : th * 0.28, NULL); CGColorRef white = CGColorCreateGenericRGB(1, 1, 1, 1);
			NSAttributedString *as = [[NSAttributedString alloc] initWithString:lines[i] attributes:@{(__bridge id)kCTFontAttributeName: (__bridge id)f, (__bridge id)kCTForegroundColorAttributeName: (__bridge id)white}];
			CTLineRef l = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)as); double wide = CTLineGetTypographicBounds(l, NULL, NULL, NULL);
			CGContextSetTextPosition(tc, (tw - wide) / 2, i ? th * 0.22 : th * 0.5); CTLineDraw(l, tc); CFRelease(l); CFRelease(f); CGColorRelease(white);
		}
		CGContextFlush(tc); uint32_t ink = 0; const uint8_t *tb = td.bytes; for (uint32_t i = 0; i < tw * th; i++) ink += tb[4 * i + 3] > 127;
		if (ink < 500) return fail(@"no text was made");
		MTLTextureDescriptor *x = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:tw height:th mipmapped:NO]; x.usage = MTLTextureUsageShaderRead;
		id<MTLTexture> text = [d newTextureWithDescriptor:x]; [text replaceRegion:MTLRegionMake2D(0, 0, tw, th) mipmapLevel:0 withBytes:tb bytesPerRow:tw * 4];
		x = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO]; x.usage = MTLTextureUsageRenderTarget; x.storageMode = MTLStorageModePrivate;
		id<MTLTexture> pic = [d newTextureWithDescriptor:x]; MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new]; sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
		id<MTLSamplerState> sm = [d newSamplerStateWithDescriptor:sd]; id<MTLBuffer> out = [d newBufferWithLength:(NSUInteger)w * h * 4 options:MTLResourceStorageModeShared];
		if (!text || !pic || !sm || !out) return fail(@"no memory");

		float s = h * 0.3f, y = h * 0.17f, gap = (w - 5 * s) / 6; U u[7];
		for (int i = 0; i < 7; i++) u[i] = (U){{0, 0, w, h}, {1, 1, 1, 1}, {1, 1, 1, 1}, {w, h}, i, 0};
		for (int i = 1; i < 6; i++) { u[i].rect[0] = gap + (i - 1) * (s + gap); u[i].rect[1] = y + (i & 1 ? 0 : h * 0.1f); u[i].rect[2] = u[i].rect[3] = s; }
		u[0].a[0] = 0.05f; u[0].a[1] = 0.07f; u[0].a[2] = 0.2f; u[0].b[0] = 0.35f; u[0].b[1] = 0.1f; u[0].b[2] = 0.35f;
		u[1].a[0] = 0.95f; u[1].a[1] = 0.3f; u[1].a[2] = 0.2f; u[4].a[0] = 0.1f; u[4].a[1] = 0.8f; u[4].a[2] = 0.5f; u[4].b[0] = 0.1f; u[4].b[1] = 0.35f; u[4].b[2] = 0.95f; u[4].turn = 0.35f;
		u[5].a[0] = 1; u[5].a[1] = 0.8f; u[5].a[2] = 0.1f; u[5].b[0] = 0.9f; u[5].b[1] = 0.35f; u[5].b[2] = 0.05f; u[6].rect[1] = h * 0.68f; u[6].rect[3] = th;
		id<MTLCommandBuffer> cb = [q commandBuffer]; MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor];
		pd.colorAttachments[0].texture = pic; pd.colorAttachments[0].loadAction = MTLLoadActionClear; pd.colorAttachments[0].storeAction = MTLStoreActionStore;
		id<MTLRenderCommandEncoder> r = [cb renderCommandEncoderWithDescriptor:pd]; [r setRenderPipelineState:ps]; [r setFragmentTexture:text atIndex:0]; [r setFragmentSamplerState:sm atIndex:0];
		for (int i = 0; i < 7; i++) { [r setVertexBytes:&u[i] length:sizeof u[i] atIndex:0]; [r setFragmentBytes:&u[i] length:sizeof u[i] atIndex:0]; [r drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4]; }
		[r endEncoding]; id<MTLBlitCommandEncoder> bl = [cb blitCommandEncoder];
		[bl copyFromTexture:pic sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1) toBuffer:out destinationOffset:0 destinationBytesPerRow:w * 4 destinationBytesPerImage:0];
		[bl endEncoding]; [cb commit]; [cb waitUntilCompleted];
		if (cb.status != MTLCommandBufferStatusCompleted) return fail([NSString stringWithFormat:@"command buffer: %@", cb.error]);

		CGContextRef oc = CGBitmapContextCreate(out.contents, w, h, 8, w * 4, cs, (CGBitmapInfo)kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little); CGImageRef im = CGBitmapContextCreateImage(oc);
		CGImageDestinationRef to = CGImageDestinationCreateWithURL((__bridge CFURLRef)[NSURL fileURLWithPath:@(argv[1])], CFSTR("public.png"), 1, NULL);
		if (!im || !to) return fail(@"no picture file"); CGImageDestinationAddImage(to, im, NULL); if (!CGImageDestinationFinalize(to)) return fail(@"the picture was not written");
		printf("pic: %ux%u written, %u points of text\n", w, h, ink);
		return 0;
	}
}
