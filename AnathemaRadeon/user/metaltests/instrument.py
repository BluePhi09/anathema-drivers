"""Instrument a copy of the Update 11 window, never the shared Metal runtime."""
from pathlib import Path
import sys, plistlib
dest = Path(sys.argv[1])
s = (dest.parent/'zen-window11/window.m').read_text()
def change(old, new):
    global s
    if s.count(old)!=1:
        raise ValueError(old)
    s=s.replace(old,new)

change('static atomic_int gPresented',r'''static atomic_int doneCount, presentedCount;
static atomic_llong completeUS, presentUS;
static bool offscreen;
static atomic_int gPresented''')
change('id<MTLDevice> dev = zenDevice();',r'''offscreen=getenv("ZEN_OFFSCREEN")!=NULL;
        setvbuf(stdout,NULL,_IONBF,0);
        if(gWindows!=1 || gW!=640 || gH!=480 || gSeconds<=0) return 101;
        id<MTLDevice> dev = zenDevice();''')
change('[w makeKeyAndOrderFront:nil];','if(!offscreen) [w makeKeyAndOrderFront:nil];')
change('[NSApp activateIgnoringOtherApps:YES];','if(!offscreen) [NSApp activateIgnoringOtherApps:YES];')
change('id<MTLCommandBuffer> last = nil;',r'''id<MTLCommandBuffer> last = nil;
    IOSurfaceRef surface=NULL;
    id<MTLTexture> target=nil;
    if(offscreen){
        NSDictionary *props=@{(id)kIOSurfaceWidth:@(gW),(id)kIOSurfaceHeight:@(gH),
            (id)kIOSurfaceBytesPerElement:@4,(id)kIOSurfacePixelFormat:@((uint32_t)'BGRA')};
        surface=IOSurfaceCreate((__bridge CFDictionaryRef)props);
        MTLTextureDescriptor *td=[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
            width:gW height:gH mipmapped:NO];
        td.usage=MTLTextureUsageRenderTarget|MTLTextureUsageShaderRead;
        td.storageMode=MTLStorageModeShared;
        if(surface) target=[dev newTextureWithDescriptor:td iosurface:surface plane:0];
        if(!target || target.iosurface!=surface) {
            if(surface) CFRelease(surface);
            atomic_fetch_add(&gErrors,1); atomic_fetch_add(&gDone,1); return;
        }
    }
    int samples=0, stableFrames=0;
    double stableStart=0, stableWait=0, worst=0;
    t0=lastTrace=lastTitle=CACurrentMediaTime();''')
change('id<CAMetalDrawable> d = [_layer nextDrawable];',r'''id<CAMetalDrawable> d = offscreen ? nil : [_layer nextDrawable];
            double acquisition=CACurrentMediaTime()-w0;
            if(acquisition>worst) worst=acquisition;''')
change('if (!d) {','if (!offscreen && !d) {')
change('rp.colorAttachments[0].texture = d.texture;', 'rp.colorAttachments[0].texture = offscreen ? target : d.texture;')
change('[en setRenderPipelineState:pso];',r'''if(!en) { atomic_fetch_add(&gErrors,1); break; }
            [en setRenderPipelineState:pso];''')
change('[d addPresentedHandler:^(id<MTLDrawable> dr) { atomic_fetch_add(&gPresented, 1); }];',r'''double start=CACurrentMediaTime();
            [cb addCompletedHandler:^(id<MTLCommandBuffer> b){
                if(b.status!=MTLCommandBufferStatusCompleted) atomic_fetch_add(&gErrors,1);
                atomic_fetch_add(&completeUS,(long long)((CACurrentMediaTime()-start)*1e6));
                atomic_fetch_add(&doneCount,1);
            }];
            if(d) [d addPresentedHandler:^(id<MTLDrawable> dr) {
                atomic_fetch_add(&presentUS,(long long)((CACurrentMediaTime()-start)*1e6));
                atomic_fetch_add(&presentedCount,1);
                atomic_fetch_add(&gPresented,1);
            }];''')
change('if (pm && !strcmp(pm, "tx"))',r'''if(offscreen){
                [cb commit]; [cb waitUntilCompleted];
                if(cb.status!=MTLCommandBufferStatusCompleted){atomic_fetch_add(&gErrors,1);break;}
            } else if (pm && !strcmp(pm, "tx"))''')
change('lastTrace = now;',r'''int nc=atomic_load(&doneCount), np=atomic_load(&presentedCount);
            printf("cumulative callback ms completed=%.3f presented=%.3f completed_count=%d presented_count=%d\n",
                nc?atomic_load(&completeUS)*0.001/nc:0,np?atomic_load(&presentUS)*0.001/np:0,nc,np);
            samples++;
            if(samples==3){ stableStart=now; stableFrames=frame; stableWait=waitNext; }
            lastTrace = now;''')
change('if (!getenv("MTLWIN_NOTITLE"))','if (!offscreen && !getenv("MTLWIN_NOTITLE"))')
change('[last waitUntilCompleted];',r'''[last waitUntilCompleted];
    double end=CACurrentMediaTime();
    if(stableStart>0 && frame>stableFrames && end>stableStart){
        printf("steady fps=%.2f drawable_ms=%.3f worst_ms=%.3f frames=%d\n",
            (frame-stableFrames)/(end-stableStart),1000*(waitNext-stableWait)/(frame-stableFrames),
            worst*1000,frame-stableFrames);
    } else atomic_fetch_add(&gErrors,1);
    if(surface){
        bool ok=false;
        if(!IOSurfaceLock(surface,kIOSurfaceLockReadOnly,NULL)){
            const uint8_t *base=IOSurfaceGetBaseAddress(surface);
            size_t pitch=IOSurfaceGetBytesPerRow(surface);
            if(base && pitch>=4*gW){
                const uint8_t *center=base+(gH/2)*pitch+4*(gW/2);
                ok=base[3]==255 && center[3]==255 && memcmp(base,center,3)!=0;
            }
            if(IOSurfaceUnlock(surface,kIOSurfaceLockReadOnly,NULL)) ok=false;
        }
        printf("offscreen center and corner %s\n",ok?"PASS":"FAIL");
        if(!ok) atomic_fetch_add(&gErrors,1);
        CFRelease(surface);
    }''')
change('&& gSeconds < 0; i++)','&& !offscreen; i++)')
change('atomic_load(&gPresented) < gFrames * gWindows','atomic_load(&gPresented) < atomic_load(&doneCount)')
change('|| !atomic_load(&gPresented) ?', '|| !atomic_load(&doneCount) || (!offscreen && !atomic_load(&gPresented)) ?')
(dest/'bench.m').write_text(s)
job=dict(Label='org.anathema.compare13',LimitLoadToSessionType='Aqua',RunAtLoad=True,
         ProgramArguments=['/bin/sh','/Library/Anathema/Compare13/compare.sh'])
(dest/'pkg/Library/LaunchAgents/org.anathema.compare13.plist').write_bytes(plistlib.dumps(job))
