// SPDX-License-Identifier: MIT
#include "../scanout/mapped_copy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace AnaSDMA;
static uint64_t address(const uint32_t *p) { return p[0] | (uint64_t(p[1])<<32); }

static void check(Discovery ip)
{
    Space s{7,8,9,1ULL<<48};
    Binding a{s,1,true,true,false}, b{s,2,true,false,true};
    AnaScanoutFrame f{};
    f.format=0x42475241;
    f.w=5; f.h=4; f.mdOffset=12;
    Mapping src[]={{0x1fffffffcULL,4},{0x800000000ULL,4},{0x4000,256}};
    Head d{{0x300000000ULL,256},5,4,24,f.format};
    uint32_t q[128];
    auto plan=[&](size_t cap=128){return planMapped(ip,f,s,a,src,3,b,d,q,cap);};
    // Independently reconstruct logical byte addresses for every pixel.
    for (unsigned stride=20;stride<=36;stride+=4)
    for (unsigned pitch=20;pitch<=36;pitch+=4)
    for (unsigned cut=4;cut<140;cut+=4)
    for (unsigned mid=4;mid<=32;mid+=4) {
        f.stride=stride; f.need=3*stride+20; d.pitch=pitch;
        src[0].bytes=cut; src[1].bytes=mid;
        size_t n=plan();
        assert(n && n%words==0);
        unsigned pixels=0;
        for (size_t p=0;p<n;p+=words) {
            assert(q[p]==1 && !q[p+2] && q[p+1]<limit && q[p+1]%4==3);
            for (unsigned j=0;j<=q[p+1];j+=4) {
                const unsigned y=pixels/5, x=pixels%5;
                assert(y<4);
                const uint64_t off=f.mdOffset+y*stride+x*4;
                const uint64_t va=off<cut ? src[0].va+off :
                    off<cut+mid ? src[1].va+off-cut : src[2].va+off-cut-mid;
                assert(address(q+p+3)+j==va);
                assert(address(q+p+5)+j==d.storage.va+y*pitch+x*4);
                ++pixels;
            }
        }
        assert(pixels==20);
        memset(q,0xff,sizeof(q));
        assert(!plan(n-1));
        for (auto v:q) assert(v==UINT32_MAX);
    }
    a.space.adapter++; assert(!plan()); a.space=s;
    b.space.vm++; assert(!plan()); b.space=s;
    a.space.generation--; assert(!plan()); a.space=s;
    a.resident=false; assert(!plan()); a.resident=true;
    a.readable=false; assert(!plan()); a.readable=true;
    b.writable=false; assert(!plan()); b.writable=true;
    b.backing=a.backing; assert(!plan()); b.backing=2;
    src[2].va=d.storage.va; assert(!plan());
    src[2].va=s.end-4; assert(!plan());
    src[2].va=0x4000; src[2].bytes=0; assert(!plan());
    src[0].bytes=4; src[1].bytes=4; src[2].bytes=f.need; assert(!plan());
    src[2].bytes+=4; assert(plan());
    f.h=1; f.w=(limit+8)/4; f.need=f.stride=f.w*4; f.mdOffset=0;
    d.width=f.w; d.height=1; d.pitch=f.stride; d.storage.bytes=f.need;
    src[0].bytes=limit+4;
    assert(plan()==3*words && q[1]==limit-1 && q[8]==3 && q[15]==3);
    src[0].bytes=f.need;
    assert(planMapped(ip,f,s,a,src,1,b,d,q,14)==14);
}
int main()
{
    check({{10,3,0},{5,2,0},Engine::V52});
    check({{11,0,0},{6,0,0},Engine::V60});
    puts("AMD mapped scanout passed 13,600 fragmented layouts");
}
