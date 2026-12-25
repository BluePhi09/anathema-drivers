// Test only: a link of a relay: a child thread that asks for the next one and ends at once, so that between two of them no thread runs and only the
// request waits. Dword 7 of its header, which its parent wrote to the URB, is the number of links before it. Writes its own number at general state
// base + 0x3e0040, rests, and starts the next with the same place in the URB; the last one writes 0xd0d0 at + 0x3e0050 instead. The program may change
// the rest (instruction 5) and the number of links (instruction 8). SPDX-License-Identifier: MIT
add(1)          g0.7<1>UD       g0.7<0,1,0>UD   1UD             { align1 WE_all 1N };
mov(8)          g24<1>UD        0UD                             { align1 WE_all 1Q };
mov(1)          g24.2<1>UD      0x3e004UD                       { align1 WE_all 1N };
mov(8)          g25<1>UD        g0.7<0,1,0>UD                   { align1 WE_all 1Q };
send(8)         null<1>UW       g24<8,8,1>UD    0x040a00ff
                            data MsgDesc: ( DC OWORD block write, 255, 0) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(1)          g5<1>UD         1000UD                          { align1 WE_all 1N };
add.nz.f0.0(1)  g5<1>D          g5<0,1,0>D      -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
mov(1)          g6<1>UD         100UD                           { align1 WE_all 1N };
cmp.z.f0.0(1)   null<1>UD       g0.7<0,1,0>UD   g6<0,1,0>UD     { align1 WE_all 1N };
(+f0.0) jmpi(1) 176D                                            { align1 WE_all 1N };
mov(8)          g22<1>UD        0UD                             { align1 WE_all 1Q };
and(1)          g22<1>UD        g0<0,1,0>UD     0xffffUD        { align1 WE_all 1N };
mov(1)          g22.5<1>UD      0xff00UD                        { align1 WE_all 1N };
mov(8)          g23<1>UD        g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g22<8,8,1>UD    0x04080000
                            urb MsgDesc: write HWord mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g20<1>UD        0UD                             { align1 WE_all 1Q };
mov(1)          g20<1>UD        g22<0,1,0>UD                    { align1 WE_all 1N };
mov(1)          g20.2<1>UD      16UD                            { align1 WE_all 1N };
mov(1)          g20.4<1>UD      0x400UD                         { align1 WE_all 1N };
send(8)         null<1>UW       g20<8,8,1>UD    0x02000001
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q };
jmpi(1)         48D                                             { align1 WE_all 1N };
mov(1)          g24.2<1>UD      0x3e005UD                       { align1 WE_all 1N };
mov(8)          g25<1>UD        0xd0d0UD                        { align1 WE_all 1Q };
send(8)         null<1>UW       g24<8,8,1>UD    0x040a00ff
                            data MsgDesc: ( DC OWORD block write, 255, 0) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000012
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
