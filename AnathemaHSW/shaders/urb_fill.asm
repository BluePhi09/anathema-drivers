// Test only: group n - 1 fills the 1 KB of URB at n * 1 KB with g1.0 + n * 16; not the first, where its own constants are. SPDX-License-Identifier: MIT
mov(8)          g7<1>UD         0UD                             { align1 WE_all 1Q };
add(1)          g7<1>UD         g0.1<0,1,0>UD   1UD             { align1 WE_all 1N };
shl(1)          g7<1>UD         g7<0,1,0>UD     4UD             { align1 WE_all 1N };
mov(1)          g7.5<1>UD       0xff00UD                        { align1 WE_all 1N };
add(1)          g6<1>UD         g1<0,1,0>UD     g7<0,1,0>UD     { align1 WE_all 1N };
mov(16)         g8<1>UD         g6<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g10<1>UD         g6<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g12<1>UD         g6<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g14<1>UD         g6<0,1,0>UD                    { align1 WE_all 1H };
send(8)         null<1>UW       g7<8,8,1>UD     0x12080000
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
send(8)         null<1>UW       g7<8,8,1>UD     0x12080040
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
send(8)         null<1>UW       g7<8,8,1>UD     0x12080080
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
send(8)         null<1>UW       g7<8,8,1>UD     0x120800c0
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
