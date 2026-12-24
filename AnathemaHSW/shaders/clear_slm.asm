// The first half of the clearing program for the two groups that own all 64 KB of a half slice's shared local memory: fills it
// with g1.0 and writes the mark g1.1 to dword [0x300 + half slice] of buffer 0. make.sh puts clear.asm behind it.
// g0 thread header, g1 constants. SPDX-License-Identifier: MIT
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
add(1)          g20<1>UD        g20<0,1,0>UD    0xc00UD         { align1 WE_all 1N };
mov(8)          g2<1>UD         g20<0,1,0>UD                    { align1 WE_all 1Q };
mov(8)          g3<1>UD         g1.1<0,1,0>UD                   { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x04026e00
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 0, SIMD8, 1 channel) mlen 2 rlen 0 { align1 WE_all 1Q };
