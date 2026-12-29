<!-- For the repository's THIRD_PARTY.md, next to the other Wi-Fi drivers. -->
## OpenBSD's iwn(4) (Wi-Fi drivers, Intel Centrino Wireless-N 105 and 2230, Advanced-N 6235)

From OpenBSD src, `sys/dev/pci/`, in `tools/m27/kext/AnathemaWiFi/src/dvm/`, the notices kept. ISC, Copyright (c) 2007-2010 Damien Bergamini.

- `if_iwnreg.h` (1.60, 2026/01/26): registers, commands, reports. Changed: the bus macros, and one table is static.
- `dvm_hw.c`, `dvm_hw.h` (from `if_iwn.c` 1.264, 2025/02/04, and `if_iwnvar.h` 1.42): the hardware layer. Only the chip families of these cards are left; memory,
  waiting, printing, interrupts and whatever touched net80211 are rewritten, and what the card says is checked before it is used.
- `dvm_drv.c`: this project's driver over that layer; the contents and the order of the commands follow `if_iwn.c`, so it carries the same notice.

The rest of the folder (`dvm_sta.c`, `dvm_ccmp.c`, `DvmBackend.cpp`, the small headers) is this project's, BSD-3-Clause. No code of Linux's iwlwifi (whose part for
these cards is GPL only) was used or read.

**Firmware**: `iwlwifi-105-6.ucode`, `iwlwifi-2030-6.ucode` and `iwlwifi-6000g2b-6.ucode` from linux-firmware (tag 20261124, folder `intel/iwlwifi`), Copyright (c) 2006-2021
Intel Corporation, under `LICENCE.iwlwifi_firmware`: binary form only, unchanged. They aren't in this repository.
