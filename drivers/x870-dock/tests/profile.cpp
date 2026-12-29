// SPDX-License-Identifier: MIT
#include <initializer_list>
#include "fixture.h"
#include "../src/Profile.h"
#include <cassert>
#include <cstdio>
#include <cstring>
int main(int argc,char **argv) {
    using namespace x870;
    assert(compare(0x24261b21,0x24261b21)==Link::match);
    assert(compare(0x24261b21,0x24251b21)==Link::mismatch);
    assert(compare(0x24261b21,0xffffffff)==Link::unreadable);
    assert(compare(0x24261b21,0)==Link::unreadable);
    uint32_t cfg[64]={};
    auto read=[&](unsigned n){assert(n<=252 && !(n%4));return cfg[n/4];};
    assert(power(read).state==4);
    cfg[1]=1u<<20;
    cfg[13]=64;
    cfg[16]=0x4801; cfg[17]=3;
    cfg[18]=0x15005; cfg[20]=0x80000011;
    auto state=power(read);
    assert(state.valid && state.state==3 && state.msi && state.msix);
    cfg[20]=0x4011;
    assert(!power(read).valid);
    for (unsigned i:{1u,63u,65u,255u}) {
        cfg[13]=i;
        assert(!power(read).valid);
    }
    cfg[13]=252;cfg[63]=1;
    assert(!power(read).valid);
    cfg[13]=64;cfg[16]=0xffffffff;
    assert(!power(read).valid);
    assert(!device(nullptr,18) && !ecm(nullptr,80));
    Descriptors d;
    auto &dev=d.dev;
    auto &first=d.first;
    auto &data=d.data;
    assert(vendor(first,sizeof first));
    assert(!vendor(nullptr,39) && !vendor(first,40));
    for (unsigned i=0;i<sizeof first;++i) {
        assert(!vendor(first,i));
        for (unsigned bit=1;bit<=128;bit<<=1) {
            first[i]^=bit; assert(vendor(first,sizeof first) == (i==7 && bit==32)); first[i]^=bit;
        }
    }
    assert(device(dev,sizeof dev) && ecm(data,sizeof data));
    for (unsigned i=0;i<18;++i) assert(!device(dev,i));
    assert(!device(dev,19));
    for (unsigned i=0;i<sizeof dev;++i) {
        for (unsigned bit=1;bit<=128;bit<<=1) {
            dev[i]^=bit;
            assert(device(dev,18) == (i>=14 && i<=16));
            dev[i]^=bit;
        }
    }
    for (unsigned i=0;i<sizeof data;++i) {
        assert(!ecm(data,i));
        for (unsigned bit=1;bit<=128;bit<<=1) {
            data[i]^=bit; assert(ecm(data,sizeof data) == (i==7 && bit==32)); data[i]^=bit;
        }
    }
    assert(!ecm(data,81));
    if (argc==2) {
        FILE *f=fopen(argv[1],"rb");assert(f);
        uint8_t b[256];size_t n=fread(b,1,sizeof b,f);fclose(f);
        assert(n==137 && device(b,18) && vendor(b+18,39) && ecm(b+57,80));
        puts("Physical descriptor snapshot matches");
    }
    puts("PASS");
}
