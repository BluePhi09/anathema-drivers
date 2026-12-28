// SPDX-License-Identifier: MIT
#include "../scanout/scanout.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace AnaSDMA;
static void frames(Discovery ip)
{
    AnaScanoutFrame f{};
    f.w=3; f.h=2; f.stride=16; f.format=0x42475241;
    f.mdOffset=4; f.need=28; f.pa=0xabc00000;
    Mapping src{0x1fffffffcULL,32};
    Head head{{0x400000000ULL,36},3,2,24,f.format};
    uint32_t dst[14]={};
    auto plan=[&] { return planScanout(ip,f,src,head,dst,14); };
    const uint32_t expected[]={1,11,0,0,2,0,4, 1,11,0,16,2,24,4};
    assert(plan()==14 && !memcmp(dst,expected,sizeof(dst)));
    f.format=head.format=0x42475258;
    assert(plan()==14);
    memset(dst,0xff,sizeof(dst));
    assert(!planScanout(ip,f,src,head,dst,13));
    head.storage.bytes--; assert(!plan()); head.storage.bytes++;
    f.mdOffset++; assert(!plan()); f.mdOffset--;
    f.need--; assert(!plan()); f.need++;
    f.compression=1; assert(!plan()); f.compression=0;
    f.addressFormat=1; assert(!plan()); f.addressFormat=0;
    head.height--; assert(!plan()); head.height++;
    head.pitch=8; assert(!plan()); head.pitch=24;
    src.va=UINT64_MAX-8; assert(!plan()); src.va=0x1fffffffcULL;
    head.storage.va=src.va+4; assert(!plan()); head.storage.va=0x400000000ULL;
    f.format=0x42475241; assert(!plan());
    f.format=head.format=0x6c313072; assert(!plan());
    f.format=head.format=0x42475241;
    ip.sdma.major=9; assert(!plan());
    for (auto x:dst) assert(x==UINT32_MAX);
}
int main()
{
    frames({{10,3,0},{5,2,0},Engine::V52});
    frames({{11,0,0},{6,0,0},Engine::V60});
    puts("AnaScanoutFrame to AMD copy packets passed");
}
