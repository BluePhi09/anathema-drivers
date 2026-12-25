// Test only, in front of child.asm: a compute thread that tells the thread spawner it is done ("dereference resource", what the last message of a
// thread says) without ending, and goes on. SPDX-License-Identifier: MIT
mov(8)          g127<1>UD       g0<8,8,1>UD                     { align1 WE_all 1Q };
send(8)         null<1>UW       g127<8,8,1>UD   0x02000010
                            thread_spawner MsgDesc: mlen 1 rlen 0           { align1 WE_all 1Q };
