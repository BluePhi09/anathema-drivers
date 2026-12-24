// Test only: leaves g1.1 in accumulators, the second flag register and the address registers, then stays g1.2 turns.
// g1 constants. SPDX-License-Identifier: MIT
mov(8)          acc0<1>UD       g1.1<0,1,0>UD                   { align1 WE_all 1Q };
mov(8)          acc1<1>UD       g1.1<0,1,0>UD                   { align1 WE_all 1Q };
mov(8)          a0<1>UW         g1.2<0,1,0>UW                   { align1 WE_all 1Q };
mov(1)          f1<1>UD         g1.1<0,1,0>UD                   { align1 WE_all 1N };
add.nz.f0.0(1)  g1.2<1>D        g1.2<0,1,0>D    -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
