#!/bin/sh
# host test of ../../wifi-report.sh: the facts are in the report, no name and no address is (names made up to look like other lines)
cd "$(dirname "$0")"; o=$(mktemp); trap 'rm -f "$o"' EXIT; f=0
WIFI_REPORT_TEST=report sh ../../wifi-report.sh "$o" >/dev/null || f=1
has() { grep -qF -- "$1" "$o" && echo "ok   $1" || { echo "FAIL missing: $1"; f=1; }; }
has '14c3:0616 rev 00 subsystem 14c3:e616'; has 'card started: MT7922 ready (chip 0x7922 rev 0x10)'; has 'firmware ____010000-20260224110949 (patch 8a108a10) running'
has 'card found: MediaTek 14c3:0616, BAR0 1024 KiB, interrupt MSI'; has 'antennas: 2 streams, paths 0x3, widest channel 80'; has 'networks found: 16 in the last (4 on 5 GHz, strongest -22 dBm)'; has 'firmware ALIVE'; has 'LAR: regulatory domain "US"'; has 'power on: -5'; has 'joins tried: 2, worked: 2'; has 'joined, channel 44'; has 'access point, reason 8'; has '3 times: join failed: the network was not found'; has 'joined, channel 36'
has 'join failed: the network was not found'; has 'access point, reason 7'; has 'firmware command 0x20003 (seq 4) timed out'; has 'Transmit Rate: 54'
has 'Channel: 36 (5GHz, 20MHz)'; has 'other networks macOS lists: 2'
if grep -niE 'Familie|Beispiel|Geheim|Nachbar|([0-9a-f]{2}:){2}[0-9a-f]{2}' "$o"; then echo "FAIL a name or an address is in the report"; f=1; else echo "ok   no name, no address"; fi
[ "$(grep -c 'card started' "$o")" = 1 ] && echo "ok   a network's name cannot pose as a line" || { echo "FAIL posed"; f=1; }
# Intel's lines, from a real AX201 (addresses and the password-like name made up)
WIFI_REPORT_TEST=report-intel sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '8086:06f0 rev 00 subsystem 1a56:1652'; has 'card found: Killer Wi-Fi 6 AX1650i (8086:06f0/1652, integrated CNVi) hw_rev 0x00000351 rf_id 0x0010a100, BAR0 16 KiB, interrupt MSI-X'
has 'firmware iwlwifi-QuZ-a0-hr-b0-77.ucode: release/core74::3cda2a2c'; has 'NVM version 0x1227, SKU 0x1f, tx/rx antennas 0x3/0x3, 51 channels, LAR on'; has 'joins tried: 1, worked: 1'; has 'joined, channel 40'
has '4-way handshake: MIC check failed (wrong password?)'; has 'so far 74276 frames received, 1298 not taken: 1290 sent twice, 8 replayed, 0 unencrypted, 0 in pieces'; has 'driver lines: 21, of them not shown: 3'
if grep -niE 'Geheim|Nachbar|([0-9a-f]{2}:){2}[0-9a-f]{2}' "$o"; then echo "FAIL a name or an address is in the report"; f=1; else echo "ok   no name, no address"; fi
# Realtek's, from the model of the card (names made up)
WIFI_REPORT_TEST=report-realtek sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '10ec:c852 rev 01 subsystem 1a3b:5600'; has 'realtek: Firmware version 0.27.138.1'; has 'card started, firmware 0.27.138.1'; has 'networks found: 14 in the last (9 on 5 GHz, strongest -41 dBm)'
has 'joins tried: 1, worked: 1'; has 'joined, channel 11'; has 'after 30 s: channel 36, 80 MHz wide'; has 'realtek: something about (address) here'
if grep -niE 'Geheim|Nachbar|([0-9a-f]{2}:){2}[0-9a-f]{2}' "$o"; then echo "FAIL a name or an address is in the report"; f=1; else echo "ok   no name, no address"; fi
# the sister card names another firmware file
WIFI_REPORT_TEST=report-realtek-ae sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '10ec:8852 rev 01'; has 'card started, firmware 0.13.36.2'
# Realtek's Wi-Fi 5 cards and Atheros's: the same code under other names
WIFI_REPORT_TEST=report-realtek-wifi5 sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '10ec:c821 rev 01'; has 'realtek: Firmware version 24.11.0'; has 'card started, firmware 24.11.0, 712 ms'; has 'networks found: 4 in the last'
has 'realtek: calibration: the oscillator finished, 12 ms'; has 'realtek: calibration: the firmware did not answer, going on without, 50 ms'; has 'it asks for WPA3'; has '100 not taken: 99 sent twice'
has 'realtek: something about (address) here'; has 'atheros: no answer from the chip'
if grep -niE 'Geheim|Nachbar|([0-9a-f]{2}:){2}[0-9a-f]{2}' "$o"; then echo "FAIL a name or an address is in the report"; f=1; else echo "ok   no name, no address"; fi
# Qualcomm's: the same again
WIFI_REPORT_TEST=report-qualcomm sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '168c:003e rev 32'; has 'card started, firmware WLAN.RM.4.4.1-00309-, 773 ms'; has 'networks found: 4 in the last'; has 'the card did not start (-110)'
has 'qualcomm: error: firmware crashed!'; has 'qualcomm: warning: removing stale peer (address) from vdev_id 0'
if grep -niE 'Geheim|Nachbar|([0-9a-f]{2}:){2}[0-9a-f]{2}' "$o"; then echo "FAIL a name or an address is in the report"; f=1; else echo "ok   no name, no address"; fi
# Intel's cards of 2011 and 2012: the same again
WIFI_REPORT_TEST=report-dvm sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '8086:0887 rev c4'; has 'card started, firmware iwlwifi-2030-6.ucode, 412 ms'; has 'networks found: 4 in the last'; has 'the card did not start (-110)'
has 'intel: card 0887, type 12, antennas 1/1, ROM ETSI, (address)'; has 'intel:  error type      = "NMI_INTERRUPT_WDG" (0x00000004)'
if grep -niE 'Geheim|Nachbar|([0-9a-f]{2}:){2}[0-9a-f]{2}' "$o"; then echo "FAIL a name or an address is in the report"; f=1; else echo "ok   no name, no address"; fi
# an 8265 (made up from the host test's log): off, and who decrypts the broadcasts
WIFI_REPORT_TEST=report-8265 sh ../../wifi-report.sh "$o" >/dev/null || f=1
has '8086:24fd: the Intel 8260/8265 driver has never run on a real card: off without boot-arg anxwifi_8000=1'; has 'broadcasts under WPA2: the card left one encrypted (status 0x00000203); anxwifi_swgroup=1 has the driver read them'
has 'broadcasts under WPA2: decrypted by the card (status 0x00000a43)'; has 'group key 1 kept in the driver (ok)'; has 'broadcasts under WPA2: decrypted by the driver (status 0x00000203)'
has "broadcasts under WPA2: the driver couldn't read one (status 0x00000203, 108 bytes, key 1)"; has 'broadcasts under WPA2 in the first 30 s: 0 decrypted by the card, 7 left encrypted, 0 decrypted by the driver, 0 unreadable'
[ $f = 0 ] && echo "all passed" || cat "$o"; exit $f
