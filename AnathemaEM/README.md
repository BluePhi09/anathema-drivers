# AnathemaEM: Intel gigabit Ethernet from OpenBSD's em(4)

An `IOEthernetController` for Intel's gigabit parts that OpenBSD's em(4) drives, copper only:

| em(4) type | Parts | PCI IDs (8086:) |
|---|---|---|
| `em_i210` | I210, I211 | 1533, 1534, 1535, 157b (flashless), 1539 (I211) |
| `em_i350`, `em_82576` | I350, 82576 | 1521; 10c9, 10e8, 1526, 150a |
| `em_82574`, `em_82540`, `em_82545` | 82574L/LA, 82540EM, 82545EM (copper) | 10d3, 10f6; 100e; 100f |
| `em_pchlan`, `em_pch2lan` | 82577LM/LC, 82578DM/DC (Ibex Peak), 82579LM/V (Cougar/Panther Point) | 10ea, 10eb, 10ef, 10f0; 1502, 1503 |
| `em_pch_lpt` | I217-LM/V, I218-LM/V (Lynx Point, Wildcat Point) | 153a, 153b, 155a, 1559, 15a0-15a3 |
| `em_pch_spt` | I219 on Sunrise Point and Lewisburg, two Comet Point IDs | 156f, 1570, 15b7, 15b8, 15b9, 15d6, 15d7, 15d8, 15e3, 0d53, 0d55 |
| `em_pch_cnp` | I219 on Cannon Point, Ice Point, Comet Point | 15bb-15be, 15df-15e2, 0d4c-0d4f |
| `em_pch_tgp` | I219 on Tiger Point | 15f4, 15f5, 15f9-15fc |
| `em_pch_adp` | I219 on Alder Point, Raptor Point | 1a1c-1a1f, 0dc5-0dc8 |
| `em_pch_mtp` | I219 on Meteor Point, Lunar Lake, Arrow Lake (550c/550d: Alder Point to Linux, Meteor Point to em(4)) | 550a-5511, 57a0, 57a1 |
| `em_pch_ptp` | I219 on Panther Point, Wildcat Lake | 57b3, 57b4, 57b7, 57b8 |

