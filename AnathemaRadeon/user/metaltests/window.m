// SPDX-License-Identifier: MIT
// mtlwin: a spinning triangle in a window through CAMetalLayer and the Metal device (spec 06 T2-G4): nextDrawable,
// a render pass into the drawable, presentDrawable, commit, every frame. Prints the frame rate, nextDrawable
// timeouts and how many presented handlers ran. Run it in the user's GUI session, e.g.
//   launchctl asuser 501 sudo -u USER env ANATHEMA_METAL=1 ./mtlwin [--frames N] [--size WxH] [--seconds S] [--windows N]
// (--seconds 0: until killed; the window title shows the frame rate)
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>
#include <math.h>
#include <stdatomic.h>

static NSString *const kSource = @"#include <metal_stdlib>\n"
	"using namespace metal;\n"
	"struct VOut { float4 pos [[position]]; float3 color; };\n"
	"vertex VOut tri_vs(uint vid [[vertex_id]], const device packed_float2 *pos [[buffer(0)]], const device packed_float3 *col [[buffer(1)]]) {\n"
	"  VOut o; o.pos = float4(pos[vid], 0.0, 1.0); o.color = col[vid]; return o; }\n"
	"fragment float4 tri_fs(VOut in [[stage_in]]) { return float4(in.color, 1.0); }\n";

static int gFrames = 300, gW = 1280, gH = 800, gWindows = 1;
static double gSeconds = -1;
static atomic_int gPresented, gTimeouts, gDone, gErrors;

@interface Renderer : NSObject
@property(nonatomic, strong) CAMetalLayer *layer;
@property(nonatomic, strong) NSWindow *window;
@property(nonatomic) int index;
- (void)runOn:(id<MTLDevice>)dev;
@end

