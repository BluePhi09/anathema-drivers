// SPDX-License-Identifier: MIT
#include "../mst_link.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
using namespace AnaMST;
struct Aux {
    uint8_t data[0x2210]={};
    unsigned fail=0xffff;
    static size_t read(void *ctx,uint32_t addr,uint8_t *buf,size_t n) {
        auto &a=*static_cast<Aux *>(ctx);
        assert(n && n<=16 && addr<=sizeof(a.data)-n);
        if (a.fail==addr) --n;
        memcpy(buf,a.data+addr,n);
        return n;
    }
};
int main()
{
    Aux a;
    auto p=a.data;
    Link l{};
    auto run=[&]{return inspect(Aux::read,&a,l);};
    assert(inspect(nullptr,nullptr,l)==State::Incomplete);
    assert(run()==State::Unsupported);
    p[0]=0x14; p[1]=30; p[2]=0xc4;
    p[0x21]=2; assert(run()==State::NoMST);
    p[0x21]=1; assert(run()==State::Unconfigured);
    p[0x100]=20; p[0x101]=0x82;
    assert(run()==State::Training && l.failedLanes==3);
    p[0x202]=0x77;
    assert(run()==State::Training && !l.aligned);
    p[0x204]=1;
    assert(run()==State::Disabled && l.lanes==2);
    p[0x111]=1;
    assert(run()==State::Enabled && l.enabled && l.capable);
    p[0x101]=4; p[0x203]=0x77;
    for (unsigned i=0;i<4;++i) for (unsigned bit=0;bit<3;++bit) {
        auto &v=p[0x202+i/2];
        v ^= 1u<<(bit+4*(i%2));
        assert(run()==State::Training && l.failedLanes==(1u<<i));
        v=0x77;
    }
    p[0x101]=3; assert(run()==State::Invalid);
    p[0x101]=4; p[14]=0x80;
    p[0x2200]=0x14; p[0x2201]=10; p[0x2202]=2;
    assert(run()==State::Invalid);
    p[0x100]=10; p[0x101]=2; assert(run()==State::Enabled);
    const unsigned reads[]={0,0x2200,0x21,0x100,0x111,0x202};
    for (unsigned addr:reads) {
        a.fail=addr;
        assert(run()==State::Incomplete && !l.enabled && !l.capable && !l.rate);
    }
    puts("DP MST receiver, link training and short AUX reads passed");
}
