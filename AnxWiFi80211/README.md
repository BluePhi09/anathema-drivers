# Wi-Fi: AnxWiFi80211 and AnathemaWiFi

Two drivers for Intel Wi-Fi 5, 6 and 6E cards on macOS 27.3. They share one chip backend, and a stick carries one of them
(both match the same cards):

| chip | PCI ids (8086:) | firmware |
|------|-----------------|----------|
| AX200 (discrete, M.2 or PCIe) | 2723 | `iwlwifi-cc-a0-77` |
| AX201, AX101, AX203 in 10th-11th generation laptops and Jasper Lake (CNVi: the MAC is in the chipset, the radio a small module) | 02f0 06f0 34f0 3df0 4df0 43f0 a0f0 | by the chipset's MAC step: `iwlwifi-Qu-b0-hr-b0-77`, `iwlwifi-Qu-c0-hr-b0-77` or `iwlwifi-QuZ-a0-hr-b0-77` |
| AX210 (discrete, the usual M.2 upgrade card) | 2725 | `iwlwifi-ty-a0-gf-a0-77` + `iwlwifi-ty-a0-gf-a0.pnvm` |
| AX211 in 12th to 14th generation Core (CNVi) | 51f0 51f1 54f0 7a70 7af0 7f70 | `iwlwifi-so-a0-gf-a0-77` + `.pnvm` |
| AX201, AX203, AX101 in the same machines (an HR radio behind the same ids) | the same six | `iwlwifi-so-a0-hr-b0-77` |
| AX211 in Meteor Lake (CNVi) | 7e40 2729 | `iwlwifi-ma-b0-gf-a0-89` + `.pnvm` |
| Wireless-AC 9260 (discrete, M.2) | 2526 271b 271c | `iwlwifi-9260-th-b0-jf-b0-46` |
| Wireless-AC 9560, 9462, 9461 in 8th-9th generation laptops and Gemini Lake (CNVi) | 9df0 a370 30dc 31dc | `iwlwifi-9000-pu-b0-jf-b0-46` |
| the same modules in 10th-11th generation laptops and Jasper Lake | the AX201's seven | by the MAC step: `iwlwifi-Qu-b0-jf-b0-77`, `iwlwifi-Qu-c0-jf-b0-77` or `iwlwifi-QuZ-a0-jf-b0-77` |
| Wireless-AC 8265 and 8260 (C step only): **never run on a real card**, off without boot-arg `anxwifi_8000=1` | 24fd; 24f3 24f4, 24f5 24f6 (sold as 4165) | `iwlwifi-8265-36`; `iwlwifi-8000C-36` |

