# AnathemaAQ: Aquantia (Marvell) Atlantic 10/5/2.5 gigabit Ethernet

An `IOEthernetController` for the Atlantic (AQ1) chips: AQC100, AQC107, AQC108, AQC109, AQC111, AQC112, their S
variants and the D100/D107/D108/D109 ids, and the Atlantic 2 (AQ2) chips: AQC113 (1d6a:04c0), AQC113C (14c0),
AQC113CA (34c0), AQC113CS (94c0), AQC114CS (93c0), AQC115C (12c0), AQC116C (11c0), ported from OpenBSD's aq(4).

- `aq_regs.h`: OpenBSD's register definitions (`sys/dev/pci/if_aq_pci.c` 1.42), AQ1 and AQ2, unchanged, with the
  file's header and its three licence notices (ISC; aQuantia's BSD-3-Clause; Ryo Shimizu's BSD-2-Clause).
- `AnathemaAQ.cpp`: the IOKit side, after the same file: firmware reboot (flash and ROM loader paths), MAC soft reset,
  the firmware mailbox (MIF) reads, the FW 2.x/3.x link control (FW 1.x as OpenBSD: attach only, no link control),
  hardware init, filters, ring setup, interrupts, link. The IOKit structure follows AnathemaIGC.
- AQ2, after OpenBSD's AQ2 paths in the same file: the A2 firmware interface (reboot request and boot status, the
  shared input/output buffers with their transaction counters and handover, MAC address, link options and status),
  the AQ2 filter set-up (unicast and broadcast tags, the action resolver entries that drop unmatched frames and send
  the rest to traffic class 0), AQ2 QoS/ring-to-TC maps, launch-time ratio, the moved TX interrupt moderation
  register, 10BASE-T media. One fix against OpenBSD 1.42: `aq2_fw_reset` clears the broadcast queue index with `&= ~`
  (OpenBSD's line lacks the `~` and so also clears the multicast request bits it has just set).
- What it does: one TX and one RX queue; queue and link events on one interrupt (MSI-X vector 0, else MSI, else the
  legacy line); frames copied through physically contiguous 2 KB DMA buffers; IPv4 header, TCP and UDP checksum
  offload both ways; media 100M/1G/2.5G/5G/10G full duplex (what the chip offers) and auto; link negotiated from
  attach on, as OpenBSD does. TX completions come from the head pointer register; a write-back (and so an interrupt)
  is asked for every 32nd frame and on every frame once the ring runs low.
- Left out: RSS and more queues, TSO/LRO, jumbo frames, VLAN tag
  offload, EEE (off), PTP, Wake on LAN, sleep/wake, host-loaded firmware (cards without flash: OpenBSD does not do
  it either).
- IONetworkingFamily on 27 leaves the BSD input counters at 0; received frames are added there with
  `ifnet_stat_increment_in`, as AnathemaIGC does.

Why not Apple's driver: macOS 27.3 ships `AppleEthernetAquantiaAqtion` (and `M27_NET=1` roots it), and it attaches,
but it treats a multi-page DMA buffer pool as contiguous in device address space, which is only true behind an
IOMapper (VT-d). Anathema runs without one (`dart=0`, DMAR hidden), so its frames come out as zeros once they cross
the first physically contiguous run of pages. AnathemaAQ's IOProbeScore (1000) puts it ahead of Apple's (0).
Its AQC113 class (`AppleEthernetAquantiaAqtion113`, matching 1d6a:00c0/04c0/94c0/93c0/34c0) was tried on the QEMU
model as a black box: it attaches and reports a 10G link, but gets no DHCP lease; it lays its TX buffers out the same
way (base + 2 KiB x k) and leaves receive filter state to the firmware that the model does not know. Not pursued.

On every `M27_NET=1` stick, in place of Apple's driver (`M27_NET_AQ=0` puts Apple's back, for testing it). Tested only on QEMU's emulated AQC107 and AQC113 family
(Anthem's `nic=aqc107`, with `qemu_args="-global aqc107.device-id=0x04c0"` and the other AQ2 ids for the AQ2), no real
card yet. The AQC113 development id 0x00c0 (Linux and Apple match it, OpenBSD does not) is left out, as in OpenBSD.
