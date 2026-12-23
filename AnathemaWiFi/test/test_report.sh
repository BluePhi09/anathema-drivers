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
[ $f = 0 ] && echo "all passed" || cat "$o"; exit $f
