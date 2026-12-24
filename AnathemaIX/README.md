# AnathemaIX: Intel 82599 (X520), X540 and X550 10 gigabit Ethernet

An `IOEthernetController` for the 82599 of the X520 cards (8086:10fb, 1557, 154d SFP+; 151c 10GBASE-T; 10fc XAUI), the
X540-T1/T2 and X550-T1/T2 (ixgbe family), ported from OpenBSD's ix(4).

- `ix/`: OpenBSD's ixgbe shared code (`sys/dev/pci/ixgbe.c`, `ixgbe.h`, `ixgbe_type.h`, `ixgbe_phy.c`,
  `ixgbe_82599.c` 1.19, `ixgbe_x540.c`, `ixgbe_x550.c`; BSD-3-Clause, Intel), each file with its header and
  `$OpenBSD$` revision.
  Changes: local includes, and `ixgbe.h` takes `../ix_osdep.h` in place of OpenBSD's kernel headers, with macOS
  register access and delay macros (marked in the file). The 82598, E610 and VF files are not built:
  `ix_glue.c` answers their init hooks with "not supported".
- `AnathemaIX.cpp`: the IOKit side, after OpenBSD's `if_ix.c` 1.231 (BSD-3-Clause, Intel, its header kept): attach,
  init, stop, ring setup, interrupts, link, filters, media. The IOKit structure follows AnathemaGbE and AnathemaIGC.
- What it does: one Tx and one Rx queue on MSI-X vector 0 and link/other causes on vector 1, as OpenBSD (one MSI-X
  vector for both, then MSI, then the legacy line, if two vectors cannot be had), frames copied through 2 KB DMA
  buffers, IPv4/TCP/UDP checksum offload both ways, autonegotiated 10G/5G/2.5G (X550)/1G/100M media. On the
  82599 SFP+ parts, the module is identified over I2C and set up as if_ix.c does (`ixgbe_handle_mod`,
  `ixgbe_handle_msf`, multispeed fiber with 1G fallback, laser off while down); media follow the module
  (10GBASE-SR/1000BASE-SX, 10GBASE-LR/1000BASE-LX, twinax as 10GBASE-CR1).
- Left out: RSS and more queues, TSO, LRO/RSC, jumbo frames, VLAN tag offload, the X550EM SFP+/backplane parts,
  82598, E610, DMA coalescing, Wake on LAN, sleep/wake. 82599 backplane IDs (KX4/KR) are not matched.
- IONetworkingFamily on 27 leaves the BSD input counters at 0; this driver adds received frames there itself with
  `ifnet_stat_increment_in` (as AnathemaIGC).

Built by the stick with `M27_NET_IX=1` (needs `M27_NET=1`). Tested only on QEMU's emulated X550-T / X540-T2 and
82599 (Anthem's `nic=x550`, the `x550` QEMU device; the 82599 with `qemu_args="-global x550.device-id=0x10fb"`
and the device's `sfp=sr|da|none`), no real card yet.
