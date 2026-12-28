// SPDX-License-Identifier: MIT
#include "../scanout/mapped_copy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace AnaSDMA;

static void put(uint8_t *p, unsigned n) { p[0]=uint8_t(n); p[1]=uint8_t(n>>8); }
static uint16_t sum(const uint8_t *p, size_t n)
{
    uint16_t v=0;
    while (n--) v=uint16_t(v+*p++);
    return v;
}

// Two synthetic P0 records followed through to the actual display frame ABI.
static void run(bool discrete, bool emit=false)
{
    const uint16_t id=discrete ? 0x744c : 0x13c0;
    uint8_t buf[204]={};
    uint8_t *t=buf+96, *die=t+80, *gc=die+4, *dma=gc+12;
    put(buf,0x1407); put(buf+2,0x2821); put(buf+4,1); put(buf+10,sizeof(buf));
    put(buf+12,96); put(buf+16,sizeof(buf)-96);
    put(t,0x5049); put(t+2,0x5344); put(t+4,discrete && !emit ? 4 : 3);
    put(t+6,sizeof(buf)-96); put(t+12,1); put(t+16,176); put(die+2,2);
    put(gc,11); gc[3]=1; gc[4]=discrete?11:10; gc[5]=discrete?0:3; gc[9]=1;
    put(dma,42); dma[3]=1; dma[4]=discrete?6:5; dma[5]=discrete?0:2; dma[9]=2;
    put(buf+14,sum(t,sizeof(buf)-96)); put(buf+8,sum(buf+10,sizeof(buf)-10));
    // The live 744c discovery table uses v3. Exercise both versions without
    // including firmware or hardware dumps in the test suite.
    if (emit) {
        const size_t written=fwrite(buf,1,sizeof buf,stdout);
        assert(written==sizeof buf);
        return;
    }
    rp_result table{};
    auto ip=discover(0x1002,id,buf,sizeof(buf),table);
    assert(ip.engine==(discrete ? Engine::V60 : Engine::V52));
    assert(identify(0x1002,discrete?0x13c0:0x744c,table).engine==Engine::Unknown);
    assert(identify(0x10de,id,table).engine==Engine::Unknown);
    assert(identify(0x1002,0x1638,table).engine==Engine::Unknown);

    // A 4K frame split across two mappings, with the source pixels starting
    // one page into the descriptor. The destination is a separate allocation.
    AnaScanoutFrame f{};
    f.w=3840; f.h=2160; f.stride=f.w*4; f.format=0x42475241;
    f.mdOffset=4096; f.need=uint64_t(f.stride)*f.h;
    Space space{uint64_t(id),1,2,1ULL<<48};
    Binding a{space,1,true,true,false}, b{space,2,true,false,true};
    Mapping spans[]={{0x100000000ULL,4096+limit},{0x300000000ULL,f.need-limit}};
    Head head{{0x500000000ULL,f.need},f.w,f.h,f.stride,f.format};
    uint32_t packets[56]={};
    auto plan=[&] {return planMapped(identify(0x1002,id,table),f,space,a,spans,2,b,head,packets,56);};
    assert(plan()==56);
    uint64_t total=0;
    for (unsigned i=0;i<56;i+=7) {
        uint64_t from=packets[i+3]|(uint64_t(packets[i+4])<<32);
        uint64_t to=packets[i+5]|(uint64_t(packets[i+6])<<32);
        assert(from==(i ? spans[1].va+total-limit : spans[0].va+f.mdOffset));
        assert(to==head.storage.va+total);
        total+=packets[i+1]+1;
    }
    assert(total==f.need);
    memset(packets,0xff,sizeof(packets));
    // Include the P0 harvest table in a full-sized synthetic discovery window.
    // GC and SDMA instance 0 are required, other instances are independent.
    uint8_t window[RP_DISCOVERY_TMR_SIZE]={};
    memcpy(window,buf,sizeof(buf));
    uint8_t *harvest=window+sizeof(buf);
    put(window+10,sizeof(buf)+136);
    put(window+28,sizeof(buf)); put(window+32,136);
    put(harvest,0x4148); put(harvest+2,0x5652); put(harvest+4,1);
    auto sample=[&](unsigned hw,unsigned instance) {
        put(harvest+8,hw); harvest[10]=uint8_t(instance);
        put(window+30,sum(harvest,136));
        put(window+8,sum(window+10,sizeof(buf)+136-10));
        return discover(0x1002,id,window,sizeof(window),table);
    };
    assert(sample(42,0).engine==Engine::Unknown && !plan());
    assert(sample(11,0).engine==Engine::Unknown && !plan());
    assert(sample(42,1).engine==ip.engine);
    assert(sample(12,0).engine==ip.engine);
    harvest[8]^=1;
    assert(discover(0x1002,id,window,sizeof(window),table).engine==Engine::Unknown && !plan());
    assert(discover(0x1002,id,buf,sizeof(buf),table).engine==ip.engine);
    table.block[2]=table.block[1]; table.count=3; assert(!plan());
    table.count=RP_MAX_BLOCKS; assert(!plan());
    table.count=2;
    auto &block=table.block[1];
    block.instance=1; assert(!plan()); block.instance=0;
    block.harvest=1; assert(!plan()); block.harvest=0;
    block.num_base=0; assert(!plan()); block.num_base=1;
    block.die=1; assert(!plan()); block.die=0;
    table.ip_version=5; assert(!plan());
    for (auto word:packets) assert(word==UINT32_MAX);
    for (size_t size=0;size<sizeof(buf);++size)
        assert(discover(0x1002,id,buf,size,table).engine==Engine::Unknown && !table.count);
    // Both primary records parse, then the missing third record fails.
    put(die+2,3);
    put(buf+14,sum(t,sizeof(buf)-96)); put(buf+8,sum(buf+10,sizeof(buf)-10));
    assert(discover(0x1002,id,buf,sizeof(buf),table).engine==Engine::Unknown);
    assert(!table.count && !plan());
}
int main(int argc, char **argv)
{
    if (argc==2 && !strcmp(argv[1],"--emit-xtx")) {run(true,true); return 0;}
    if (argc==2 && !strcmp(argv[1],"--emit-apu")) {run(false,true); return 0;}
    run(false); run(true);
    puts("P0 discovery to 4K mapped scanout passed for both desktop Radeon fixtures");
}