@implementation Renderer
- (void)runOn:(id<MTLDevice>)dev
{
	NSError *e = nil;
	id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:nil error:&e];
	MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
	pd.vertexFunction = [lib newFunctionWithName:@"tri_vs"];
	pd.fragmentFunction = [lib newFunctionWithName:@"tri_fs"];
	pd.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
	id<MTLRenderPipelineState> pso = [dev newRenderPipelineStateWithDescriptor:pd error:&e];
	if (!pso) {
		printf("window %d: pipeline: %s\n", _index, e.description.UTF8String);
		atomic_fetch_add(&gErrors, 1);
		atomic_fetch_add(&gDone, 1);
		return;
	}
	id<MTLCommandQueue> q = [dev newCommandQueue];
	const float col[9] = {1, 0.2f, 0.2f, 0.2f, 1, 0.2f, 0.2f, 0.4f, 1};
	CFTimeInterval t0 = CACurrentMediaTime(), lastTitle = t0;
	int frame = 0, sinceTitle = 0;
	double waitNext = 0, waitSince = 0;
	// MTLWIN_TRACE=SECONDS: a line per interval with the frame rate, the nextDrawable wait and how many distinct
	// surfaces/textures CoreAnimation handed out so far (does its drawable pool grow?)
	double traceEvery = getenv("MTLWIN_TRACE") ? atof(getenv("MTLWIN_TRACE")) : 0;
	if (getenv("MTLWIN_TRACE") && traceEvery <= 0) traceEvery = 2;
	NSMutableSet *surfaces = [NSMutableSet set], *textures = [NSMutableSet set];
	CFTimeInterval lastTrace = t0;
	int sinceTrace = 0;
	id<MTLCommandBuffer> last = nil;
	for (;;) {
		double el = CACurrentMediaTime() - t0;
		if (gSeconds > 0 ? el >= gSeconds : gSeconds < 0 ? frame >= gFrames : NO)
			break;
		@autoreleasepool {
			CFTimeInterval w0 = CACurrentMediaTime();
			id<CAMetalDrawable> d = [_layer nextDrawable];
			waitNext += CACurrentMediaTime() - w0;
			waitSince += CACurrentMediaTime() - w0;
			if (traceEvery > 0 && d) {
				[surfaces addObject:@(IOSurfaceGetID(d.texture.iosurface))];
				[textures addObject:[NSValue valueWithPointer:(__bridge void *)d.texture]];
			}
			if (!d) {
				atomic_fetch_add(&gTimeouts, 1);
				continue;
			}
			float a = (float)(el * 1.5 + _index);
			float p[6];
			for (int i = 0; i < 3; i++) {
				float ang = a + i * 2.0943951f;
				p[2 * i] = 0.7f * cosf(ang);
				p[2 * i + 1] = 0.7f * sinf(ang);
			}
			if (frame == 5 && getenv("MTLWIN_PROBE")) { // CPU read speed of a drawable's surface vs a surface of our own
				IOSurfaceRef s = d.texture.iosurface;
				size_t n = IOSurfaceGetAllocSize(s);
				void *buf = malloc(n);
				IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL);
				CFTimeInterval r0 = CACurrentMediaTime();
				memcpy(buf, IOSurfaceGetBaseAddress(s), n);
				double ms = (CACurrentMediaTime() - r0) * 1e3;
				IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
				NSDictionary *props = @{(id)kIOSurfaceWidth: @(gW), (id)kIOSurfaceHeight: @(gH), (id)kIOSurfaceBytesPerElement: @4,
				                        (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA')};
				IOSurfaceRef mine = IOSurfaceCreate((__bridge CFDictionaryRef)props);
				IOSurfaceLock(mine, 0, NULL);
				memset(IOSurfaceGetBaseAddress(mine), 1, IOSurfaceGetAllocSize(mine));
				r0 = CACurrentMediaTime();
				memcpy(buf, IOSurfaceGetBaseAddress(mine), IOSurfaceGetAllocSize(mine) < n ? IOSurfaceGetAllocSize(mine) : n);
				double ms2 = (CACurrentMediaTime() - r0) * 1e3;
				IOSurfaceUnlock(mine, 0, NULL);
				CFDictionaryRef all = IOSurfaceCopyAllValues(s);
				printf("drawable surface: %zu bytes, pitch %zu, format %.4s, read %.2f ms; own surface read %.2f ms; values %s\n", n,
				       IOSurfaceGetBytesPerRow(s), (char *)&(uint32_t){CFSwapInt32HostToBig(IOSurfaceGetPixelFormat(s))}, ms, ms2,
				       [[(__bridge NSDictionary *)all description] UTF8String]);
				if (all) CFRelease(all);
				CFRelease(mine);
				free(buf);
			}
			if (getenv("MTLWIN_STRIP")) // experiment: no colour attachments on the drawable's surface
				IOSurfaceRemoveAllValues(d.texture.iosurface);
			MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
			rp.colorAttachments[0].texture = d.texture;
			rp.colorAttachments[0].loadAction = MTLLoadActionClear;
			rp.colorAttachments[0].storeAction = MTLStoreActionStore;
			rp.colorAttachments[0].clearColor = MTLClearColorMake(0.08, 0.08, 0.12, 1);
			id<MTLCommandBuffer> cb = [q commandBuffer];
			id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:rp];
			[en setRenderPipelineState:pso];
			[en setVertexBytes:p length:sizeof p atIndex:0];
			[en setVertexBytes:col length:sizeof col atIndex:1];
			[en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
			[en endEncoding];
			[d addPresentedHandler:^(id<MTLDrawable> dr) { atomic_fetch_add(&gPresented, 1); }];
			const char *pm = getenv("MTLWIN_PRESENT");
			if (pm && !strcmp(pm, "tx")) { // presentsWithTransaction: the drawable goes out with a CATransaction
				[cb commit];
				[cb waitUntilScheduled];
				[CATransaction begin];
				[d present];
				[CATransaction commit];
			} else if (pm && !strcmp(pm, "after")) { // the app presents on its own thread once the frame is complete
				[cb commit];
				[cb waitUntilCompleted];
				[d present];
			} else {
				[cb presentDrawable:d];
				[cb commit];
			}
			last = cb;
			frame++;
			sinceTitle++;
			sinceTrace++;
		}
		CFTimeInterval now = CACurrentMediaTime();
		if (traceEvery > 0 && now - lastTrace >= traceEvery) {
			printf("  t %.2f s: %.1f fps, nextDrawable %.1f ms/frame, %lu surfaces, %lu textures so far\n", now - t0, sinceTrace / (now - lastTrace),
			       sinceTrace ? waitSince / sinceTrace * 1e3 : 0, (unsigned long)surfaces.count, (unsigned long)textures.count);
			fflush(stdout);
			lastTrace = now;
			sinceTrace = 0;
			waitSince = 0;
		}
		if (now - lastTitle >= 2) {
			double fps = sinceTitle / (now - lastTitle);
			NSString *title = [NSString stringWithFormat:@"mtlwin %d: %.1f fps (%@)", _index, fps, dev.name];
			if (getenv("MTLWIN_TRACE_WINDOW")) {
				__block NSWindowOcclusionState occ = 0;
				__block BOOL active = NO, key = NO;
				NSWindow *ww = _window;
				dispatch_sync(dispatch_get_main_queue(), ^{
					occ = ww.occlusionState;
					active = NSApp.isActive;
					key = ww.isKeyWindow;
				});
				printf("  %.1f s: %.1f fps (visible %d, app active %d, key %d)\n", now - t0, fps, (occ & NSWindowOcclusionStateVisible) != 0, active, key);
				fflush(stdout);
			}
			NSWindow *w = _window;
			if (!getenv("MTLWIN_NOTITLE"))
				dispatch_async(dispatch_get_main_queue(), ^{ w.title = title; });
			lastTitle = now;
			sinceTitle = 0;
		}
	}
	[last waitUntilCompleted];
	double el = CACurrentMediaTime() - t0;
	printf("window %d: %d frames in %.2f s = %.1f fps (%dx%d); %.1f ms per frame in nextDrawable\n", _index, frame, el, frame / el, gW, gH,
	       frame ? waitNext / frame * 1e3 : 0);
	fflush(stdout);
	atomic_fetch_add(&gDone, 1);
}
@end

