#!/bin/sh
# host test of ../kit-8265/wifi-8265.sh: every system command is a stand-in, the boot partition is a folder
cd "$(dirname "$0")" || exit 1; t=$(mktemp -d); trap 'rm -rf "$t"' EXIT; f=0; T=$t; export T
mkdir -p "$t/bin" "$t/kit" "$t/esp/anathema"; cp ../kit-8265/wifi-8265.sh ../../wifi-report.sh "$t/kit/"
stub() { { echo '#!/bin/sh'; cat; } >"$t/bin/$1"; chmod +x "$t/bin/$1"; }
stub id <<'X'
echo 0
X
stub sw_vers <<'X'
echo "$BUILD"
X
stub diskutil <<'X'
echo "diskutil $*" >>$T/did
case "$1 $2" in "info disk5") echo "   Protocol:                  $BUS";; "info disk0") echo "   Protocol:                  PCI-Express";; "info /") echo "   APFS Physical Store:       disk4s2";; "info disk4") echo "   Protocol:                  $BUS";; "list disk4") printf '   0: GUID_partition_scheme *64.0 GB disk4\n   1: EFI ESP 209.7 MB disk4s1\n   2: Apple_APFS Container disk5 63.8 GB disk4s2\n';; esac
X
stub mount <<'X'
[ $# -gt 0 ] || { printf '/dev/disk5s1 on / (apfs, local, journaled)\n/dev/disk0s3 on /Volumes/Windows (ntfs, local, read-only, noowners)\ndevfs on /dev (devfs, local)\n'; [ -z "$INNER" ] || echo "/dev/disk0s5 on /Volumes/Daten 1 (exfat, local, nodev, nosuid)"; exit; }
echo "mount $*" >>$T/did; [ "$3" = /dev/disk4s1 ] && rmdir "$4" && ln -s $T/esp "$4"
X
stub umount <<'X'
rm "$1" && mkdir "$1"
X
stub ioreg <<'X'
case "$*" in *IOPCIDevice*) printf '+-o other\n  "device-id" = <%s>\n  "vendor-id" = <ec100000>\n+-o wifi\n  "device-id" = <%s>\n  "vendor-id" = <86800000>\n' fd240000 "$CARD";; *AnathemaWiFi*) echo '  "BSD Name" = "en3"';; esac
X
stub sysctl <<'X'
case "$*" in
*kern.bootargs*) echo "cpus=1 anxwifi_8000=1";;
"-n net.anxwifi.status") [ "$DRIVER" = yes ] || exit 1; printf 'state %s, target "Heim Netz" (WPA2)\nbssid 02:aa:bb:cc:dd:06, ssid "Heim Netz", channel 6, rssi -45 dBm, aid 1\ntx 1 packets 2 bytes 0 errors, rx 3 packets 4 bytes 0 errors 0 dropped, beacons 5\njoin attempts 1, scans 2, tx ring full 0 (restarted 0), mac 02:11:22:33:44:55, firmware 36\n' "$LINK";;
"-n net.anxwifi.scan") printf 'bssid              ch rssi security    age  ssid\n02:aa:bb:cc:dd:06   6  -45 WPA2-PSK     3s  Heim Netz\n02:aa:bb:cc:dd:24  36  -60 WPA2-PSK     3s  Nachbar';;
"-w net.anxwifi"*) printf '%s\n' "$2" >>$T/set;; esac
X
stub ipconfig <<'X'
case "$1" in getifaddr) echo 192.168.7.20;; getoption) echo 192.168.7.1;; esac
X
stub ifconfig <<'X'
echo "	inet 192.168.7.20 netmask 0xffffff00 broadcast 192.168.7.255"
X
stub ping <<'X'
echo "20 packets transmitted, 20 packets received, 0.0% packet loss"
X
stub dmesg <<'X'
printf '%b' "$LOG"
X
for c in sleep stty sync system_profiler; do stub $c </dev/null; done
printf 'cpus=1 debug=0x100\r\n' >"$t/esp/anathema/xargs.txt"; echo old >"$t/esp/anathema/xkc.bin"
printf '#!/bin/sh\necho new >"$T/esp/anathema/xkc-try.bin"\n' >"$t/kit/try-driver.sh"
run() { PATH="$t/bin:$PATH" ${SHELL_UNDER_TEST:-sh} "$t/kit/wifi-8265.sh" "$@" >"$t/out" 2>&1; }
ok() { if "$@"; then echo "ok   $what"; else echo "FAIL $what"; cat "$t/out"; f=1; fi; }
says() { grep -qF -- "$1" "$t/out"; }; untouched() { [ "$(ls "$t/esp/anathema" | tr '\n' ' ')" = "xargs.txt xkc.bin " ]; }
export BUILD=26C62 BUS=PCI-Express CARD=fd240000 DRIVER=yes LINK=up LOG= INNER=
what="a drive inside the PC is refused"; run go; ok says "nothing was changed"; what="and not touched"; ok untouched
what="nor by soft"; run soft; ok untouched
BUS=USB CARD=26270000; what="another card is refused"; run go; ok says "no Intel 8265"; what="nothing written"; ok untouched
CARD=fd240000 BUILD=26C60; what="another macOS is refused"; run go; ok says "nothing was changed"
BUILD=26C62; what="soft before go"; run soft; ok says "do 'go'"; what="nothing written"; ok untouched
INNER=1; what="a writable partition inside the PC"; run go; ok says "Please stop here"; what="nothing written"; ok untouched; what="closed again, and only that one"; ok [ "$(grep -c 'unmount disk0' "$t/did")" = 1 ]; ok grep -qx 'diskutil unmount disk0s5' "$t/did"; INNER=
what="go"; run go; ok says READY; what="the arguments for one start"; ok [ "$(cat "$t/esp/anathema/xargs-try.txt")" = "cpus=1 debug=0x100 anxwifi_8000=1" ]
what="the usual ones stay"; ok [ "$(tr -d '\r' <"$t/esp/anathema/xargs.txt")" = "cpus=1 debug=0x100" ]; what="the usual drivers stay"; ok [ "$(cat "$t/esp/anathema/xkc.bin")" = old ]
mv "$t/esp/anathema/xkc-try.bin" "$t/esp/anathema/xkc-tried.bin"; mv "$t/esp/anathema/xargs-try.txt" "$t/esp/anathema/xargs-tried.txt"        # what the loader does
what="soft"; run soft; ok says READY; what="its arguments"; ok grep -q "anxwifi_8000=1 anxwifi_swgroup=1" "$t/esp/anathema/xargs-try.txt"; what="its drivers"; ok [ "$(cat "$t/esp/anathema/xkc-try.bin")" = new ]
what="only that boot partition was mounted"; ok [ "$(grep '^mount' "$t/did" | sort -u | grep -vc '/dev/disk4s1')" = 0 ]
L='[1.0]: AnathemaWiFi: broadcasts under WPA2'; S='in the first 30 s: 1 decrypted by the card, 0 left encrypted, 0 decrypted by the driver, 0 unreadable\n'
try() { rm -f "$t/kit"/wifi-result* "$t/set"; printf 'Heim Netz\nge heim"$x\n' | run test; }
what="the card decrypts"; LOG="$L: decrypted by the card (status 0x00000a43)\n$L $S"; try; ok grep -q "BROADCASTS: the card decrypts them" "$t/kit/wifi-result.txt"
what="name and password reach the driver as typed"; ok grep -qxF 'net.anxwifi.psk=ge heim"$x' "$t/set"; ok grep -qxF 'net.anxwifi.ssid=Heim Netz' "$t/set"
what="no name, address or password in the report"; ok [ "$(grep -ciE 'heim|nachbar|192\.168|([0-9a-f]{2}:){2}' "$t/kit/wifi-result.txt")" = 0 ]
what="joined, address, router"; ok [ "$(grep -cxE 'joined: yes|got an address: yes|router: 0.0% packet loss|networks found: 2' "$t/kit/wifi-result.txt")" = 4 ]
what="the card doesn't"; LOG="$L: the card left one encrypted (status 0x00000203); anxwifi_swgroup=1 has the driver read them\n$L $S"; try; ok grep -q "the card leaves them encrypted" "$t/kit/wifi-result.txt"; what="then soft is offered"; ok says "soft"
what="silence"; LOG="$L $S"; try; ok grep -q "BROADCASTS: none arrived" "$t/kit/wifi-result.txt"
what="no driver"; DRIVER=no LOG=; try; ok grep -q "joined: no" "$t/kit/wifi-result.txt"
[ $f = 0 ] && echo "test_kit: ok"; exit $f
