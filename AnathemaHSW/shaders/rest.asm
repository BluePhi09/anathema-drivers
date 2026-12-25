// Test only: turns as often as the number in its first instruction says. SPDX-License-Identifier: MIT
mov(1)          g5<1>UD         1UD                             { align1 WE_all 1N };
add.nz.f0.0(1)  g5<1>D          g5<0,1,0>D      -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