int main(int argc, char **argv)
{
	@autoreleasepool {
		for (int i = 1; i < argc; i++) {
			if (!strcmp(argv[i], "--frames") && i + 1 < argc) gFrames = atoi(argv[++i]);
			else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) gSeconds = atof(argv[++i]);
			else if (!strcmp(argv[i], "--windows") && i + 1 < argc) gWindows = atoi(argv[++i]);
			else if (!strcmp(argv[i], "--size") && i + 1 < argc) sscanf(argv[++i], "%dx%d", &gW, &gH);
		}
		id<MTLDevice> dev = zenDevice();
		if (!dev) {
			printf("FAIL no Metal device (ANATHEMA_METAL=1?)\n");
			return 100;
		}
		printf("device %s\n", dev.name.UTF8String);
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
		// no App Nap: a background-launched loop would otherwise drop to ~1 fps
		id activity = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
		                                                             reason:@"frame loop"];
		(void)activity;
		NSMutableArray *rs = [NSMutableArray array];
		for (int i = 0; i < gWindows; i++) {
			NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(60 + 40 * i, 60 + 40 * i, gW, gH)
			                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable
			                                            backing:NSBackingStoreBuffered
			                                              defer:NO];
			w.title = @"mtlwin";
			if (getenv("MTLWIN_NOSHADOW")) w.hasShadow = NO; // the shadow-box experiment (results/shadow-5)
			CAMetalLayer *l = [CAMetalLayer layer];
			l.device = dev;
			l.pixelFormat = MTLPixelFormatBGRA8Unorm;
			l.framebufferOnly = YES;
			l.contentsScale = 1;
			l.drawableSize = CGSizeMake(gW, gH);
			if (getenv("MTLWIN_NOSYNC")) l.displaySyncEnabled = NO;
			if (getenv("MTLWIN_OPAQUE")) l.opaque = YES;
			if (getenv("MTLWIN_SRGB")) l.colorspace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
			if (getenv("MTLWIN_DISPLAYCS")) l.colorspace = CGDisplayCopyColorSpace(CGMainDisplayID());
			if (getenv("MTLWIN_PRESENT") && !strcmp(getenv("MTLWIN_PRESENT"), "tx")) l.presentsWithTransaction = YES;
			if (getenv("MTLWIN_DRAWABLES")) l.maximumDrawableCount = atoi(getenv("MTLWIN_DRAWABLES"));
			w.contentView.wantsLayer = YES;
			w.contentView.layer = l;
			[w makeKeyAndOrderFront:nil];
			Renderer *r = [Renderer new];
			r.layer = l;
			r.window = w;
			r.index = i;
			[rs addObject:r];
		}
		[NSApp activateIgnoringOtherApps:YES];
		for (Renderer *r in rs)
			[NSThread detachNewThreadWithBlock:^{ [r runOn:dev]; }];
		// the main thread runs the event loop until every renderer is done
		while (atomic_load(&gDone) < gWindows) {
			@autoreleasepool {
				NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]
				                                    inMode:NSDefaultRunLoopMode dequeue:YES];
				if (ev) [NSApp sendEvent:ev];
			}
		}
		// presented handlers come from CoreAnimation after presentation: give the last ones time
		for (int i = 0; i < 40 && atomic_load(&gPresented) < gFrames * gWindows && gSeconds < 0; i++)
			[[NSRunLoop mainRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
		printf("presented handlers %d, nextDrawable timeouts %d, errors %d\n", atomic_load(&gPresented), atomic_load(&gTimeouts),
		       atomic_load(&gErrors));
		return atomic_load(&gErrors) || atomic_load(&gTimeouts) || !atomic_load(&gPresented) ? 1 : 0;
	}
}
