# AnathemaIGC: Intel I225/I226 2.5 gigabit Ethernet

An `IOEthernetController` for the igc family (I220-V, I221-V, I225-*, I226-*), ported from OpenBSD's igc(4).

- `igc/`: OpenBSD's igc shared code (`sys/dev/pci/igc_*.c/h`, BSD-3-Clause, Intel and Netgate; `if_igc.h`,
  BSD-2-Clause), each file with its header and `$OpenBSD$` revision. Changes: local includes, `igc_hw.h` takes
  `../igc_osdep.h` in place of OpenBSD's kernel headers, and `if_igc.h` loses OpenBSD's softc/ring structures and
  gets macOS register access and delay macros (marked in the file).
- `AnathemaIGC.cpp`: the IOKit side, after OpenBSD's `if_igc.c` 1.33 (BSD-2-Clause, its header kept): attach, reset,
  init, ring setup, interrupts, link, filters. The IOKit structure follows AnathemaGbE.
- What it does: one Tx and one Rx queue, MSI-X with one vector for the queue pair and link events (MSI, then the
  legacy line, if MSI-X cannot be had), frames copied through 2 KB DMA buffers, IPv4/TCP/UDP checksum offload both
  ways, 10/100/1000/2500 media with autonegotiation. Status (RS) is asked for on every 32nd frame and whenever the
  ring runs low, to cut completion interrupts. The Tx tail register (the doorbell, a trap to the hypervisor in a VM)
  is written once per run of frames, from a work-loop event after the output queue lets go, or every 32 frames.
- Left out: RSS and more queues, TSO, jumbo frames, VLAN tag offload, EEE (off, as OpenBSD's attach leaves it), PTP,
  DMA coalescing, Wake on LAN, sleep/wake.
- IONetworkingFamily on 27 leaves the BSD input counters at 0 (`netstat -I` showed no Ipkts, for AnathemaGbE too);
  this driver adds received frames there itself with `ifnet_stat_increment_in`.

Built by the stick with `M27_NET_IGC=1` (needs `M27_NET=1`). Tested only on QEMU's emulated I226-V (Anthem's
`nic=i226`), no real card yet.
