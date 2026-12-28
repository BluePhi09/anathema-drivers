// SPDX-License-Identifier: MIT
#include "../scanout/sdma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace AnaSDMA;
static uint64_t addr(const uint32_t *p) { return p[0] | (uint64_t(p[1])<<32); }
static void test(Engine engine)
{
    uint32_t q[7*64] = {};
    Surface a{0x1fffff000ULL, 1ULL<<30,4096}, b{0x500000000ULL,1ULL<<30,4096};
    assert(copy32(engine,a,b,1024,768,q,7)==7);
    const uint32_t want[] = {1,3145727,0,0xfffff000,1,0,5};
    assert(!memcmp(q,want,sizeof(want)));
    a.pitch=b.pitch=3840*4;
    assert(copy32(engine,a,b,3840,2160,q,56)==56);
    uint64_t total=0;
    for (unsigned i=0; i<56; i+=7) {
        assert(q[i]==1 && q[i+1]<limit && !q[i+2]);
        assert(addr(q+i+3)==a.va+total && addr(q+i+5)==b.va+total);
        total+=q[i+1]+1;
    }
    assert(total==3840*2160*4);
    memset(q,0xaa,sizeof(q));
    assert(!copy32(engine,a,b,3840,2160,q,55));
    assert(!copy32(Engine::Unknown,a,b,3840,2160,q,56));
    assert(!copy32(engine,a,a,1,1,q,7));
    assert(!copy32(engine,a,b,0,1,q,7));
    assert(!copy32(engine,a,b,1,0,q,7));
    assert(!copy32(engine,a,b,UINT32_MAX,1,q,7));
    assert(!copy32(engine,a,b,1,1,nullptr,7));
    assert(!copy32(engine,{UINT64_MAX-3,4,4},b,1,1,q,7));
    assert(!copy32(engine,{a.va,19,16},b,1,2,q,14));
    for (auto x:q) assert(x==0xaaaaaaaa);
    // Interpret packets against bounded host arrays and compare all padding.
    unsigned char src[8192], dst[8192], ref[8192];
    for (unsigned i=0;i<sizeof(src);++i) src[i]=(i*37+19)&255;
    for (unsigned w=1;w<=32;w++) for (unsigned h=1;h<=40;h++)
    for (unsigned pad=0;pad<=3;pad++) {
        a.pitch=4*w+pad*4; b.pitch=4*w+pad*8;
        a.bytes=(h-1)*a.pitch+4*w; b.bytes=(h-1)*b.pitch+4*w;
        memset(dst,0x5a,sizeof(dst)); memset(ref,0x5a,sizeof(ref));
        for(unsigned y=0;y<h;y++) memcpy(ref+y*b.pitch,src+y*a.pitch,4*w);
        size_t n=copy32(engine,a,b,w,h,q,448);
        assert(n==7*(pad?h:1));
        for(size_t i=0;i<n;i+=7) {
            uint64_t s=addr(q+i+3)-a.va,d=addr(q+i+5)-b.va,len=uint64_t(q[i+1])+1;
            assert(s<a.bytes && d<b.bytes && len<=a.bytes-s && len<=b.bytes-d);
            memcpy(dst+d,src+s,len);
        }
        assert(!memcmp(dst,ref,sizeof(ref)));
    }
}
int main(){test(Engine::V52); test(Engine::V60); puts("SDMA 5.2/6.0: 10240 surfaces and boundary cases passed");}
