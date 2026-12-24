// Test only: counts the dwords of its group's shared local memory that hold g1.0. Count and g1.1 go to dwords
// [2 * half slice] and [2 * half slice + 1] of buffer 0. SPDX-License-Identifier: MIT
mov(8)          g20<1>UW        0x76543210V                     { align1 WE_all 1Q };
shl(8)          g2<1>UD         g20<8,8,1>UW    4UD             { align1 WE_all 1Q };
add(8)          g3<1>UD         g2<8,8,1>UD     128UD           { align1 WE_all 1Q };
mov(16)         g22<1>UD        0UD                             { align1 WE_all 1H };
mov(1)          g21<1>D         256D                            { align1 WE_all 1N };
send(16)        g4<1>UW         g2<8,8,1>UD     0x048050fe
                            dp data 1 MsgDesc: ( DC untyped surface read, SLM, SIMD16, 4 channels) mlen 2 rlen 8 { align1 WE_all 1H };
add(16)         g2<1>UD         g2<8,8,1>UD     256UD           { align1 WE_all 1H };
cmp.z.f0.0(16)  null<1>UD       g4<8,8,1>UD     g1<0,1,0>UD     { align1 1H };
(+f0.0) add(16) g22<1>UD        g22<8,8,1>UD    1UD             { align1 1H };
cmp.z.f0.0(16)  null<1>UD       g6<8,8,1>UD     g1<0,1,0>UD     { align1 1H };
(+f0.0) add(16) g22<1>UD        g22<8,8,1>UD    1UD             { align1 1H };
cmp.z.f0.0(16)  null<1>UD       g8<8,8,1>UD     g1<0,1,0>UD     { align1 1H };
(+f0.0) add(16) g22<1>UD        g22<8,8,1>UD    1UD             { align1 1H };
cmp.z.f0.0(16)  null<1>UD       g10<8,8,1>UD    g1<0,1,0>UD     { align1 1H };
(+f0.0) add(16) g22<1>UD        g22<8,8,1>UD    1UD             { align1 1H };
add.nz.f0.0(1)  g21<1>D         g21<0,1,0>D     -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -192D                                           { align1 WE_all 1N };
/* the 16 counters into one */
add(8)          g22<1>UD        g22<8,8,1>UD    g23<8,8,1>UD    { align1 WE_all 1Q };
add(4)          g22<1>UD        g22<4,4,1>UD    g22.4<4,4,1>UD  { align1 WE_all 1N };
add(2)          g22<1>UD        g22<2,2,1>UD    g22.2<2,2,1>UD  { align1 WE_all 1N };
add(1)          g22<1>UD        g22<0,1,0>UD    g22.1<0,1,0>UD  { align1 WE_all 1N };
shr(1)          g20<1>UD        sr0<0,1,0>UD    12UD            { align1 WE_all 1N };
and(1)          g20<1>UD        g20<0,1,0>UD    1UD             { align1 WE_all 1N };
shl(1)          g20<1>UD        g20<0,1,0>UD    3UD             { align1 WE_all 1N };
mov(8)          g2<1>UD         g20<0,1,0>UD                    { align1 WE_all 1Q };
mov(8)          g3<1>UD         g22<0,1,0>UD                    { align1 WE_all 1Q };
mov(8)          g4<1>UD         g1.1<0,1,0>UD                   { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x06026c00
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 0, SIMD8, 2 channels) mlen 3 rlen 0 { align1 WE_all 1Q };
add.nz.f0.0(1)  g1.2<1>D        g1.2<0,1,0>D    -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
