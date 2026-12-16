# AnathemaALC: Qualcomm Atheros AR816x/AR817x and Killer E2200/E2400/E2500 Ethernet

An `IOEthernetController` for the AR8161, AR8162, AR8171, AR8172 and the Killer E2200, E2400 and E2500, ported from
FreeBSD's alc(4) (BSD-2-Clause, see THIRD_PARTY.md).

- `alc/if_alcreg.h`: FreeBSD's register header, unmodified.
- `AnathemaALC.cpp`: the hardware code after FreeBSD's `if_alc.c` (the AR816x paths: PHY reset and vendor PHY setup,
  MAC reset, ring and DMA setup, interrupts, receive filter, statistics), the link handling after FreeBSD's
  `atphy.c` (in place of miibus), and the IOKit side after AnathemaGbE.
- What it does: one Tx and one Rx ring of 256 descriptors, frames copied through 2 KB DMA buffers (received frames
  spread over several 1536-byte buffers are reassembled, as alc_rxeof does), MSI-X with one vector (MSI on the
  Killer parts, where alc(4) turns MSI-X off by default; then the legacy line), interrupt moderation as alc(4) sets
  it, 10/100/1000 media with autonegotiation and pause, MAC statistics from the MIB registers, a one-second tick for
  link, statistics and the transmit watchdog. Tx checksum offload is offered as alc(4) does for the AR816x, but
  macOS 27 does not ask for it (every descriptor seen in QEMU carried no checksum flags).
- Left out: the older AR813x/AR815x (L1C/L2C) parts alc(4) also drives, TSO, VLAN tag offload, jumbo MTU, Wake on
  LAN, sleep/wake.
- IONetworkingFamily on 27 leaves the BSD input counters at 0; the driver adds received frames there itself with
  `ifnet_stat_increment_in`.

Built by the stick with `M27_NET_ALC=1` (needs `M27_NET=1`). Tested only on QEMU's emulated AR8171 (Anthem's
`nic=ar8171`, also as an E2200 with `-global ar8171.device-id=0xe091`), no real card yet.
