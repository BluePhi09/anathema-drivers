// Clears what a client may have left: this thread's registers, accumulators, flags and address registers, and 1 KB of the 128 KB of
// URB (vertices, push constants) at 1 KB * (group & 127). First it stays until the group with the number g1.3 says (in dword 0x200
// of buffer 0) that it runs: that is the last to start, so by then each of the 140 has a hardware thread to itself, without
// guessing how long to wait. Only then the URB: it holds the constants of groups that haven't started. At the end the mark g1.1
// goes to dword [place of this hardware thread]; not after g1.2 looks in vain.
// g0 thread header, g1 constants: value to fill with, mark, looks, last group, turns to rest between looks (the
// data port is also what fills the shared local memory). SPDX-License-Identifier: MIT
mov(16)         g8<1>UD        g1<0,1,0>UD                      { align1 WE_all 1H };
mov(16)         g10<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g12<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g14<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g16<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g18<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g20<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g22<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g24<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g26<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g28<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g30<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g32<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g34<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g36<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g38<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g40<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g42<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g44<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g46<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g48<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g50<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g52<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g54<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g56<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g58<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g60<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g62<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g64<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g66<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g68<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g70<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g72<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g74<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g76<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g78<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g80<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g82<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g84<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g86<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g88<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g90<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g92<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g94<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g96<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g98<1>UD        g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g100<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g102<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g104<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g106<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g108<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g110<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g112<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g114<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g116<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g118<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g120<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g122<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g124<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(16)         g126<1>UD        g1<0,1,0>UD                    { align1 WE_all 1H };
mov(8)          acc0<1>UD       g1<0,1,0>UD                     { align1 WE_all 1Q };
mov(8)          acc1<1>UD       g1<0,1,0>UD                     { align1 WE_all 1Q };
mov(8)          a0<1>UW         g1<0,1,0>UW                     { align1 WE_all 1Q };
mov(1)          f1<1>UD         g1<0,1,0>UD                     { align1 WE_all 1N };
mov(8)          g3<1>UD         g1.1<0,1,0>UD                   { align1 WE_all 1Q };
mov(8)          g2<1>UD         0x800UD                         { align1 WE_all 1Q };
cmp.nz.f0.0(1)  null<1>UD       g0.1<0,1,0>UD   g1.3<0,1,0>UD   { align1 WE_all 1N };
(+f0.0) jmpi(1) 16D                                             { align1 WE_all 1N };
send(8)         null<1>UW       g2<8,8,1>UD     0x04026e00
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 0, SIMD8, 1 channel) mlen 2 rlen 0 { align1 WE_all 1Q };
send(8)         g4<1>UW         g2<8,8,1>UD     0x02106e00
                            dp data 1 MsgDesc: ( DC untyped surface read, Surface = 0, SIMD8, 1 channel) mlen 1 rlen 1 { align1 WE_all 1Q };
cmp.z.f0.0(1)   null<1>UD       g4<0,1,0>UD     g1.1<0,1,0>UD   { align1 WE_all 1N };
(+f0.0) jmpi(1) 96D                                             { align1 WE_all 1N };
mov(1)          g5<1>UD         g1.4<0,1,0>UD                   { align1 WE_all 1N };
add.nz.f0.0(1)  g5<1>D          g5<0,1,0>D      -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -32D                                            { align1 WE_all 1N };
add.nz.f0.0(1)  g1.2<1>D        g1.2<0,1,0>D    -1D             { align1 WE_all 1N };
(+f0.0) jmpi(1) -128D                                           { align1 WE_all 1N };
jmpi(1)         272D                                            { align1 WE_all 1N };
mov(8)          g7<1>UD         0UD                             { align1 WE_all 1Q };
and(1)          g7<1>UD         g0.1<0,1,0>UD   127UD           { align1 WE_all 1N };
shl(1)          g7<1>UD         g7<0,1,0>UD     4UD             { align1 WE_all 1N };
mov(1)          g7.5<1>UD       0xff00UD                        { align1 WE_all 1N };
send(8)         null<1>UW       g7<8,8,1>UD     0x12080000
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
send(8)         null<1>UW       g7<8,8,1>UD     0x12080040
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
send(8)         null<1>UW       g7<8,8,1>UD     0x12080080
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
send(8)         null<1>UW       g7<8,8,1>UD     0x120800c0
                            urb MsgDesc: write HWord mlen 9 rlen 0 { align1 WE_all 1Q };
mov(1)          g6<1>UD         sr0<0,1,0>UD                    { align1 WE_all 1N };
shr(1)          g6.1<1>UD       g6<0,1,0>UD     5UD             { align1 WE_all 1N };
and(1)          g6.1<1>UD       g6.1<0,1,0>UD   0xf8UD          { align1 WE_all 1N };
and(1)          g6<1>UD         g6<0,1,0>UD     7UD             { align1 WE_all 1N };
add(1)          g6<1>UD         g6<0,1,0>UD     g6.1<0,1,0>UD   { align1 WE_all 1N };
shl(1)          g6<1>UD         g6<0,1,0>UD     2UD             { align1 WE_all 1N };
mov(8)          g2<1>UD         g6<0,1,0>UD                     { align1 WE_all 1Q };
mov(8)          g3<1>UD         g1.1<0,1,0>UD                   { align1 WE_all 1Q };
send(8)         null<1>UW       g2<8,8,1>UD     0x04026e00
                            dp data 1 MsgDesc: ( DC untyped surface write, Surface = 0, SIMD8, 1 channel) mlen 2 rlen 0 { align1 WE_all 1Q };
mov(1)          f0<1>UD         g1<0,1,0>UD                     { align1 WE_all 1N };
mov(16)         g2<1>UD         g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g4<1>UD         g1<0,1,0>UD                     { align1 WE_all 1H };
mov(16)         g6<1>UD         g1<0,1,0>UD                     { align1 WE_all 1H };
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x82000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q EOT };
