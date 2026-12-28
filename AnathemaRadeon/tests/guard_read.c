/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <assert.h>
#include <stdio.h>
#include "../xkpi_guard_read.h"

static unsigned count, fail, absent;
static int read_reg(uint32_t dw, uint32_t *v)
{
	assert(dw == 0x1000 + count);
	if (count++ == fail) return 0;
	*v = absent || dw == 0x1004 ? 0xffffffffu : dw;
	return 1;
}
int main(void)
{
	uint32_t dw = 19, out[8] = {0}, offsets[] = {0,1,2,3,4,5,6,7};
	int gpu_a = 0, gpu_b = 0;
	/* A failed read of either control makes the blank/active decision unsafe. */
	assert(!xkpi_guard_pipe_controls(UINT32_MAX, UINT32_MAX));
	assert(!xkpi_guard_pipe_controls(UINT32_MAX, 1));
	assert(!xkpi_guard_pipe_controls(0, UINT32_MAX));
	for (unsigned blank=0;blank<2;++blank)
		for (unsigned enabled=0;enabled<2;++enabled)
			assert(xkpi_guard_pipe_controls(blank, enabled));
	assert(!xkpi_guard_same_bar(&gpu_a,1,512<<10,&gpu_b,1,512<<10));
	assert(!xkpi_guard_same_bar(&gpu_a,1,512<<10,&gpu_a,2,512<<10));
	assert(!xkpi_guard_same_bar(&gpu_a,1,512<<10,&gpu_a,1,1024<<10));
	assert(xkpi_guard_same_bar(&gpu_a,1,512<<10,&gpu_a,1,512<<10));
	assert(!xkpi_guard_dw(UINT64_MAX,UINT32_MAX,1,&dw) && dw==19);
	for (unsigned size=512<<10;size<=1024<<10;size*=2) {
		assert(xkpi_guard_dw(size,0x100,size/4-0x101,&dw) && dw==size/4-1);
		assert(!xkpi_guard_dw(size-1,0x100,size/4-0x101,&dw));
		assert(!xkpi_guard_dw(size,0x100,size/4-0x100,&dw));
	}
	assert(!xkpi_guard_mmhub(0x401f,0x1000,offsets,read_reg,out) && count==0);
	for (fail=0;fail<8;++fail) {
		count=0;
		assert(!xkpi_guard_mmhub(0x4020,0x1000,offsets,read_reg,out));
		for (int j=0;j<8;++j) assert(!out[j]);
	}
	count=0; absent=1;
	assert(!xkpi_guard_mmhub(0x4020,0x1000,offsets,read_reg,out));
	count=0; absent=0;
	assert(xkpi_guard_mmhub(0x4020,0x1000,offsets,read_reg,out));
	assert(out[0]==0x1000 && out[4]==UINT32_MAX && out[7]==0x1007);
	for (int i=0;i<8;i++) {
		uint32_t changed[8];
		for (int j=0;j<8;j++) changed[j]=out[j];
		changed[i]^=1;
		assert(xkpi_guard_same_fb(out,changed)==(i>=3));
		assert(xkpi_guard_can_submit(i&1,i&2,i&4)==(i==3));
	}
	puts("Radeon guard mapping identity, register bounds and MMHUB reads passed");
}
