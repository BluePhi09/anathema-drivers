// Test only: a pixel shader that gives 16 pixels the colour in its first four push constants. SPDX-License-Identifier: MIT
mov(16)         g112<1>F        g2<0,1,0>F                      { align1 WE_all 1H };
mov(16)         g114<1>F        g2.1<0,1,0>F                    { align1 WE_all 1H };
mov(16)         g116<1>F        g2.2<0,1,0>F                    { align1 WE_all 1H };
mov(16)         g118<1>F        g2.3<0,1,0>F                    { align1 WE_all 1H };
sendc(16)       null<1>UW       g112<8,8,1>F    0x90031000
                            render MsgDesc: RT write SIMD16 LastRT Surface = 0 mlen 8 rlen 0 { align1 1H EOT };
