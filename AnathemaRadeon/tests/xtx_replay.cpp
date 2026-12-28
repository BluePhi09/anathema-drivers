// SPDX-License-Identifier: MIT
// Host-only replay. The discovery record is real or synthetic. Every VA,
// buffer and transfer below is simulated, with no submission to hardware.
#include "../scanout/mapped_copy.h"
#include <cstdio>
using namespace AnaSDMA;

static bool simulate(const Discovery &ip, unsigned width, unsigned height)
{
    constexpr size_t cap = 8 * words;
    uint32_t packets[cap] = {};
    AnaScanoutFrame f{};
    f.w=width; f.h=height; f.stride=width*4; f.format=0x42475241;
    f.need=uint64_t(f.stride)*height;
    const Space space{1,1,1,1ULL<<48};
    const Binding src{space,1,true,true,false}, dst{space,2,true,false,true};
    const Mapping source{1ULL<<32,f.need};
    const Head head{{2ULL<<32,f.need},width,height,f.stride,f.format};
    const size_t used=planMapped(ip,f,space,src,&source,1,dst,head,packets,cap);
    if (!used || used>cap || used%words) return false;
    uint64_t offset=0;
    for (size_t i=0; i<used; i+=words) {
        const uint32_t *p=packets+i;
        const uint64_t from=p[3]|(uint64_t(p[4])<<32);
        const uint64_t to=p[5]|(uint64_t(p[6])<<32);
        if (p[0]!=1 || p[1]>=limit || p[2] || from!=source.va+offset ||
            to!=head.storage.va+offset || p[1]>=f.need-offset) return false;
        offset+=p[1]+1;
    }
    if (offset!=f.need) return false;
    std::printf("%ux%u offscreen plan: %zu packet(s), %llu bytes (CPU validation only)\n",
                width,height,used/words,(unsigned long long)offset);
    return true;
}

int main()
{
    uint8_t data[RP_DISCOVERY_TMR_SIZE+1]{};
    size_t n=std::fread(data,1,sizeof data,stdin);
    if (!n || n==sizeof data || std::ferror(stdin)) return 2;
    rp_result scratch{};
    auto ip=discover(0x1002,0x744c,data,n,scratch);
    if (ip.engine!=Engine::V60) {
        std::fputs("No supported XTX discovery record\n",stderr);
        return 1;
    }
    std::printf("IP table v%u, %d records, GC %u.%u.%u, SDMA %u.%u.%u\n",
                scratch.ip_version,scratch.count,ip.graphics.major,ip.graphics.minor,
                ip.graphics.revision,ip.sdma.major,ip.sdma.minor,ip.sdma.revision);
    return simulate(ip,1280,800) && simulate(ip,3840,2160) ? 0 : 1;
}
