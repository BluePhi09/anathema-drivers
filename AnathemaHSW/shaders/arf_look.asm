// Test only: copies accumulators, the second flag register and the address registers before it uses any, counts the dwords of
// them (18 at most) that are g1.1, and reports as grf_look.asm does. SPDX-License-Identifier: MIT
mov(8)          g10<1>UD        acc0<8,8,1>UD                   { align1 WE_all 1Q };
mov(8)          g11<1>UD        acc1<8,8,1>UD                   { align1 WE_all 1Q };
mov(8)          g12<1>UD        0UD                             { align1 WE_all 1Q };
mov(2)          g12<1>UD        a0<2,2,1>UD                     { align1 WE_all 1N };
mov(1)          g12.2<1>UD      f1<0,1,0>UD                     { align1 WE_all 1N };
mov(16)         g14<1>UD        0UD                             { align1 WE_all 1H };
cmp.z.f0.0(16)  null<1>UD       g10<8,8,1>UD    g1.1<0,1,0>UD   { align1 WE_all 1H };
(+f0.0) add(16) g14<1>UD        g14<8,8,1>UD    1UD             { align1 WE_all 1H };
cmp.z.f0.0(8)   null<1>UD       g12<8,8,1>UD    g1.1<0,1,0>UD   { align1 WE_all 1Q };
(+f0.0) add(8)  g14<1>UD        g14<8,8,1>UD    1UD             { align1 WE_all 1Q };
add(8)          g14<1>UD        g14<8,8,1>UD    g15<8,8,1>UD    { align1 WE_all 1Q };
add(4)          g14<1>UD        g14<4,4,1>UD    g14.4<4,4,1>UD  { align1 WE_all 1N };
add(2)          g14<1>UD        g14<2,2,1>UD    g14.2<2,2,1>UD  { align1 WE_all 1N };
add(1)          g1.4<1>UD       g14<0,1,0>UD    g14.1<0,1,0>UD  { align1 WE_all 1N };
add.nz.f0.0(1)  g1.2<1>D        g1.2<0,1,0>D    -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
shl(1)          g1.6<1>UD       g0.1<0,1,0>UD   6UD             { align1 WE_all 1N };
and(1)          g1.6<1>UD       g1.6<0,1,0>UD   0x3c0UD         { align1 WE_all 1N };
shr(1)          g1.7<1>UD       g0.1<0,1,0>UD   4UD             { align1 WE_all 1N };
shl(1)          g1.7<1>UD       g1.7<0,1,0>UD   20UD            { align1 WE_all 1N };
add(1)          g1<1>UD         g1.6<0,1,0>UD   g1.7<0,1,0>UD   { align1 WE_all 1N };
mov(8)          g2<1>UD         g0<8,8,1>UD                     { align1 WE_all 1Q };
mov(2)          g2<1>UD         g1<2,2,1>UW                     { align1 WE_all 1N };
mov(1)          g2.2<1>UD       0x0000001fUD                    { align1 WE_all 1N };
mov(8)          g3<1>UD         0UD                             { align1 WE_all 1Q };
mov(1)          g3<1>UD         g1.4<0,1,0>UD                   { align1 WE_all 1N };
mov(1)          g3.1<1>UD       sr0<0,1,0>UD                    { align1 WE_all 1N };
mov(1)          g3.2<1>UD       0x600dUD                        { align1 WE_all 1N };
sendc(8)        null<1>UD       g2<8,8,1>F      0x040a8000
                            render MsgDesc: media block write MsgCtrl = 0x0 Surface = 0 mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
