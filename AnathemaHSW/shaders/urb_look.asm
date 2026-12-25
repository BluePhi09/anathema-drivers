// Test only: group n counts the dwords whose upper 12 bits are the complement of g1.0's in the 1 KB of URB at n * 1 KB: the count and
// the last dword go to dwords [2 * n] and [2 * n + 1] of buffer 0. Reads as Mesa's vertex shaders do, two times 16 bytes at a time:
// a read of 256 bytes at once never comes back. SPDX-License-Identifier: MIT
mov(8)          g7<1>UD         0UD                             { align1 WE_all 1Q };
shl(1)          g7<1>UD         g0.1<0,1,0>UD   4UD             { align1 WE_all 1N };
mov(1)          g7.1<1>UD       g7<0,1,0>UD                     { align1 WE_all 1N };
mov(1)          g7.4<1>UD       1UD                             { align1 WE_all 1N };
mov(8)          g40<1>UD        0UD                             { align1 WE_all 1Q };
mov(1)          g6<1>D          32D                             { align1 WE_all 1N };
send(8)         g8<1>UW         g7<8,8,1>UD     0x02194003
                            urb MsgDesc: read OWord interleave per-slot mlen 1 rlen 1 { align1 WE_all 1Q };
not(8)          g9<1>UD         g8<8,8,1>UD                     { align1 WE_all 1Q };
and(8)          g9<1>UD         g9<8,8,1>UD     0xfff00000UD    { align1 WE_all 1Q };
cmp.z.f0.0(8)   null<1>UD       g9<8,8,1>UD     g1<0,1,0>UD     { align1 WE_all 1Q };
(+f0.0) add(8)  g40<1>UD        g40<8,8,1>UD    1UD             { align1 WE_all 1Q };
add(1)          g7.3<1>UD       g7.3<0,1,0>UD   2UD             { align1 WE_all 1N };
add(1)          g7.4<1>UD       g7.4<0,1,0>UD   2UD             { align1 WE_all 1N };
add.nz.f0.0(1)  g6<1>D          g6<0,1,0>D      -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -144D                                           { align1 WE_all 1N };
add(4)          g40<1>UD        g40<4,4,1>UD    g40.4<4,4,1>UD  { align1 WE_all 1N };
add(2)          g40<1>UD        g40<2,2,1>UD    g40.2<2,2,1>UD  { align1 WE_all 1N };
add(1)          g40<1>UD        g40<0,1,0>UD    g40.1<0,1,0>UD  { align1 WE_all 1N };
shl(1)          g5<1>UD         g0.1<0,1,0>UD   3UD             { align1 WE_all 1N };
mov(8)          g2<1>UD         g5<0,1,0>UD                     { align1 WE_all 1Q };
mov(8)          g3<1>UD         g40<0,1,0>UD                    { align1 WE_all 1Q };
mov(8)          g4<1>UD         g8.7<0,1,0>UD                   { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x06026c00
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 0, SIMD8, 2 channels) mlen 3 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
