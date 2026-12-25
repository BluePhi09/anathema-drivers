// Test only: counts its registers g2 to g127 in which every dword is g1.1, as Linux's clear kernel leaves them, before it uses
// any. Then waits g1.2 turns, so that every hardware thread gets one of these, and writes 32 bytes to the 2D surface 0 at
// x = group % 16 * 64, y = group / 16 * 16: count, sr0.0, 0x600d, 0... g0 thread header, g1 constants. SPDX-License-Identifier: MIT
mov(1)          g1.4<1>UD       0UD                             { align1 WE_all 1N };
mov(1)          a0<1>UW         64UW                            { align1 WE_all 1N };
mov(1)          g1.5<1>D        126D                            { align1 WE_all 1N };
cmp.z.f0.0(8)   null<1>UD       g[a0]<8,8,1>UD  g1.1<0,1,0>UD   { align1 WE_all 1Q };
(+f0.0.all8h) add(1) g1.4<1>UD  g1.4<0,1,0>UD   1UD             { align1 WE_all 1N };
add(1)          a0<1>UW         a0<0,1,0>UW     32UW            { align1 WE_all 1N };
add.nz.f0.0(1)  g1.5<1>D        g1.5<0,1,0>D    -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -80D                                            { align1 WE_all 1N };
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
