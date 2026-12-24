// Test only: a group copies 64 bytes from buffer 0 to buffer 1, both at page * 4096 + piece * 64, where the group's number is
// page * 4 + piece. SPDX-License-Identifier: MIT
mov(8)          g20<1>UW        0x76543210V                     { align1 WE_all 1Q };
shl(8)          g2<1>UD         g20<8,8,1>UW    2UD             { align1 WE_all 1Q };
add(8)          g3<1>UD         g2<8,8,1>UD     32UD            { align1 WE_all 1Q };
shr(1)          g21<1>UD        g0.1<0,1,0>UD   2UD             { align1 WE_all 1N };
shl(1)          g21<1>UD        g21<0,1,0>UD    12UD            { align1 WE_all 1N };
and(1)          g22<1>UD        g0.1<0,1,0>UD   3UD             { align1 WE_all 1N };
shl(1)          g22<1>UD        g22<0,1,0>UD    6UD             { align1 WE_all 1N };
add(1)          g21<1>UD        g21<0,1,0>UD    g22<0,1,0>UD    { align1 WE_all 1N };
add(16)         g2<1>UD         g2<8,8,1>UD     g21<0,1,0>UD    { align1 WE_all 1H };
send(16)        g4<1>UW         g2<8,8,1>UD     0x04205e00
                            dp data 1 MsgDesc: ( DC untyped surface read, Surface = 0, SIMD16, 1 channels) mlen 2 rlen 2 { align1 WE_all 1H };
send(16)        null<1>UW       g2<8,8,1>UD     0x08025e01
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 1, SIMD16, 1 channels) mlen 4 rlen 0 { align1 WE_all 1H };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
