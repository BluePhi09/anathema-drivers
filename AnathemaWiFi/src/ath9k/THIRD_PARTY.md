<!-- For the repository's THIRD_PARTY.md, next to the other Wi-Fi drivers. -->
## FreeBSD's Atheros hardware layer (Wi-Fi drivers, Atheros AR9380, AR9485, AR9580, AR9462, AR1111, QCA9565)

From FreeBSD src (revision cf678cafceed), in `tools/m27/kext/AnathemaWiFi/src/ath9k/hal/`, each file with its own header kept:

- `ar9300/` from `sys/contrib/dev/ath/ath_hal/ar9300/`: ISC, Copyright (c) 2002-2014 Atheros Communications, Inc. and Qualcomm Atheros,
  Inc., (c) 2002-2009 Sam Leffler, Errno Consulting. Not taken: the makefile and what the driver doesn't use of it. Changed, each place marked "ANX" or "Anathema":
  - `ar9300_attach.c`, `ar9300_freebsd.c`: no entries for radar, spectral scan, Bluetooth coexistence and the other parts left out.
  - `ar9300_eeprom.c`: calibration that can't be read counts as blank, a damaged block's length is checked, and waits for a chip that no
    longer answers come to an end.
  - `ar9300_xmit.c`: no copy to a status ring that isn't there yet.
  - `osprey_reg_map_macro.h`: only the 21 macros in use.
  `ar9300phy.h` is unchanged. Below its ISC permission it says "Qualcomm Atheros Confidential and Proprietary"; FreeBSD's own copy has the same
  two texts, byte for byte.
- `ah.c`, `ah.h`, `ah_*.h`, `ah_regdomain.c`, `ah_regdomain/`, `ar5416/`, `dev/ath/ath_hal/ar5212/` from `sys/dev/ath/ath_hal/`, and `ath_hal/ah_btcoex.h`:
  ISC, Copyright (c) 2002-2009 Sam Leffler, Errno Consulting; (c) 2002-2011 Atheros Communications, Inc.; (c) 2014 Qualcomm Atheros, Inc. Changed: `ah_desc.h`
  (a transmit report's number has 16 bits).
- `net80211/_ieee80211.h`, `net80211/ieee80211_regdomain.h` from `sys/net80211/`: BSD-2-Clause, Copyright (c) 2001 Atsushi Onoe,
  2002-2008 Sam Leffler, Errno Consulting. Unchanged.

Written anew for this project, because FreeBSD's files of these names carry no licence or one with terms of its own:
`ar9300/ar9300_stub.h`, `ar9300/ar9300_stub_funcs.h`, `ar9300/ar9300_freebsd.h`, `ar9300/ar9300_freebsd_inc.h`,
`ar9003/ar9300_devid.h`; also `ah_osdep.h` and `opt_ah.h`. No code from Linux's ath9k (parts of which are GPL) was used or read.

The driver over that layer (`src/ath9k/*.c`, `*.cpp`) is this project's; the order of its calls follows FreeBSD's `if_ath.c`,
`if_ath_tx_edma.c` and `if_ath_rx_edma.c` (`sys/dev/ath/`, BSD-2-Clause, Copyright (c) 2002-2009 Sam Leffler, Errno Consulting).
The chips need no firmware.
