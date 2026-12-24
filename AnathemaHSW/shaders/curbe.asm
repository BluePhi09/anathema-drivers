// Test only: a group writes its first constant plus its own number to number * 4 of buffer 1. SPDX-License-Identifier: MIT
shl(1)          g22<1>UD        g0.1<0,1,0>UD   2UD             { align1 WE_all 1N };
mov(8)          g2<1>UD         g22<0,1,0>UD                    { align1 WE_all 1Q };
add(1)          g23<1>UD        g1<0,1,0>UD     g0.1<0,1,0>UD   { align1 WE_all 1N };
mov(8)          g3<1>UD         g23<0,1,0>UD                    { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x04026e01
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 1, SIMD8, 1 channels) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
