// Test only: counts from 1 to 1000 (the program may change that number) at general state base + 0x3e0040, with a rest after each step, then writes
// 0xd0d0 at + 0x3e0050 and ends as a child thread. It uses no binding table, which a child doesn't get ("ignored for child threads", PRM), but
// stateless writes of 16 bytes with a header of its own. SPDX-License-Identifier: MIT
mov(8)          g24<1>UD        0UD                             { align1 WE_all 1Q };
mov(1)          g24.2<1>UD      0x3e004UD                       { align1 WE_all 1N };
mov(1)          g6<1>UD         1000UD                          { align1 WE_all 1N };
mov(8)          g25<1>UD        0UD                             { align1 WE_all 1Q };
add(8)          g25<1>D         g25<8,8,1>D     1D              { align1 WE_all 1Q };
send(8)         null<1>UW       g24<8,8,1>UD    0x040a00ff
                            data MsgDesc: ( DC OWORD block write, 255, 0) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(1)          g5<1>UD         1000UD                          { align1 WE_all 1N };
add.nz.f0.0(1)  g5<1>D          g5<0,1,0>D      -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
add.nz.f0.0(1)  g6<1>D          g6<0,1,0>D      -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -112D                                           { align1 WE_all 1N };
mov(1)          g24.2<1>UD      0x3e005UD                       { align1 WE_all 1N };
mov(8)          g25<1>UD        0xd0d0UD                        { align1 WE_all 1Q };
send(8)         null<1>UW       g24<8,8,1>UD    0x040a00ff
                            data MsgDesc: ( DC OWORD block write, 255, 0) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000012
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
