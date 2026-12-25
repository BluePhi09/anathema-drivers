// Test only: a group adds the 16 numbers at number * 64 of buffer 0 and writes the sum to number * 4 of buffer 1.
// SPDX-License-Identifier: MIT
mov(8)          g20<1>UW        0x76543210V                     { align1 WE_all 1Q };
shl(8)          g2<1>UD         g20<8,8,1>UW    2UD             { align1 WE_all 1Q };
add(8)          g3<1>UD         g2<8,8,1>UD     32UD            { align1 WE_all 1Q };
shl(1)          g21<1>UD        g0.1<0,1,0>UD   6UD             { align1 WE_all 1N };
add(16)         g2<1>UD         g2<8,8,1>UD     g21<0,1,0>UD    { align1 WE_all 1H };
send(16)        g4<1>UW         g2<8,8,1>UD     0x04205e00
                            dp data 1 MsgDesc: ( DC untyped surface read, Surface = 0, SIMD16, 1 channels) mlen 2 rlen 2 { align1 WE_all 1H };
add(8)          g4<1>UD         g4<8,8,1>UD     g5<8,8,1>UD     { align1 WE_all 1Q };
add(4)          g4<1>UD         g4<4,4,1>UD     g4.4<4,4,1>UD   { align1 WE_all 1N };
add(2)          g4<1>UD         g4<2,2,1>UD     g4.2<2,2,1>UD   { align1 WE_all 1N };
add(1)          g4<1>UD         g4<0,1,0>UD     g4.1<0,1,0>UD   { align1 WE_all 1N };
shl(1)          g22<1>UD        g0.1<0,1,0>UD   2UD             { align1 WE_all 1N };
mov(8)          g2<1>UD         g22<0,1,0>UD                    { align1 WE_all 1Q };
mov(8)          g3<1>UD         g4<0,1,0>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x04026e01
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 1, SIMD8, 1 channels) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