- `em/`: OpenBSD's em shared code (`sys/dev/pci/if_em_hw.c/h`, `if_em_osdep.h`, `if_em_soc.h`; BSD-3-Clause Intel,
  ISC), each file with its header and `$OpenBSD$` revision. Changes are marked `AnathemaEM:` in the files: local
  includes, `if_em_osdep.h` loses OpenBSD's `pci_attach_args` and sleeps in `msec_delay`, and `if_em.h` is cut down
  to the tunables and macros used, plus the OpenBSD kernel glue in macOS terms (MMIO for bus_space, port I/O for the
  82540's I/O BAR, through which `em_reset_hw` resets that chip, IODelay for DELAY) and a minimal `em_softc` with the
  members the shared code reads. Three fixes in `if_em_hw.c`. Two in `em_k1_workaround_lv` (82579 only): it reads
  `HV_M_STATUS` instead of `BM_CS_STATUS` (register 17 is the EMI data port on that PHY, so OpenBSD's test never saw
  the link), and it turns K1 off at 1000 and 100 Mbit/s, where the 82579 drops packets with K1 on (an erratum,
  handled the same way by Intel's Linux driver; OpenBSD leaves K1 on). One in `em_hv_phy_workarounds_ich8lan`: on an
  82578 of PHY revision 1 it soft-resets the PHY itself instead of calling `em_phy_reset`, which calls the workaround
  again on `em_pchlan`; the two recursed until the kernel stack ran out (a double fault on the QEMU model).
- `AnathemaEM.cpp`: the IOKit side, after OpenBSD's `if_em.c` 1.389 (BSD-3-Clause, its header kept), function by
  function with OpenBSD's names in the comments: attach, hardware init, Tx/Rx unit setup, MSI-X queue mapping,
  interrupts, link, filters, media, the I219 ring flush, the watchdog. Per part as if_em.c does it: packet buffer
  split (48K Rx on the 82540, 20K on the 82574, 26K on the chipset parts, 34K on the I210, 32K on the I350/82576),
  advanced Tx descriptors on the I210/I350/82576 and legacy ones (with legacy checksum context descriptors and the
  IDE bit) elsewhere, CRC stripping asked for on the I210/I350 only and done in rxeof elsewhere, the TARC0 speed-mode
  bit on the 82576, the Sunrise Point transmit errata bits, the I219 descriptor ring flush before every reset, the
  Sunrise Point clock quirk for the legacy interrupt line, ASPM off on the 82574, the GbE flash (BAR1 before
  Sunrise Point, BAR0 + 0xe000 from it) for the chipset parts' NVM and MAC address.
- Interrupts: MSI-X with one vector for the queue pair and link events on the I210, I350 and 82576 (OpenBSD gates
  MSI-X behind `em_enable_msix`, off by default; this driver has used it on those parts since it was written).
  Everything else asks for plain MSI and skips any MSI-X vector, as em(4)'s `em_allocate_legacy` does: the 82574 has
  MSI-X, but routes its queue causes through IVAR when it is on. The 82540 takes the legacy line (em(4) allows MSI only
  after the 82572). On a shared legacy line the filter leaves ICR alone while our causes are masked.
- Data path: one Tx and one Rx queue; frames copied through 2 KB DMA buffers; legacy Rx descriptors on every part,
  as OpenBSD; one doorbell (TDT) per run of frames, as `em_start` does; status (RS) on every 32nd frame, on the last
  frame of each doorbell and when the ring runs low. Checksum offload: IPv4 header, TCP and UDP on the I210/I350/82576,
  TCP and UDP over IPv4 elsewhere; received IPv4 checksums on all.
- Once a second: the link (a link change without its interrupt counts as a missed LSC), anything a lost interrupt
  left behind, the hardware's error and collision counters into the interface's Ethernet statistics
  (`em_kstat_read`), and `em_watchdog` (a reset after 5 s without transmit progress unless the link partner paused
  us).
- Left out: RSS and more queues, TSO, jumbo frames, VLAN tag offload, smart speed (IGP PHYs only), fibre/SerDes/SGMII
  parts (only copper IDs are matched, and a port whose media is not copper is refused), Wake on LAN, sleep/wake, the
  I350's SR-IOV. EEE as the shared code sets it.
- IONetworkingFamily on 27 leaves the BSD input counters at 0; received frames are added there with
  `ifnet_stat_increment_in`.

Built by the portable stick (`70-stick-portable.sh`) with `M27_NET=1`, in place of AnathemaGbE: `M27_NET_GBE=1`
builds AnathemaGbE instead, never both, since they match the same cards. The Mac `70-stick.sh` still builds
AnathemaGbE. Tested only in QEMU, no real card yet (below). The third-party AppleIGB (`M27_NET_3P`) matches the
I210/I350/82576 IDs: do not build both.

## Tested (QEMU models only, 2026-12-15)

macOS 27.3 (26C5056a) headless guest, 3 GB, `-netdev user`. Each macOS run: the driver attaches (`AnathemaEM: <part>
(8086:<id> ...), ..., MSI`), 1000baseT full duplex, DHCP 10.0.2.15, ping 5/5, a 32 MiB download and a 24 MiB upload
with matching sha256, three `ifconfig en0 down/up` with the link back each time, the same traffic again, no panic, no
guest errors from the model. "Reboot" adds a guest reboot after the first boot, the driver attaching again and the
full list after it. Linux is the model checked against Linux's own e1000e/e1000 (probe, MSI or INTx, the same
transfers, down/ups, no model warnings). Models: QEMU's `e1000`, `e1000e`, `igb`, and the I210/I350 and I219 models of
[Anthem's QEMU](https://github.com/destinal/anthem-qemu) (`i219,device-id=...`; Tiger Point and later from its
`wip/i219-new`).

| Part | ID | Model options | Linux | macOS | Reboot |
|---|---|---|---|---|---|
| 82540EM | 100e | `e1000` | pass (INTx) | pass, legacy interrupt | pass |
| 82574L | 10d3 | `e1000e` | pass | pass | pass |
| 82577LM | 10ea | `i219,device-id=0x10ea` | pass | pass | pass |
| 82577LC | 10eb | `...,me=off,smbus=on` (PHY in SMBus mode at boot) | not run | pass | not run |
| 82578DM | 10ef | `i219,device-id=0x10ef` | pass | pass | pass |
| 82578DC | 10f0 | `...,me=off,smbus=on` | not run | pass | not run |
| 82579LM | 1502 | `i219,device-id=0x1502`; also `me=off,smbus=on` | pass | pass, both | pass |
| 82579V | 1503 | `i219,device-id=0x1503` | not run | pass | not run |
| I217-LM | 153a | `i219,device-id=0x153a` | pass | pass | pass |
| I219-LM (Sunrise Point) | 156f | `i219,device-id=0x156f`; macOS with `x-flush-required=on` (ring flush asked for) | pass | pass | not run |
| I219-LM (Cannon Point) | 15bb | `i219`; also `ulp=on` and `me=off,ulp=on` | pass | pass, all three | pass |
| I219-LM (Tiger Point) | 15fb | `i219,device-id=0x15fb` | pass | pass | pass |
| I219-LM (Alder Point) | 1a1e | `i219,device-id=0x1a1e` | pass | pass | not run |
| I219-LM (Meteor Point) | 550a | `i219,device-id=0x550a` | pass | pass | not run |
| I219-LM (Panther Point) | 57b3 | `i219,device-id=0x57b3`; also `me=off,ulp=on` | pass | pass, both | not run |
| I210 | 1533 | `i210` | pass (igb, run for #141) | pass, MSI-X | pass |
| I211 | 1539 | `i210,device-id=0x1539` | not run | pass, MSI-X | not run |
| I350 | 1521 | `i210,device-id=0x1521` | not run | pass, MSI-X | not run |
| 82576 | 10c9 | `igb` | not run | pass, MSI-X | not run |

Also: the I219 (15bb) on macOS 27.3 build 26C62, reboot included; the 82540, 82574 and I219 (15bb) again on a QEMU build with the
e1000 I/O BAR window and the e1000e FCS fix, Linux first. Without an ME and with the PHY in ULP at boot, one run
power-cycled the PHY (LANPHYPC) 10 times; with the ME, never. With PHY revision 1 (the model's 82578) em(4)'s PHY
workaround and `em_phy_reset` called each other until the stack ran out; that is the third marked fix above.
