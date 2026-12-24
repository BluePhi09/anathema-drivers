# AnathemaBGE

A driver for Broadcom's BCM57765 family of gigabit Ethernet controllers (BCM57761, 57762, 57765, 57766, 57781, 57782,
57785, 57786; the BCM57762 is the chip in Thunderbolt Ethernet adapters), ported from OpenBSD's `bge(4)` and
`brgphy(4)`. On every `M27_NET=1` stick, in place of Apple's driver (`M27_NET_BGE=0` puts Apple's back, for testing it).

macOS 27.3 ships Apple's own `AppleBCM5701Ethernet` for these chips, and `M27_NET=1` already puts it in the stick, but
on Anathema it cannot start: it attaches, then fails in `start()` with "MyAllocIOBuffer - failed to get physical
address", because it relies on an IOMapper (VT-d on Macs) to give its DMA buffers one device address each, and
Anathema runs without one. AnathemaBGE's `IOProbeScore` of 10000 wins the match when both are present.

| File | What | Licence |
|---|---|---|
| `if_bgereg.h` | OpenBSD `sys/dev/pci/if_bgereg.h` 1.137, unchanged up to the softc (the cut is marked at the end) | 4-clause BSD (Bill Paul, Wind River) |
| `brgphyreg.h` | OpenBSD `sys/dev/mii/brgphyreg.h` 1.19, unchanged | 4-clause BSD (Bill Paul) |
| `bge.cpp` | ported from OpenBSD `sys/dev/pci/if_bge.c` 1.409 | 4-clause BSD (Bill Paul, Wind River) |
| `brgphy.cpp` | ported from OpenBSD `sys/dev/mii/brgphy.c` 1.109, plus three helpers from `mii_physubr.c` 1.46 | 4-clause BSD (Bill Paul); 2-clause BSD (NetBSD Foundation) |
| `AnathemaBGE.cpp`, `bge_var.h`, `bge_osdep.h`, `bge_mii.h`, build files | written for Anathema | the repository's |

Design: one standard receive ring (512), receive return ring (1024) and send ring (512) in physically contiguous blocks
below 2 GiB; every slot has a fixed 2 KB buffer that frames are copied through. MSI with tagged status and one-shot
MSI, as `bge(4)` uses on these chips. Receive IPv4/TCP/UDP checksum results are reported; no TX checksum offload, TSO,
jumbo frames, hardware VLAN tagging or wake-on-LAN. Tested on QEMU's `bcm57766` model (Anthem), as 14e4:1686 and
14e4:1682; no real card yet.
