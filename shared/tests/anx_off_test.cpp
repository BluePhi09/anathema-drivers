// SPDX-License-Identifier: MIT
// c++ -std=c++17 -Wall -Werror anx_off_test.cpp -o t && ./t
#include <cassert>
#include <cstdio>
#include "../anx_off.h"
int main()
{
	assert(anxOffIn("msk", "msk") && anxOffIn("alc,msk", "msk") && anxOffIn("msk,ix", "msk") && anxOffIn("a,msk,b", "msk"));
	assert(!anxOffIn("", "msk") && !anxOffIn("ms", "msk") && !anxOffIn("mskx", "msk") && !anxOffIn("xmsk", "msk"));
	assert(!anxOffIn("ix,ms,sk", "msk") && !anxOffIn(",,", "msk") && anxOffIn(",msk,", "msk"));
	puts("ok");
}
