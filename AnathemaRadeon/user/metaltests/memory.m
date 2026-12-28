#import "metal-local.h"
#include <sys/sysctl.h>
int main(void) {
    @autoreleasepool {
        id<MTLDevice> dev=testDevice();
        if (!dev) return 1;
        uint64_t ram=0;
        size_t bytes=sizeof ram;
        if(sysctlbyname("hw.memsize",&ram,&bytes,NULL,0)) return 2;
        const NSUInteger MiB=1024*1024, n=16*MiB;
        printf("RAM=%llu MiB unified=%d recommended=%llu MiB buffer_limit=%lu MiB allocated=%lu MiB\n",
               ram/MiB,dev.hasUnifiedMemory,dev.recommendedMaxWorkingSetSize/MiB,
               dev.maxBufferLength/MiB,dev.currentAllocatedSize/MiB);
        id<MTLBuffer> a=[dev newBufferWithLength:n options:MTLResourceStorageModeShared];
        id<MTLBuffer> tmp=[dev newBufferWithLength:n options:MTLResourceStorageModePrivate];
        id<MTLBuffer> b=[dev newBufferWithLength:n options:MTLResourceStorageModeShared];
        id<MTLCommandQueue> queue=[dev newCommandQueue];
        if(!a.contents || !b.contents || !tmp || !queue ||
           a.storageMode!=MTLStorageModeShared || b.storageMode!=MTLStorageModeShared ||
           tmp.storageMode!=MTLStorageModePrivate) return 3;
        printf("allocated after 2x16 MiB shared + 16 MiB private=%lu MiB\n",dev.currentAllocatedSize/MiB);
        uint32_t *src=a.contents, *dst=b.contents;
        for(unsigned pass=0;pass<3;pass++){
            for(uint32_t i=0;i<n/4;i++) src[i]=(i*2654435761u)^(0x7135abceu+pass);
            memset(dst,0xcc,n);
            id<MTLCommandBuffer> cb=[queue commandBuffer];
            id<MTLBlitCommandEncoder> enc=[cb blitCommandEncoder];
            if(!enc) return 4;
            [enc copyFromBuffer:a sourceOffset:0 toBuffer:tmp destinationOffset:0 size:n];
            [enc copyFromBuffer:tmp sourceOffset:0 toBuffer:b destinationOffset:0 size:n];
            [enc endEncoding];
            [cb commit]; [cb waitUntilCompleted];
            if(cb.status!=MTLCommandBufferStatusCompleted) return 5;
            for(uint32_t i=0;i<n/4;i++){
                uint32_t want=(i*2654435761u)^(0x7135abceu+pass);
                if(src[i]!=want || dst[i]!=want){
                    printf("FAIL shared round trip pass=%u word=%u\n",pass,i);
                    return 6;
                }
            }
            printf("PASS shared-private-shared pass=%u checked=%lu bytes\n",pass,n);
        }
        return 0;
    }
}
