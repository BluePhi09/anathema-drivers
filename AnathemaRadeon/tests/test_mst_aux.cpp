// SPDX-License-Identifier: MIT
// Exercise the existing DCN 3.5 model only. This does not select a register
// layout for the desktop chips or enable any display engine on the host.
#define main edp_model_main
#include "test_edp_aux.cpp"
#undef main
#include "../mst_payload.h"
using namespace AnaMST;

struct Port {
    AuxIo io;
    unsigned inst;
    unsigned samples=0;
    bool changeSlot=false, changeRate=false;
    bool reconnect=false;
    uint64_t epoch=1;
    static uint64_t generation(void *ctx) { return static_cast<Port *>(ctx)->epoch; }
    static size_t read(void *ctx,uint32_t addr,uint8_t *out,size_t len) {
        Port &p=*static_cast<Port *>(ctx);
        assert(len<=16);
        int n=aux_dpcd_read(&p.io,p.inst,addr,out,len);
        if (n<0) return 0;
        if (addr==0x2c0 && ++p.samples==2 && p.changeSlot) out[1]=3;
        if (addr==0x2c0 && p.samples==2 && p.reconnect) ++p.epoch;
        if (addr==0x100 && p.samples>=2 && p.changeRate) out[0]=10;
        return size_t(n);
    }
};
int main()
{
    Model m;
    Port port{m.io(),2};
    Payload p{};
    auto inspectPort=[&]{
        port.samples=0;
        return inspectPayload(Port::read,Port::generation,&port,p);
    };
    assert(inspectPort()==Snapshot::Unavailable);
    Chan &ch=m.ch[2];
    ch.present=true;
    auto &r=ch.dpcd;
    for (unsigned i=0;i<16;++i) r[i]=0;
    r[0]=0x14; r[1]=30; r[2]=4; r[0x21]=1;
    r[0x100]=20; r[0x101]=2; r[0x111]=0;
    r[0x202]=0x77; r[0x203]=0; r[0x204]=1;
    assert(inspectPort()==Snapshot::Unavailable && !port.samples);
    r[0x111]=1;
    for (unsigned i=0;i<64;++i) r[0x2c0+i]=0;
    assert(inspectPort()==Snapshot::Empty && !p.occupied);
    r[0x2c0]=3;
    for (unsigned i=1;i<=63;++i) r[0x2c0+i]=i<=20?1:i<=42?2:63;
    assert(inspectPort()==Snapshot::Allocated && p.occupied==63 && p.distinct==3);
    assert(p.slots[0]==1 && p.slots[62]==63 && p.status==3);
    port.reconnect=true;
    assert(inspectPort()==Snapshot::Unstable && !p.occupied && !p.distinct);
    port.reconnect=false;
    assert(inspectPort()==Snapshot::Allocated && p.distinct==3);
    assert(inspectPayload(Port::read,nullptr,&port,p)==Snapshot::Unavailable && !p.occupied);
    port.changeSlot=true;
    assert(inspectPort()==Snapshot::Unstable && !p.occupied);
    port.changeSlot=false; port.changeRate=true;
    assert(inspectPort()==Snapshot::Unstable && !p.distinct);
    port.changeRate=false; r[0x2ff]=64;
    assert(inspectPort()==Snapshot::Invalid && !p.status);
    r.erase(0x2ff);
    assert(inspectPort()==Snapshot::Unavailable && !p.occupied);
    ch.dmcu_owns=true;
    assert(inspectPort()==Snapshot::Unavailable);
    assert(!m.bad_sequence && m.log.empty());
    for (int i=0;i<AUX_INSTANCES;++i) if (i!=2) assert(!m.ch[i].transactions);
    puts("MST payload snapshots passed through modeled AUX without DPCD writes");
}