The four with an AX210 or AX211 firmware (`ty`, `so`, `ma`) are the "AX210 generation": another boot (an image loader and a context the device reads by itself), a
platform NVM file (PNVM) with regulatory and calibration data for the card's SKU, and other ring formats
(`../AnathemaWiFi/src/iwl/gen3/`). Their PCI ids also come with a 9560-family radio (JF), which is supported only behind the AX201's ids.
The AX411 (two GF radios) would need `iwlwifi-so-a0-gf4-a0-77`, which the build does not embed. Meteor Lake's
firmware knows only the newer station commands (Linux's "MLD API"), which the driver uses there.
Which chip, which firmware, and what differs for an integrated part is in `../AnathemaWiFi/src/iwl/iwl_devices.c`.

A build that asks for it (`M27_WIFI_QWX=1`, see "Firmware") also has a Qualcomm backend, for both drivers:

| chip | PCI ids (17cb:) | firmware |
|------|-----------------|----------|
| WCN6855 ("QCNFA765", Wi-Fi 6E M.2 cards and laptops) | 1103 | `ath11k/WCN6855/hw2.0` |
| QCA6390 | 1101 | `ath11k/QCA6390/hw2.0` |

The MediaTek MT7921/MT7922 and the Realtek RTL8852CE and RTL8852AE have sections of their own below.

| kext | bundle id | what macOS sees | how a network is chosen |
|------|-----------|-----------------|-------------------------|
| `AnxWiFi80211` (this directory) | `net.summyt.anathema.io80211` | a real Wi-Fi interface (IO80211Family): System Settings > Wi-Fi scans, lists networks, joins open and WPA2 networks; airportd runs the WPA2 handshake | the normal macOS UI (System Settings, `networksetup`) |
| `../AnathemaWiFi` | `net.summyt.anathema.wifi` | a plain Ethernet interface (IOEthernetController); the driver runs WPA2 itself | at run time the `net.anxwifi.*` sysctls (`ssid`, `psk`, `scan`, `power`, `mac`; writes need root), or boot-args `anxwifi_ssid=`, `anxwifi_psk=` (plain text, see below) |

`AnxWiFi80211` = the IO80211 front end (here) + the chip backend in `../AnathemaWiFi/src` (compiled from there,
unchanged). `AnathemaWiFi` = the Ethernet front end + the same backend. The interface between them is
`../AnathemaWiFi/include/wifi_backend.h` (its README explains the model). AnathemaWiFi continues the stage-1
driver that was here before (card probe and firmware parser); `src/iwl/fw.c` is that parser.

AnathemaWiFi is the bring-up and fallback driver: it needs nothing from IO80211Family or airportd, so it is the
first thing to get working on a new card, the way to get online when the native interface doesn't come up, and the
smallest example of a front end for anyone porting another chip to `wifi_backend.h`.

## Build and test

Both build on Linux from this repository alone, with LLVM clang and `anathema-kextld`, against the SDK's
Kernel.framework headers (`tools/m27/kext/fetch_kernel_headers.py`):

    bash tools/m27/kext/portable/build.sh tools/m27/kext/AnxWiFi80211
    bash tools/m27/kext/portable/build.sh tools/m27/kext/AnathemaWiFi
    bash tools/m27/kext/AnathemaWiFi/test/run.sh          # host tests: WPA2 4-way handshake, CCMP replay counters, firmware parser

On a stick, step 70: `M27_NET=1 M27_WIFI=native` (AnxWiFi80211) or `M27_NET=1 M27_WIFI=intel` (AnathemaWiFi)
with `M27_KEXT_LINUX=1 tools/m27/r273/pipeline/70-stick-portable.sh`. The native build also checks our vtables slot by slot
against `abi/` (`tools/vtcheck.py`, needs `llvm-nm` and `llvm-objdump`).

**Firmware.** Intel's firmware files (table above) are embedded in the kext at build time, and the driver picks the
one for the chip it finds (about 19 MB for all of them, with the PNVM files). They are never committed. They are in linux-firmware
(https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git, or a distribution's `linux-firmware` /
`firmware-iwlwifi` package). The stick build (`70-stick-portable.sh`) downloads the pinned files and Intel's licence
with `tools/m27/drivers/wifi/fetch_firmware.py` (hashes checked) and puts the licence next to the stick. A kext built
directly with `build.sh` embeds those it finds in `IWL_FW_DIR` (default `/usr/lib/firmware`; `.ucode` or
`.ucode.zst`; the names: `../AnathemaWiFi/src/iwl/fw_blob.py --names`). `IWL_FW=path` embeds that one file only, in
either build. Intel's firmware licence (`LICENCE.iwlwifi_firmware` in linux-firmware) allows redistribution in binary
form; a built kext or stick that is handed out contains the firmware, so it must carry that licence.

**Qualcomm.** `M27_WIFI_QWX=1` beside `M27_WIFI` adds the Qualcomm backend (`../AnathemaWiFi/src/qwx`, a port of
OpenBSD's qwx(4)) to whichever driver is built. Its firmware (`amss.bin`, `m3.bin`, `board-2.bin` of each chip and the
WCN6855's `regdb.bin`, 17 MB together) comes from linux-firmware through
`tools/m27/drivers/wifi/fetch_firmware_ath11k.py` (pinned, hashes checked) and is embedded the same way; Qualcomm's
licence and notices are put next to the stick. With `build.sh` directly, set `QWX_FW_DIR` to the directory that script
filled (`QWX_CHIPS=wcn6855` leaves the other chip out).

**The system disk needs** (separate pull requests): the m27aot fix that makes `_os_feature_enabled_impl` return a
bool (without it airportd keeps Wi-Fi off), and the sandbox stand-in with per-process state (without it wifip2pd
exits at start and airportd hangs waiting for it).

Boot-args: `anx80211_backend=mock` runs the native front end on a fake chip (no card needed); `anxwifi_mac=random`
gives AnathemaWiFi a random station address.

One network with several access points: macOS picks the strongest when it joins and leaves moving on to the driver. When
our own signal is -75 dBm or less and another access point of the same network is at least 12 dB stronger in two scans
running, the driver gives the link up and macOS joins the stronger one by itself (`include/anx_back_to_strong.h`; tested
by `test/test_back.sh`). After a move it stays for a minute, then for two, up to ten. `anroam=0` switches this off.

### Boot-args that carry risk (both opt-in)

Nothing below happens unless you set the boot-arg yourself; the driver logs one warning line at boot when either
is set (never the password).

- **`anxwifi_psk=PASSWORD` (AnathemaWiFi) and `anx80211_testjoin=SSID:PASSWORD` (AnxWiFi80211) put your Wi-Fi
  password in plain text.** Boot-args are stored as plain text on the stick, and every local user can read them
  (`sysctl kern.bootargs`). The safer ways: with AnathemaWiFi, give the password after boot with
  `sudo sysctl -w net.anxwifi.psk=PASSWORD net.anxwifi.ssid=NAME` (it is write-only, and the driver wipes its
  copy once the join is accepted); with AnxWiFi80211, join from System Settings.
- **`anxwifi_ctl_anybody=1` (AnathemaWiFi) lets any local user** join and leave networks, power the card off and
  on, and change its MAC address through `net.anxwifi.*`. Without it those writes need root. It is meant for
  images where `sudo` can't be used.

## What was tested, and what was not

**One real card**, an AX201 (Killer AX1650i, 8086:06f0) passed through to 27.3 in a VM on 2026-12-23: both drivers find the
networks and join WPA2 on 2.4 and 5 GHz, this one from System Settings, at 12 to 15 Mbit/s (802.11a/g rates only so far).
Everything else ran **only in QEMU, on emulated cards** (our own QEMU device model, not part of this repository and not in
upstream QEMU), sleep and waking too.

The first two entries are the AX200; then the integrated parts and the AX210 generation.

- AnxWiFi80211, in boots of 27.3: System Settings lists both test networks; Connect on an open network and on a
  WPA2-PSK network (password typed in the dialog) both say "Connected"; DHCP, ping, HTTP; 100 MB download (71 MB/s
  in the model), 180 pings with no loss, one association held 23 minutes; the link-quality report keeps airportd
  from dropping the link. The `M27_NET=1 M27_WIFI=native` stick built from this tree: joins the open network,
  DHCP, 5/5 pings and a 50 MB download over the Wi-Fi interface.
- AnathemaWiFi: open and WPA2 joins at boot and at run time, 5 GHz (channel 36), hidden SSIDs, GTK and PTK rekey,
  AP loss and rejoin, roaming between two BSSs of one SSID, firmware crash and restart, Wi-Fi off/on, a 100 MB
  download with 600 pings and a 200 MiB upload.
- AX201, AX101, AX203 (2026-12-14, headless 27.3). AX201 (02f0, QuZ) with both drivers: open and WPA2 joins at boot
  (AnxWiFi80211 through its `anx80211_testjoin` hook), DHCP, ping, 20 MiB down and up with matching checksums, and
  the same after a reboot. AnathemaWiFi also: switching networks, Wi-Fi off/on, LAR, firmware crash and restart. WPA2
  and the same traffic, one boot each, with AnathemaWiFi: AX201 on 34f0 (Qu B0), 3df0 (Qu C0), 43f0 and a0f0 (QuZ),
  AX101 on 4df0, AX203 on 06f0. Joining through `networksetup` failed on that system disk with -3900, on the AX200
  too, before the driver was asked; System Settings was not tried with these chips.
- AX210 generation (2026-12-14, headless 27.3). AX210 (2725) with both drivers: PNVM, open and WPA2 joins at boot
  (AnxWiFi80211 through `anx80211_testjoin`), DHCP, ping, 20 MiB down and up and 120 MiB up with matching checksums,
  and WPA2 again after a reboot. WPA2 and the same traffic, with both drivers: AX211 on 51f0 (So) and 7e40 (Ma), AX201 on
  54f0 (So with an HR radio); with AnathemaWiFi only, one boot each: AX211 on 51f1, 54f0, 7a70, 7af0, 7f70 and 2729.
  AnathemaWiFi on 2725 and 7e40 also: firmware crash and restart, GTK and PTK rekey, Wi-Fi off/on, switching networks.
  Not tried: System Settings, LAR. After an audit (2026-12-15) the emulated card holds the driver to much more: the
  firmware images and the PNVM byte for byte, one packet per receive buffer with stale bytes behind it, the reset and
  stop sequence, receive antennas, and what a network asks (rates, slot, protection, DTIM). The driver as it was before
  joins nothing there; now 2725 and 7e40 with AnathemaWiFi run without a complaint: 2.4 and 5 GHz and back, channel
  switch, scan under traffic, firmware crash and hang, stuck transmit queue, radio switch, heat (2725 only), and access
  points with long beacons, no low rates, 802.11b protection, lost handshake answers and repeated frames.
- An AX210 or AX211 whose own memory names no radio type gets it from the radio module (51f0 with a blank OTP: joins).
- 9260, 9560, 9462 (2026-12-15, headless 27.3, on an emulated card that Linux 7.3.8 passes without a complaint). Both drivers on
  2526, 9df0 and, as a JF radio behind an AX201 id, 02f0: WPA2 join at boot, DHCP, ping, 24 MiB down and 20 MiB up with matching
  checksums; 2526 and 02f0 again after a reboot, 2526 also on the open network. AnathemaWiFi only, one boot each: 271b 271c a370
  30dc 31dc, a 9462, a 9462 on 34f0, 5 GHz, a hidden network. The 9461 was only checked by name. On 2526 also: the driver settles at the
  fastest rate that gets through (24, 5.5 and 1 Mb/s when only that much does, 54 again when the air is clear) without losing one of
  6707 pings; firmware crash and hang, DMA error, stuck transmit queue, heat, radio switch, rekeys, channel switch, 802.11b protection,
  repeated frames, a scan under traffic, leaving under load.

**Qualcomm WCN6855 and QCA6390**, also only on an emulated card (`wcn6855`, our own model, which does not run Qualcomm's
firmware; Linux's ath11k passes on it), headless 27.3:

- Both chips with both drivers: WPA2 join (AnxWiFi80211 through its `anx80211_testjoin` hook), DHCP, ping, 32 MiB down and
  up with matching checksums, and the same after a reboot.
- AnathemaWiFi, both chips: an access point that says its handshake messages again, sends frames twice and has long
  beacons (over 600 bytes); a replayed frame; group and pairwise rekeys; the access point's change to another channel; a firmware crash and
  a firmware that stops answering (both restarted by themselves).
- AnathemaWiFi, WCN6855: a 5 GHz and a hidden network, a wrong password (stays down), `net.anxwifi.country` (leaves a
  channel the new country does not have), a board data variant named by SMBIOS, an interrupt that never comes (noticed,
  then polled every 5 ms).

Known limits:

- The chips in the table at the top only; 7000 series cards are not covered. The 8265 and 8260 have only been built
  and host tested.
- 9260/9560 on their own ids: the firmware has no rate control of its own, so the driver does it (AMRR): it starts at the
  slowest rate after a join and goes up one step every half second while there is traffic.
- 2.4 and 5 GHz only: no 6 GHz on the AX210/AX211 (no scan of those channels, and the front ends have no 6 GHz band).
- AX210/AX211: the PNVM always comes from Intel's file. Some laptop makers keep their own in a UEFI variable
  (`UefiCnvWlanOemSignedPnvm`); it is not read. Linux falls back to the file too when the variable is not there.
- Qualcomm: one MSI vector, no 6 GHz, no fragments. The radio switch is not read (ath11k, which this follows, has no code
  for it). The QCA2066 (also 17cb:1103) is recognised and refused. OpenBSD has the QCA6390 switched off, so that chip is
  the less proven one.
- Legacy rates only (11a/b/g, at most 54 Mb/s): the association carries no HT/VHT/HE capabilities.
- WPA2-PSK, WPA3-Personal (SAE) and protected management frames, all with CCMP, and open networks. No 802.1X, TKIP or GCMP. Atheros ath9k
  and ath10k cards: WPA2 and open only, a WPA3-only network can't be joined with them. A network that offers WPA2 AND WPA3 is joined with
  WPA2 for ten minutes after WPA3 failed twice; one that offers WPA3 only never is. No power save, no background scanning, roaming
  only after link loss. An access point that moves to another channel of the same band is followed; to the other band,
  the link is dropped and joined again.
- The country comes from `anxwifi_country=XX`, `sysctl net.anxwifi.country` (AnathemaWiFi) or macOS (AnxWiFi80211), or from
  what the firmware finds out. Without one the card keeps to its own world settings; the drivers never guess one. A
  laptop's own transmit power tables (SAR) are not read, on purpose.
- After a firmware error or a hang both drivers start the card again, five tries in a row. With the machine's radio
  switch off they wait for it; a card that reports a critical temperature rests for a minute.
- A WPA2 password **saved** in the keychain (`networksetup -addpreferredwirelessnetworkatindex`, or rejoin after
  reboot) is refused to airportd with -25308: the keychain item trusts Apple-signed airportd, and ours is
  recompiled and ad-hoc signed. A password typed in System Settings works. To test the driver's join path with a
  saved password we once used a throwaway VM with a test keychain that trusts airportd; that was a test-only
  relaxation, nothing in this tree does it.
- The Wi-Fi menu in the menu bar and Control Center highlight but draw no window (a platform drawing issue, the
  data reaches ControlCenter); use System Settings.

## MediaTek MT7921 and MT7922

Both drivers can also carry a second chip backend, `../AnathemaWiFi/src/mt76`, for the cards in many AMD laptops:

| chip | PCI ids (14c3:) | firmware |
|------|-----------------|----------|
| MT7921 (also sold as AMD RZ608) | 7961 0608 | `WIFI_MT7961_patch_mcu_1_2_hdr.bin`, `WIFI_RAM_CODE_MT7961_1.bin` |
| MT7922 (also sold as AMD RZ616) | 7922 0616 | `WIFI_MT7922_patch_mcu_1_1_hdr.bin`, `WIFI_RAM_CODE_MT7922_1.bin` |

The MT7920 and the MT7925 are not supported. Add `M27_WIFI_MT76=1` to the stick
build. It downloads MediaTek's files from linux-firmware (pinned, hashes checked, `fetch_firmware_mt76.py`), embeds them, and puts
MediaTek's licence and the notice of two BSD-3-Clause-Clear functions next to the stick. `build.sh` alone takes
`MT76_FW_DIR=dir` with those files. Without either, the kext has no MediaTek code.

**Radio rules.** Before the first frame the driver gives the firmware the country records of its own file, the channels
it may use and a power limit for every channel and rate. A card that refuses any of them is stopped, and before each
join the limit is read back. Channels and limits are always this driver's world domain, the lowest of the public rules
named in `mt76_air.c`: 2.4 GHz channels 1-11 at 20 dBm; 12, 13 and all of 5 GHz only where an access point is heard;
52-144 as radar channels; 5725-5850 MHz at 13 dBm; channel 14 and anything above 165 never. A country (`anxwifi_country=XX`,
`net.anxwifi.country`, or macOS) only picks the firmware's records. Without one it is "00", the world.

**Tested only in QEMU, on our own model of the two chips, with MediaTek's real firmware files downloaded to it. No real
card has run this yet.** See the pull request that added it for the list.

An MT7925, the next generation, has run on a real laptop (#397). What that showed about code the MT7921 shares: the
firmware may report lost beacons while they arrive (now ignored unless we hear none either), 24 or 48 networks are not enough in a
block of flats (now 128, the one longest unseen goes first), and the first question for the transmit power can stay unanswered (now asked
three times). The model does all three on request.

**Trying it on a real card.** `tools/m27/kext/wifi-report.sh` (macOS, `sudo sh`) writes what a tester can send: chip, firmware, number of
networks, joins, rate and errors, never a name, an address or a password. It works for every card these drivers support.

Limits, besides those above for all cards:

- 2.4 and 5 GHz, 20 MHz, no 6 GHz.
- When the access point moves to another channel, the driver stops sending, leaves, and joins it again there: some
  seconds without a network.
- The access point's WMM parameters are not used, and the power constraint it may announce is not applied.
- Nothing is sent to keep an idle link alive. Whether MediaTek's firmware does that by itself is not known without a card.

## Realtek RTL8852CE and RTL8852AE

A third chip backend, `../AnathemaWiFi/src/rtw89`, drives the RTL8852CE (PCI 10ec:c852, Wi-Fi 6E, up to 160 MHz) and
the RTL8852AE (10ec:8852 and 10ec:a85a, Wi-Fi 6, up to 80 MHz, no 6 GHz). The chip code is Realtek's rtw89 driver
from Linux 7.3.8, taken under its BSD-3-Clause option and nearly unchanged; what it expects from Linux around it is written for this
project. Add `M27_WIFI_RTW89=1` to the stick build. It downloads Realtek's firmware from linux-firmware (`rtw8852c_fw-2.bin`, and
`rtw8852a_fw-1.bin` where the download has it; pinned,
hash checked by the download and again by the build), embeds it, and puts Realtek's licence and the driver's next to the stick.
`build.sh` alone takes `RTW89_FW_DIR=dir`. The driver people get (`WIFI_FW=files`) has the Realtek code but no firmware: it reads
the card's file from the installed system, where the person's PC puts it after Realtek's licence was accepted. The sister chips
(8851BE, 8852BE, 8922AE) have no code here, no personality names them, and the hardware check says "not yet".

**Radio rules.** Channels are always this project's world table (`src/world/world_channels.h`): 1-11 free; 12, 13 and all of 5 GHz only
where an access point is heard, and never a probe request there; no 14, nothing above 165, no 6 GHz. Power comes from Realtek's own
tables for "worldwide". `net.anxwifi.country` is not used.

**The RTL8852CE was tested only in QEMU, on our own model of the chip, with Realtek's real firmware file downloaded to it. No real card has run this
yet.** The commands the driver gives the firmware were compared byte by byte with those of unchanged Linux on the same model.

**The RTL8852AE has never run at all: on no card, and in no virtual machine (the model is of the RTL8852CE).** Its code builds and passes the
host tests, where Realtek's own code for the chip and the real firmware file meet a made-up card (`test/rtw89`). Three things are different in
our part: this chip does not make the CCMP header of an encrypted frame, so the driver puts it in; its firmware does not count the access point's
beacons, so the driver does; and it knows one channel for the whole card instead of channel contexts.

Limits, besides those above for all cards:

- One Realtek card at a time. 2.4 GHz with 20 MHz only.
- When the access point moves to another channel, the driver leaves and joins it again there: some seconds without a network.
- Power saving is off.

## Atheros AR9485 and its relatives

A backend for the Wi-Fi 4 cards of older laptops, `../AnathemaWiFi/src/ath9k`: AR9380, AR9485, AR9580, AR9462, QCA9565 and AR1111 (PCI
168c:0030, 0032, 0033, 0034, 0036, 0037). Below it is Atheros's own hardware layer as FreeBSD carries it (ISC), above it the station the
Realtek backend uses. No firmware and no switch: both builds always have it. Tests, without a card or macOS: `test/ath9k/run.sh`, and
`test/ath9k/mutants.sh`, which takes out one rule of the driver at a time and expects the tests to notice.

**Never ran on a card. Tested only against a made-up card in a host program**: attach, scan, join, encrypted frames both ways,
aggregates with losses, new keys, lost reports and interrupts, a transmitter that stands still, a card pulled out. In macOS 27.3 it was only
seen to load (AnathemaWiFi) and to refuse a device of QEMU's that is no Wi-Fi card (test build that took it for one). That proves the driver's
own logic and that it keeps to the rules we know, not that a radio is heard. The older cards of the same maker (AR9285, AR9287 and earlier) are other
chips and not covered.

**Radio rules.** The card's own calibration memory names its region and its highest power, and both are kept. Channels 12, 13 and all of 5 GHz
only where an access point is heard. A region code the hardware layer doesn't know gets a worldwide one (WORA_WORLD). A card whose calibration can't be
read is refused: without it address and power would be guesses.

Limits, besides those above for all cards:

- One Atheros card at a time. WPA2 with CCMP only.
- The antenna isn't shared with Bluetooth: on the combined cards (AR9462, QCA9565) Wi-Fi may suffer while Bluetooth is busy.
- Power saving is off. Neighbours with 802.11b only aren't protected by CTS.

## Realtek RTL8821CE, 8822BE, 8822CE, 8723DE and 8723BE

`../AnathemaWiFi/src/rtw88` is for Realtek's Wi-Fi 5 cards (PCI 10ec:b821, c821, b822, c822, c82f, and d723 and b723 with Wi-Fi 4). The chip code is
Realtek's rtw88 from Linux 7.3.8, only files under "GPL-2.0 OR BSD-3-Clause", taken under BSD-3-Clause (`linux/LICENSE.BSD-3-Clause`). The
station code and the IOKit side are the RTL8852CE's, compiled a second time under other names (`rtw88_names.h`).
`RTW88_FW_DIR=dir` with linux-firmware's `rtw88/rtw8821c_fw.bin`, `rtw8822b_fw.bin`, `rtw8822c_fw.bin`, `rtw8723d_fw.bin`, and its `rtlwifi/rtl8723befw_36.bin`, builds it in.

The RTL8723BE is one step older than the others. Linux has its chip in rtw88 since October 2026 (commit a79543c10b20), but only on SDIO. What is
different on PCI Express, rings with owner bits instead of indexes above all, is ours (`rtw88_linked.h`), with registers and layouts from
FreeBSD's rtwn(4) (BSD-2-Clause). Bluetooth on the same card shares its antenna; that has been tried nowhere. **Simulated only: no real card.**

**WPA3.** All five chips encrypt data in the card and nothing else: management frames are sealed, opened and checked by the driver, for groups
too (BIP). GCMP and 256-bit ciphers are not offered. `test/rtw88/wpa3.sh` runs WPA3, the way back to WPA2, new keys, forged and repeated
frames and a card pulled out on each chip; `test/rtw88/mutants_wpa3.sh` checks that these tests notice mistakes.

**State: simulated only, nobody has run it on a real card.** In macOS on simulated cards: RTL8822CE and RTL8821CE with WPA2, WPA3 and protected
WPA2, RTL8723BE with WPA2 (its simulated network has no WPA3). RTL8822BE and RTL8723DE only in the host tests (`test/rtw88/run.sh`).

## Qualcomm QCA6174, QCA6164 and QCA9377

A backend for the Wi-Fi 5 cards of many laptops from 2015 to 2020, `../AnathemaWiFi/src/ath10k` (PCI 168c:003e, 0041, 0042). The driver is
ath10k as FreeBSD carries it (ISC, `athk/`; our changes there are marked `ANX`), the station above it the one the Realtek backend uses.
It is always built in; its firmware and board data come from the disk, from linux-firmware's `ath10k/QCA6174` and `ath10k/QCA9377`, unchanged.
Tests, without macOS: `test/ath10k/run.sh` with `ATH10K_FW=dir`, and `test/ath10k/mutants.sh`.

**Never ran on a card, and not in macOS yet. Tested only against a made-up card in a host program**: start with the real firmware files, scan,
join, encrypted frames both ways, new keys in the middle of transfers, lost reports, interrupts and answers, firmware that crashes or stands
still, an access point that vanishes. That proves the driver's own logic, not that a radio is heard.

- Board data are chosen by the card's subsystem, and by the name some laptops give in their SMBIOS. If the exact one isn't in the file, the log
  says which was looked for, and the general one is used: reach and transmit power may then be worse.
- WPA2 with CCMP only. Power saving is off. Bluetooth on the same card isn't this driver's business.

## Intel Wireless-N 105, 2230 and Advanced-N 6235

A backend for Intel's Wi-Fi 4 cards of 2011 and 2012, `../AnathemaWiFi/src/dvm` (PCI 8086:0894, 0895, 0887, 0888, 088e, 088f). The hardware layer comes from
OpenBSD's iwn(4) (ISC), the station above it is the one the Realtek backend uses. The newer Intel cards have another backend (`src/iwl`). It is always built in; the
firmware comes from the disk, from linux-firmware's `intel/iwlwifi`, unchanged. Tests, without a card or macOS: `test/dvm/run.sh`, and `test/dvm/mutants.sh`.

**Never ran on a card, and not in macOS yet. Tested only against a made-up card in a host program**: start, scan, join, encrypted frames both ways, aggregates with
losses, new keys, lost reports and interrupts, a transmitter that stands still, firmware that stops, a card that is too hot, the radio switch, a card pulled out.
That proves the driver's own logic and that it keeps to the rules we know, not that a radio is heard.

- WPA2 with CCMP only. WPA3 asks for protected management frames, and Intel's three firmware files don't offer them (the flag for it isn't set in any).
- 105 and 2230: 2.4 GHz, one stream. 6235: 2.4 and 5 GHz, two streams. The card's own memory names the channels and the highest power; both are kept.
- After a fault the connection is made anew: some seconds without a network. After more than five in a row the card is left alone for a while.
- On the 2230 and the 6235 the firmware shares the antenna with Bluetooth; that was never tried. Power saving is off.

## How it was written: clean room

The native driver has to subclass and call Apple's private IO80211Family, IOSkywalkFamily and corecapture
classes, which have no public headers. It was written by clean-room reverse engineering, by three separate teams:

1. A **dirty team** studied Apple's shipped 27.3 x86_64 kexts and daemons (in the KDK and the Rosetta shared
   cache). It wrote a specification in its own words: class and symbol names, the order and meaning of virtual
   methods, request and event numbers, structure field tables, call sequences. It wrote no driver code.
2. A **clean team** that never saw Apple's binaries, any decompiled output or any reconstructed Apple header wrote
   this driver from that specification, the public SDK/KDK headers, and Apple's published open source. Its
   questions went to the dirty team in writing and came back as specification text.
3. An **Intel team**, under the same rule, ported the chip code from Linux iwlwifi (dual-licensed files only,
   used under BSD-3-Clause) and OpenBSD (ISC), never from Apple material.

**What is in this repository, and what is not.** It contains no Apple code, no Apple headers (public or private),
no decompiled or disassembled code, and no Apple binaries. The only part that comes from studying Apple's binaries
is `abi/`: tables of facts needed to interoperate. For each class there is one row per vtable slot, in slot
order, with the slot offset, the class that declares it, the method's exported (mangled) symbol name and its
demangled signature. For the two classes we subclass, short notes in the dirty team's own words say whether a
subclass must override the slot and which request numbers it serves. The header line of each table names the
Apple kext and its build UUID the table describes. Our C++ declarations (`build/gen/anx_abi_gen.h`) are generated from
those tables by `tools/gen_abi.py`. Everything else (`include/`, `src/`, `tools/`) is our own code, BSD-3-Clause.
The dirty team's prose specification, its notes and everything it worked from stay private. Comments in the code
that cite "the spec" (chapters 01-08) or a question number (Q1-Q15) refer to that private text and question log.
