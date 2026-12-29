// SPDX-License-Identifier: MIT
// Exercise the driver's actual cache with a descriptor whose last page splits.
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include "../present_pages.h"

using IOByteCount = uint64_t;
using IOReturn = int;
enum { PAGE_SIZE=4096, kIODirectionOut=1, kIOMemoryMapperNone=0, kIOReturnSuccess=0 };
#define IOLog(...) ((void)0)
#define IOMallocData malloc
#define IOFreeData(ptr, len) free(ptr)

struct IOMemoryDescriptor {
    uint64_t tail = 16;
    bool failPrepare=false;
    unsigned prepares=0, completes=0, refs=0, reads=0;
    uint64_t getLength() { return PAGE_SIZE+17; }
    int prepare(int) { ++prepares; return failPrepare ? EIO : 0; }
    void complete(int) { ++completes; }
    void retain() { ++refs; }
    void release() { assert(refs); --refs; }
    uint64_t getPhysicalSegment(uint64_t offset, IOByteCount *run, int) {
        assert(offset==0 || offset==PAGE_SIZE);
        ++reads;
        *run = offset ? tail : uint64_t(PAGE_SIZE);
        return 2*PAGE_SIZE+offset;
    }
};
struct gate_call {
    enum { BIND, UNBIND } what;
    void *cookie;
    uint64_t *data;
    unsigned size;
};
static unsigned binds, unbinds;
static uint64_t singlePage=3*PAGE_SIZE;
static bool gateDead, failBind, failUnbind;
static int gate_enter(gate_call *c) {
    if (c->what==gate_call::BIND) {
        assert(c->size==1 || c->size==2);
        if (c->size==2) assert(c->data[0]==2*PAGE_SIZE && c->data[1]==3*PAGE_SIZE);
        else assert(c->data[0]==singlePage);
        if (failBind) return EIO;
        ++binds;
        c->cookie=&binds;
    } else {
        assert(c->cookie==&binds);
        if (failUnbind) return EBUSY;
        ++unbinds;
    }
    return 0;
}
#include "present_source.inc"

int main()
{
    IOMemoryDescriptor md[7];
    present_source *s=nullptr;
    IOMemoryDescriptor later;
    later.tail=17;
    later.failPrepare=true;
    assert(present_source_for(&later,PAGE_SIZE+2,15,&s)==ENOMEM);
    assert(!s && !later.refs && !later.reads && !later.completes);
    later.failPrepare=false;
    failBind=true;
    assert(present_source_for(&later,PAGE_SIZE+2,15,&s)==EIO);
    assert(!s && !later.refs && later.reads==1 && later.completes==1);
    failBind=false;
    // Even a short first frame must not populate the cache with a split tail.
    assert(present_source_for(md,0,PAGE_SIZE+1,&s)==EINVAL);
    assert(present_source_for(md,0,PAGE_SIZE+17,&s)==EINVAL);
    assert(!s && !binds && !md->refs && md->prepares==2 && md->completes==2);
    for (auto &d:md) d.tail=17;
    assert(!present_source_for(md,0,PAGE_SIZE+1,&s));
    auto *first=s;
    unsigned reads=md->reads;
    assert(!present_source_for(md,0,PAGE_SIZE+17,&s));
    assert(s==first && binds==1 && md->reads==reads && md->refs==1);
    assert(present_source_for(md,0,PAGE_SIZE+18,&s)==EINVAL);
    assert(present_source_for(md,md->getLength()+1,1,&s)==EINVAL);
    // Refresh slot zero before eviction. Slot one is now the oldest.
    for (int i=1;i<6;++i) assert(!present_source_for(md+i,0,PAGE_SIZE+1,&s));
    assert(!present_source_for(md,0,PAGE_SIZE+1,&s));
    failUnbind=true;
    assert(present_source_for(md+6,0,PAGE_SIZE+1,&s)==EBUSY);
    assert(md[1].refs==1 && !md[1].completes && !md[6].prepares);
    failUnbind=false;
    assert(!present_source_for(md+6,0,PAGE_SIZE+1,&s));
    assert(binds==7 && unbinds==1 && md->refs==1 && !md[1].refs && md[1].completes==1);
    assert(!present_source_for(&later,PAGE_SIZE+2,15,&s));
    assert(s->first==1 && s->pages==1 && later.refs==1 && later.reads==2);
    assert(!present_source_for(&later,PAGE_SIZE,17,&s));
    assert(later.reads==2 && binds==8);

    // One descriptor, changing one cache key field at a time.
    auto *lastPage=s;
    singlePage=2*PAGE_SIZE;
    assert(!present_source_for(&later,0,17,&s));
    assert(s!=lastPage && s->first==0 && s->pages==1);
    assert(later.reads==3 && binds==9);
    auto *firstPage=s;
    assert(!present_source_for(&later,0,PAGE_SIZE+1,&s));
    assert(s!=firstPage && s->first==0 && s->pages==2);
    assert(later.reads==5 && binds==10);
    // Each of the single-page mappings is still a hit.
    assert(!present_source_for(&later,1,16,&s) && s==firstPage);
    assert(!present_source_for(&later,PAGE_SIZE,17,&s) && s==lastPage);
    assert(later.reads==5 && binds==10 && later.refs==3);
}
