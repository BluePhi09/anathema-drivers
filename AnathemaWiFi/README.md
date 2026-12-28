# AnathemaWiFi

Intel Wi-Fi 6/6E driver (AX200, AX210; the integrated AX201/AX101/AX203 of 10th and 11th generation chipsets and the
AX211/AX201/AX203/AX101 of 12th generation and later ones): the chip backend (`src/iwl`, `src/wpa`, `src/crypto`, interface in
`include/wifi_backend.h`) and an Ethernet front end (`AnathemaWiFi.cpp`, `anx_sysctl.c`). The native macOS Wi-Fi
front end on the same backend is `../AnxWiFi80211`; its [README](../AnxWiFi80211/README.md) covers both drivers:
building, firmware, what was tested (one real AX201 passed through to a VM, the rest on emulated cards) and the limits. Licences: THIRD_PARTY.md.
The backend also drives the Wi-Fi 5 generation, Wireless-AC 9260, 9560, 9462 and 9461 (`src/iwl/gen1`).
It has code for the Wireless-AC 8265 and 8260 too (24fd, 24f3, 24f4, and the 4165, 24f5 and 24f6; `IwlGen8000.inc`), **never run on a real card**:
off unless the boot-arg `anxwifi_8000=1` is set. It isn't known whether this card decrypts broadcasts under
WPA2. The log says so (`broadcasts under WPA2: ...`), and `anxwifi_swgroup=1` makes the driver do it, as OpenBSD's does.

Built with `QWX_FW_DIR`, it also drives the Qualcomm WCN6855 and QCA6390 (chip backend `src/qwx`).
With `M27_WIFI_MT76=1` on the stick build (or `MT76_FW_DIR=dir` for `build.sh`) it also drives MediaTek's MT7921 and
MT7922 (AMD RZ608 and RZ616), with the backend in `src/mt76`; see [MediaTek](../AnxWiFi80211/README.md#mediatek-mt7921-and-mt7922).
With `M27_WIFI_RTW89=1` (or `RTW89_FW_DIR=dir`) it also drives Realtek's RTL8852CE and RTL8852AE, with the backend in `src/rtw89`; see
[Realtek](../AnxWiFi80211/README.md#realtek-rtl8852ce-and-rtl8852ae). `RTW88_FW_DIR=dir` adds Realtek's Wi-Fi 5 cards (`src/rtw88`), run on simulated cards only;
see [there](../AnxWiFi80211/README.md#realtek-rtl8821ce-8822be-8822ce-8723de-and-8723be).
Atheros's Wi-Fi 4 cards of many older laptops (AR9380, AR9485, AR9580, AR9462, AR1111, QCA9565) are always in it, with the backend in
`src/ath9k`; they need no firmware. **No real card has run it yet**; see [Atheros](../AnxWiFi80211/README.md#atheros-ar9485-and-its-relatives).
Qualcomm's QCA6174, QCA6164 and QCA9377 are always in it too (`src/ath10k`, firmware from the disk). **No real card has run it yet**; see
[Qualcomm](../AnxWiFi80211/README.md#qualcomm-qca6174-qca6164-and-qca9377).
Intel's cards of 2011 and 2012, Centrino Wireless-N 105, 2230 and Advanced-N 6235, are always in it (`src/dvm`, firmware from the disk). **No real card
has run it yet**; see [Intel 105, 2230, 6235](../AnxWiFi80211/README.md#intel-wireless-n-105-2230-and-advanced-n-6235).

This is the bring-up and fallback driver: no IO80211Family or airportd involved, so it is the first step on a new
card, a way online when the native interface doesn't come up, and the smallest front end to copy when porting
another chip to `include/wifi_backend.h`.

Choosing a network: `sudo sysctl -w net.anxwifi.psk=PASSWORD net.anxwifi.ssid=NAME` after boot (`psk` is
write-only; the driver wipes its copy once the join is accepted), or the boot-args `anxwifi_ssid=NAME
anxwifi_psk=PASSWORD`. **Boot-args are plain text on the stick and readable by every local user (`sysctl
kern.bootargs`), so `anxwifi_psk` exposes the Wi-Fi password**; the driver logs a warning when it is used.
`anxwifi_ctl_anybody=1` lets any local user join, leave, power the card and change its MAC (writes otherwise need
root). Both are opt-in; see the [boot-arg notes](../AnxWiFi80211/README.md#boot-args-that-carry-risk-both-opt-in).


`WIFI_FW=files` builds the driver without firmware and with all four makers in it (2.3 MB instead of 19 to 22; 1.6 of them are Realtek's tables). It then reads
the files of its card from `/private/var/db/anathema/firmware` ([../shared/fw_file.h](../shared/fw_file.h)): names, sizes,
hashes and licences are in `crates/anathema-core/data/firmware.json`. A missing or wrong file is left alone, the driver waits
without holding anything up, and starts the card when the file is there, also hours later. `ioreg -l | grep
AnathemaFirmwareMissing` says what it waits for.
