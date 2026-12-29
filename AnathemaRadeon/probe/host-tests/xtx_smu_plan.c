// SPDX-License-Identifier: MIT
#include "../xtx_smu_plan.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { code=261632, total=256+code };
static uint8_t file[total];
static void put(unsigned offset, uint32_t v)
{
    for (unsigned i=0;i<4;++i) file[offset+i]=(uint8_t)(v>>(8*i));
}

int main(void)
{
    const uint64_t base=0x8000000000ULL, size=2<<20;
    const uint64_t image=base+(1<<20), cmd=base+4096, fence=base+8192, ring=base+12288;
    struct rp_xtx_smu_plan p;
    const struct rp_xtx_smu_plan expected={
        .cmd={[8]=6,[30]=0x10,[32]=0x80,[37]=0xfe,[38]=3,[40]=0x12},
        .frame={[1]=0x10,[4]=0x80,[13]=0x20,[16]=0x80,[20]=17}
    };
    put(0,total); put(4,44); put(8,0x10002); put(12,13); put(16,0x4e8500);
    put(20,code); put(24,256); put(40,total);
#define PLAN() rp_xtx_plan_smu(file,total,base,size,image,cmd,fence,ring,16,&p)
    memset(&p,0xff,sizeof p);
    assert(!PLAN() && !memcmp(&p,&expected,sizeof p));
    put(16,0x4e8700);
    assert(!PLAN() && !memcmp(&p,&expected,sizeof p));
    put(16,0x4e8800);
    assert(PLAN());
    put(16,0x4e8500);
    put(20,code-1); put(40,total-1); put(0,total-1);
    assert(rp_xtx_plan_smu(file,total-1,base,size,image,cmd,fence,ring,16,&p));
    put(20,code); put(40,total); put(0,total);
    put(8,2);
    assert(PLAN());
    put(8,0x10002);
    memset(&p,0xa5,sizeof p);
    struct rp_xtx_smu_plan saved=p;
#define REJECT(b,s,i,c,f,r,w) do { \
    assert(rp_xtx_plan_smu(file,total,b,s,i,c,f,r,w,&p)); \
    assert(!memcmp(&saved,&p,sizeof p)); \
} while (0)
    // Keep all four regions in bounds so only the zero base rejects it.
    REJECT(0,size,image-base,cmd-base,fence-base,ring-base,16);
    REJECT(base,size-1,image,cmd,fence,ring,16);
    REJECT(base,UINT64_MAX,image,cmd,fence,ring,16);
    REJECT(base,4096,image,cmd,fence,ring,16);
    REJECT(base,size,image-4096,cmd,fence,ring,16);
    REJECT(base,size,image,base-4096,fence,ring,16);
    REJECT(base,size,image,cmd,cmd,ring,16);
    REJECT(base,size,image,cmd,fence+1,ring,16);
    REJECT(base,size,image,cmd,fence,image-4096,16);
    REJECT(base,size,image,cmd,ring+61440,ring,16);
    REJECT(base,size,image,cmd,fence,ring,0);
    REJECT(base,size,image,cmd,fence,ring,32);
    assert(rp_xtx_plan_smu(file,total,base,size,image,cmd,fence,ring,16,NULL));
    puts("Navi 31 SMU command and ring frame comparison passed");
}
