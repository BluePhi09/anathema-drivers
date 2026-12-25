#import <IOSurface/IOSurface.h>
#import <xpc/xpc.h>
#include <unistd.h>
#include <stdio.h>
#define SERVICE "org.anathema.frame11"
static uint64_t digest(IOSurfaceRef s) {
    if (!s || IOSurfaceGetWidth(s)!=256 || IOSurfaceGetHeight(s)!=256 ||
        IOSurfaceGetPixelFormat(s)!='BGRA' || IOSurfaceGetBytesPerElement(s)!=4 ||
        IOSurfaceGetBytesPerRow(s)<1024 || IOSurfaceGetBytesPerRow(s)>IOSurfaceGetAllocSize(s)/256 ||
        IOSurfaceLock(s,kIOSurfaceLockReadOnly,NULL)) return 0;
    const unsigned char *p=IOSurfaceGetBaseAddress(s);
    uint64_t h=p?14695981039346656037ULL:0;
    if(p) for(unsigned y=0;y<256;y++)
        for(unsigned x=0;x<1024;x++) h=(h^p[y*IOSurfaceGetBytesPerRow(s)+x])*1099511628211ULL;
    return IOSurfaceUnlock(s,kIOSurfaceLockReadOnly,NULL)?0:h;
}
#ifndef RECEIVER
static bool shareFrame(IOSurfaceRef s) {
    uint64_t expected=digest(s);
    xpc_object_t obj=IOSurfaceCreateXPCObject(s);
    if(!expected || !obj) return false;
    xpc_connection_t c=xpc_connection_create_mach_service(SERVICE,NULL,XPC_CONNECTION_MACH_SERVICE_PRIVILEGED);
    if(!c) return false;
    xpc_connection_set_event_handler(c,^(xpc_object_t e){(void)e;});
    xpc_connection_resume(c);
    xpc_object_t req=xpc_dictionary_create(NULL,NULL,0);
    xpc_dictionary_set_value(req,"surface",obj);
    xpc_object_t r=xpc_connection_send_message_with_reply_sync(c,req);
    xpc_connection_cancel(c);
    if(!r || xpc_get_type(r)!=XPC_TYPE_DICTIONARY) return false;
    uint64_t observed=xpc_dictionary_get_uint64(r,"digest");
    uint64_t pid=xpc_dictionary_get_uint64(r,"reader");
    printf("writer=%d reader=%llu surface=%u local=%llx remote=%llx\n",getpid(),pid,IOSurfaceGetID(s),expected,observed);
    return pid==(uint64_t)getppid() && pid!=(uint64_t)getpid() &&
        observed==expected && xpc_dictionary_get_uint64(r,"id")==IOSurfaceGetID(s);
}
#endif
