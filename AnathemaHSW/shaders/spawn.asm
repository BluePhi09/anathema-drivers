// Test only: asks the thread spawner for a child (interface descriptor 1), in front of what the thread does else. Message: PRM volume 7, "Thread
// Spawn Message". The child's first register, its header, comes from the URB: this thread's own, written to the handle that its header names, or (instructions 1 and 2) to a fixed place.
// SPDX-License-Identifier: MIT
mov(8)          g22<1>UD        0UD                             { align1 WE_all 1Q };
and(1)          g22<1>UD        g0<0,1,0>UD     0xffffUD        { align1 WE_all 1N };
or(1)           g22<1>UD        g22<0,1,0>UD    0UD             { align1 WE_all 1N };
mov(1)          g22.5<1>UD      0xff00UD                        { align1 WE_all 1N };
mov(8)          g23<1>UD        g0<8,8,1>UD                     { align1 WE_all 1Q };
mov(1)          g23.7<1>UD      0UD                             { align1 WE_all 1N };
mov(1)          g23<1>UD        g22<0,1,0>UD                    { align1 WE_all 1N };
send(8)         null<1>UW       g22<8,8,1>UD    0x04080000
                            urb MsgDesc: write HWord mlen 2 rlen 0 { align1 WE_all 1Q };
mov(8)          g20<1>UD        0UD                             { align1 WE_all 1Q };
mov(1)          g20<1>UD        g22<0,1,0>UD                    { align1 WE_all 1N };
mov(1)          g20.2<1>UD      16UD                            { align1 WE_all 1N };
mov(1)          g20.4<1>UD      0x400UD                         { align1 WE_all 1N };
send(8)         null<1>UW       g20<8,8,1>UD    0x02000001
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q };
