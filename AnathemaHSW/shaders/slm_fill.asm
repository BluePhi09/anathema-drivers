// Fills the 64 KB of shared local memory that its thread group owns with g1.0, and says where it ran: g1.1 goes to
// dword [half slice] of buffer 0. Then stays for g1.2 turns, so that the next group has to go to the other half slice.
// One SIMD16 thread a group. g0 thread header, g1 constants. SPDX-License-Identifier: MIT
mov(8)          g20<1>UW        0x76543210V                     { align1 WE_all 1Q };
shl(8)          g2<1>UD         g20<8,8,1>UW    4UD             { align1 WE_all 1Q };
add(8)          g3<1>UD         g2<8,8,1>UD     128UD           { align1 WE_all 1Q };
mov(16)         g4<1>UD         g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g6<1>UD         g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g8<1>UD         g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g10<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(1)          g21<1>D         256D                            { align1 WE_all 1N };
/* 256 bytes each turn: four dwords for each of 16 channels */
send(16)        null<1>UW       g2<8,8,1>UD     0x140250fe
                            dp data 1 MsgDesc: ( DC untyped surface write, SLM, SIMD16, 4 channels) mlen 10 rlen 0 { align1 WE_all 1H };
add(16)         g2<1>UD         g2<8,8,1>UD     256UD           { align1 WE_all 1H };
add.nz.f0.0(1)  g21<1>D         g21<0,1,0>D     -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -64D                                            { align1 WE_all 1N };
shr(1)          g20<1>UD        sr0<0,1,0>UD    12UD            { align1 WE_all 1N };
and(1)          g20<1>UD        g20<0,1,0>UD    1UD             { align1 WE_all 1N };
shl(1)          g20<1>UD        g20<0,1,0>UD    2UD             { align1 WE_all 1N };
mov(8)          g2<1>UD         g20<0,1,0>UD                    { align1 WE_all 1Q };
mov(8)          g3<1>UD         g1.1<0,1,0>UD                   { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x04026e00
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 0, SIMD8, 1 channel) mlen 2 rlen 0 { align1 WE_all 1Q };
add.nz.f0.0(1)  g1.2<1>D        g1.2<0,1,0>D    -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
