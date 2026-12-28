// SPDX-License-Identifier: MIT
#include "../scanout/boot_surface.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

using namespace AnaSDMA;

int main()
{
    // The two BAR values were seen in Q35 before and after PCI configuration.
    // The head and GPU mappings below are synthetic.
    constexpr uint64_t mib=1ULL<<20, base=0x2000000000ULL;
    constexpr uint32_t bgrx=0x42475258;
    const Space space{77,3,9,1ULL<<48};
    const Binding src{space,1,true,true,false};
    const Mapping spans[]={{0x400000000ULL,8},{0x500000000ULL,32}};
    const Discovery ip{{11,0,0},{6,0,0},Engine::V60};
    BootSurface boot{{77,base,256*mib},base+2*mib+16,40,3,2,20,bgrx};
    Aperture bar{77,0x90000000,256*mib};
    PinnedSurface dst{{space,2,true,false,true},2*mib,{0x700000000ULL,56}};
    AnaScanoutFrame f{};
    f.w=3; f.h=2; f.format=bgrx; f.stride=16; f.mdOffset=4; f.need=28;
    uint32_t packets[3*words];
    auto plan=[&](size_t cap=3*words) {
        return planBootCopy(ip,f,boot,bar,space,src,spans,2,dst,packets,cap);
    };
    assert(plan()==3*words);

    // Interpret the emitted copies in host memory. Verify the split row,
    // descriptor prefix, reservation prefix and untouched pitch padding.
    uint8_t from[40], to[56];
    for (unsigned i=0;i<40;++i) from[i]=uint8_t(i+1);
    memset(to,0xff,sizeof(to));
    for (size_t k=0;k<3*words;k+=words) {
        assert(packets[k]==1 && !packets[k+2]);
        const uint64_t n=uint64_t(packets[k+1])+1;
        const uint64_t a=packets[k+3]|(uint64_t(packets[k+4])<<32);
        const uint64_t b=packets[k+5]|(uint64_t(packets[k+6])<<32);
        const unsigned i=a>=spans[1].va;
        const uint64_t x=a-spans[i].va, y=b-dst.gpu.va;
        assert(x<spans[i].bytes && n<=spans[i].bytes-x);
        assert(y<sizeof(to) && n<=sizeof(to)-y);
        memcpy(to+y,from+(i?8:0)+x,n);
    }
    for (unsigned i=0;i<56;++i) {
        unsigned pos=i>=16 ? i-16 : 40;
        assert(to[i]==(pos<40 && pos%20<12 ? from[4+(pos/20)*16+pos%20] : 255));
    }

    memset(packets,0xff,sizeof(packets));
    assert(!plan(3*words-1));
    const Mapping alias[]={{dst.gpu.va,8},spans[1]};
    assert(!planBootCopy(ip,f,boot,bar,space,src,alias,2,dst,packets,3*words));
    const auto goodBoot=boot;
    const auto goodBar=bar;
    const auto goodDst=dst;
    // Exercise bootHead directly so later packet checks cannot mask a bad handoff.
    auto reject = [&](BootSurface b, Aperture a, PinnedSurface d) {
        Head h{};
        h.storage.va=123;
        assert(!bootHead(b,a,space,d,h));
        assert(h.storage.va==123);
    };
    auto other=boot;
    auto moved=bar;
    other.before.adapter=moved.adapter=78; // the aperture agrees, active VM does not
    reject(other,moved,dst);
    moved=bar; moved.bytes/=2;
    reject(boot,moved,dst);
    other=boot; other.address=base+bar.bytes;
    reject(other,bar,dst);
    other.address+=4;
    auto past=dst; past.offset=bar.bytes+4;
    reject(other,bar,past);
    auto bad=dst;
    bad.offset+=20;
    reject(boot,bar,bad);
    // An unchecked subtraction would wrap to a small, apparently valid delta.
    bad.offset=UINT64_MAX-3; bad.gpu.bytes=2*mib+60;
    reject(boot,bar,bad);
    bad=dst; bad.gpu.bytes=bar.bytes-bad.offset+4;
    reject(boot,bar,bad);
    bad=dst; bad.gpu.va=space.end;
    reject(boot,bar,bad);
    bad.gpu.va+=4;
    reject(boot,bar,bad);
    other=boot; other.bytes+=4; // visible rows fit but the full boot allocation does not
    reject(other,bar,dst);
    boot.address=0; assert(!plan());
    boot.address=0x80000000; assert(!plan()); // virtual VGA
    boot.address=bar.base; assert(!plan()); // stale CPU address after relocation
    boot.address=base+bar.bytes-36; assert(!plan());
    boot=goodBoot; boot.bytes--; assert(!plan());
    boot=goodBoot; boot.pitch=8; assert(!plan());
    boot=goodBoot; boot.width=UINT32_MAX; assert(!plan());
    boot=goodBoot; boot.before.adapter++; assert(!plan());
    boot=goodBoot; bar.bytes=16; assert(!plan());
    bar=goodBar; bar.base=UINT64_MAX-bar.bytes+1; assert(!plan());
    bar=goodBar; bar.base++; assert(!plan());
    bar=goodBar; dst.binding.space.generation++; assert(!plan());
    dst=goodDst; dst.binding.backing=src.backing; assert(!plan());
    dst=goodDst; dst.gpu.bytes--; assert(!plan());
    dst=goodDst; dst.gpu.va=space.end-52; assert(!plan());
    dst=goodDst; dst.offset+=20; assert(!plan());
    dst=goodDst; dst.offset=0; assert(!plan());
    for (auto word:packets) assert(word==UINT32_MAX);
    puts("Radeon boot surface relocation and simulated copy readback passed");
}
