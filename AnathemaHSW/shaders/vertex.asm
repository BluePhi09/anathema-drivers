// Test only: a vertex shader that puts every vertex at 0, so that nothing is drawn. SPDX-License-Identifier: MIT
mov(8)          g113<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
or(1)           g113.5<1>UD     g113.5<0,1,0>UD 0xff00UD        { align1 WE_all 1N };
mov(16)         g114<1>UD       0UD                             { align1 WE_all 1H };
mov(16)         g116<1>UD       0UD                             { align1 WE_all 1H };
send(8)         null<1>UW       g113<8,8,1>UD   0x8a08c000
                            urb MsgDesc: write HWord mlen 5 rlen 0 { align1 WE_all 1Q EOT };
