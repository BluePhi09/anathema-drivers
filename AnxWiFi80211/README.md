# Wi-Fi: AnxWiFi80211 and AnathemaWiFi

Two drivers for Intel Wi-Fi 6 cards on macOS 27.3. They share one chip backend, and a stick carries one of them
(both match the same cards):

| chip | PCI ids (8086:) | firmware |
|------|-----------------|----------|
| AX200 (discrete, M.2 or PCIe) | 2723 | `iwlwifi-cc-a0-77` |
| AX201, AX101, AX203 in 10th-11th generation laptops and Jasper Lake (CNVi: the MAC is in the chipset, the radio a small module) | 02f0 06f0 34f0 3df0 4df0 43f0 a0f0 | by the chipset's MAC step: `iwlwifi-Qu-b0-hr-b0-77`, `iwlwifi-Qu-c0-hr-b0-77` or `iwlwifi-QuZ-a0-hr-b0-77` |

AX201/AX101/AX203 in 12th-generation and later machines (PCI ids 51f0, 54f0, 7a70, 7af0, 7f70 ...) sit behind a newer
MAC with another transport and are not these. The 9560-family radios (JF) behind the same seven ids are not supported.
Which chip, which firmware and what differs for an integrated part is in `../AnathemaWiFi/src/iwl/iwl_devices.c`.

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
one for the chip it finds (about 5.6 MB for all four). They are never committed. They are in linux-firmware
(https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git, or a distribution's `linux-firmware` /
`firmware-iwlwifi` package). The stick build (`70-stick-portable.sh`) downloads the pinned files and Intel's licence
with `tools/m27/drivers/wifi/fetch_firmware.py` (hashes checked) and puts the licence next to the stick. A kext built
directly with `build.sh` embeds those it finds in `IWL_FW_DIR` (default `/usr/lib/firmware`; `.ucode` or
`.ucode.zst`; the names: `../AnathemaWiFi/src/iwl/fw_blob.py --names`). `IWL_FW=path` embeds that one file only, in
either build. Intel's firmware licence (`LICENCE.iwlwifi_firmware` in linux-firmware) allows redistribution in binary
form; a built kext or stick that is handed out contains the firmware, so it must carry that licence.

**The system disk needs** (separate pull requests): the m27aot fix that makes `_os_feature_enabled_impl` return a
bool (without it airportd keeps Wi-Fi off), and the sandbox stand-in with per-process state (without it wifip2pd
exits at start and airportd hangs waiting for it).

Boot-args: `anx80211_backend=mock` runs the native front end on a fake chip (no card needed); `anxwifi_mac=random`
gives AnathemaWiFi a random station address.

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

Tested **only in QEMU, on emulated cards** (our own QEMU device model, not part of this repository and not in
upstream QEMU). **No real card has run either driver yet.**

The first two entries are the AX200; the last is the integrated parts.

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

Known limits:

- The 22000 family with the HR radio only (the table at the top). AX210/AX211 and the AX201/AX203/AX101 of 12th
  generation machines need the newer transport; 7000/8000/9000 cards the older one.
- Legacy rates only (11a/b/g, at most 54 Mb/s): the association carries no HT/VHT/HE capabilities.
- WPA2-PSK (CCMP) and open only: no WPA3/SAE, 802.1X, TKIP or PMF. No power save, no background scanning, roaming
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
