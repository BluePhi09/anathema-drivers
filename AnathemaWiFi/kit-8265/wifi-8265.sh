#!/bin/sh
# Tries the Intel 8265/8260 Wi-Fi driver on a macOS that was started from a USB drive:
#   sudo sh wifi-8265.sh go      the next start, and only that one, has the driver
#   sudo sh wifi-8265.sh test    in that start: finds networks, joins one, writes wifi-result.txt next to this script (about 2 minutes)
#   sudo sh wifi-8265.sh soft    once more, for one start, with broadcasts decrypted by the driver instead of the card
# It writes to the USB drive that macOS runs from and to this folder, to no other drive. The report has no network name, no
# password and no address in it. The network's password goes to the driver only and is gone with the next start.
set -u
here=$(cd "$(dirname "$0")" && pwd); say() { echo "wifi-8265: $*"; }; die() { say "$*"; exit 1; }
[ "$(id -u)" = 0 ] || die "start it with sudo"
m=; w=/private/tmp; [ -d $w ] || w=/tmp       # the second: only for the test on Linux
w=$(mktemp -d $w/anathema-wifi.XXXXXX) || exit 1
closeesp() { [ -z "$m" ] || { sync; umount "$m" 2>/dev/null || diskutil unmount force "$m" >/dev/null; m=; }; }
trap 'closeesp; rmdir "$w/boot" "$w" 2>/dev/null; stty echo 2>/dev/null' EXIT
trap 'exit 1' INT TERM
card() { ioreg -r -c IOPCIDevice -d 1 -l -w0 | awk '/\+-o /{v=""} /"vendor-id" = <86800000>/{v=1} /"device-id" = <(fd24|f324|f424)0000>/{d=1; if (v) f=1} /"vendor-id" = <86800000>/{if (d) f=1} /\+-o /{d=""} END{exit !f}'; }
# the drive macOS runs from, which has to be on USB, and the boot partition on that very drive
drive() {
    s=$(diskutil info / | awk '/APFS Physical Store/ {print $NF; exit}')
    [ -n "$s" ] || die "can't tell which drive macOS runs from; nothing was changed"
    d=${s%s*}
    diskutil info "$d" | grep -Eq 'Protocol: +USB' || die "macOS runs from a drive inside this PC, not from a USB drive. This kit is for a USB drive only; nothing was changed"
    esp=$(diskutil list "$d" | awk '$2 == "EFI" {print $NF; exit}')
    [ -n "$esp" ] || die "no boot partition on the USB drive; nothing was changed"
}
# volumes inside this PC that macOS opened by itself and can write to (exFAT, FAT, HFS+, APFS; Windows' NTFS is only read). It does
# so at every start, before anything of ours runs: closing them now is good, but the next start would open them again
inner() {
    n=0
    for v in $(mount | awk '$1 ~ /^\/dev\/disk[0-9]+s/ && !/read-only/ {print $1}'); do
        v=${v#/dev/}; k=${v#disk}; k=disk${k%%s*}
        diskutil info "$k" | grep -Eq 'Protocol: +USB' && continue
        n=$((n + 1)); diskutil unmount "$v" >/dev/null 2>&1 || true
    done
    [ $n = 0 ] || die "macOS opened $n partition(s) on the drive inside this PC that it can write to (exFAT, FAT32 or a Mac format). They are closed again. Please stop here and tell us: every start from the USB drive would open them again. The test isn't set up"
}
openesp() {
    diskutil unmount "$esp" >/dev/null 2>&1; mkdir -p "$w/boot"
    mount -t msdos "/dev/$esp" "$w/boot" || die "the USB drive's boot partition can't be opened; nothing was changed"
    m=$w/boot; a=$m/anathema
    [ -f "$a/xkc.bin" ] && [ -f "$a/xargs.txt" ] || die "Anathema's boot files aren't on the USB drive's boot partition; nothing was changed"
}
# the usual boot arguments and ours, for one start
args() {
    { tr -d '\r\n' <"$a/xargs.txt"; printf ' %s\n' "$1"; } >"$a/xargs-try.new" && grep -q "$1" "$a/xargs-try.new" && mv -f "$a/xargs-try.new" "$a/xargs-try.txt" ||
        { rm -f "$a/xargs-try.new" "$a/xargs-try.txt" "$a/xkc-try.bin"; die "the boot partition can't be written to; the next start is the usual one"; }
}
case ${1:-} in
go)
    [ "$(sw_vers -buildVersion)" = 26C62 ] || die "this kit is for macOS 27.3 (26C62); nothing was changed"
    card || die "no Intel 8265 or 8260 card found in this PC; nothing was changed"
    drive; inner
    say "making the driver set. This takes 2 to 10 minutes and shows nothing meanwhile"
    sh "$here/try-driver.sh" || exit 1
    openesp
    [ -s "$a/xkc-try.bin" ] || die "the driver set isn't on this USB drive's boot partition; is another drive with Anathema connected?"
    args "anxwifi_8000=1"; closeesp
    echo; say "READY. Restart now and start from the same USB drive. Then: sudo sh \"$here/wifi-8265.sh\" test" ;;
soft)
    drive; inner; openesp
    [ -s "$a/xkc-tried.bin" ] || [ -s "$a/xkc-try.bin" ] || die "do 'go' and one start with it first; nothing was changed"
    [ -s "$a/xkc-try.bin" ] || mv -f "$a/xkc-tried.bin" "$a/xkc-try.bin" || die "the boot partition can't be written to; nothing was changed"
    args "anxwifi_8000=1 anxwifi_swgroup=1"; closeesp
    echo; say "READY. Restart now and start from the same USB drive. Then: sudo sh \"$here/wifi-8265.sh\" test" ;;
test)
    r=$here/wifi-result.txt; [ ! -f "$r" ] || r=$here/wifi-result-$(date +%H%M%S).txt
    net= ip=no up=no lost="not tried" out="not tried" seen=0
    if ! sysctl -n net.anxwifi.status >/dev/null 2>&1; then
        say "the driver isn't running in this start"
    else
        i=0; while [ $i -lt 3 ] && [ "$seen" = 0 ]; do
            sysctl -w net.anxwifi.scan=1 >/dev/null 2>&1; sleep 8; i=$((i + 1))
            seen=$(sysctl -n net.anxwifi.scan 2>/dev/null | grep -cE '^([0-9a-f]{2}:){5}[0-9a-f]{2} ')
        done
        say "$seen networks found"
        printf 'Name of your Wi-Fi network (WPA2; exactly as written, it is not kept): '; IFS= read -r ssid
        printf 'Its password (not shown, not kept): '; stty -echo; IFS= read -r psk; stty echo; echo
        [ -n "$psk" ] || psk=-
        sysctl -w "net.anxwifi.psk=$psk" >/dev/null 2>&1; sysctl -w "net.anxwifi.ssid=$ssid" >/dev/null 2>&1; psk=; ssid=
        say "joining, one moment"
        i=0; while [ $i -lt 30 ]; do sysctl -n net.anxwifi.status | grep -q '^state up' && { up=yes; break; }; sleep 1; i=$((i + 1)); done
        net=$(ioreg -r -c AnathemaWiFi -l -w0 | sed -n 's/.*"BSD Name" = "\(en[0-9]*\)".*/\1/p' | head -1)
        if [ $up = yes ] && [ -n "$net" ]; then
            i=0; while [ $i -lt 25 ]; do ipconfig getifaddr "$net" >/dev/null 2>&1 && { ip=yes; break; }; [ $i != 12 ] || ipconfig set "$net" DHCP; sleep 1; i=$((i + 1)); done
            # one broadcast a second: the access point sends each one back under the group key, which answers who decrypts them
            b=$(ifconfig "$net" | awk '/broadcast/ {print $NF; exit}'); [ -z "$b" ] || ping -c 5 -t 6 "$b" >/dev/null 2>&1
            g=$(ipconfig getoption "$net" router 2>/dev/null)
            [ -z "$g" ] || lost=$(ping -b "$net" -c 20 -i 0.2 -t 10 "$g" 2>/dev/null | sed -n 's/.* \([0-9.]*% packet loss\).*/\1/p')
            [ $ip = no ] || out=$(ping -b "$net" -c 5 -t 8 1.1.1.1 2>/dev/null | sed -n 's/.* \([0-9.]*% packet loss\).*/\1/p')
            say "waiting for the driver's count (up to 40 seconds)"
            i=0; while [ $i -lt 40 ]; do dmesg | grep -q 'broadcasts under WPA2 in the first 30 s' && break; sleep 1; i=$((i + 1)); done
        fi
    fi
    log=$(dmesg | grep 'AnathemaWiFi: broadcasts under WPA2')
    case $log in
    *"decrypted by the card (status"*) who="the card decrypts them" ;;
    *"decrypted by the driver (status"*) who="the driver decrypts them (soft)" ;;
    *"left one encrypted"*) who="the card leaves them encrypted" ;;
    *) who="none arrived" ;;
    esac
    { echo "Intel 8265/8260 test"; date -u '+%Y-%m-%d %H:%M UTC'
      echo "networks found: $seen"; echo "joined: $up"; echo "got an address: $ip"; echo "BROADCASTS: $who"
      echo "router: ${lost:-no answer}"; echo "internet: ${out:-no answer}"
      sysctl -n net.anxwifi.status 2>/dev/null | sed -n -e 's/^\(state [a-z]*\).*/\1/p' -e 's/.*\(channel [0-9]*, rssi -*[0-9]* dBm\).*/\1/p' -e '/^tx /p' -e 's/^\(join attempts .*\), mac .*/\1/p'
      sysctl -n kern.bootargs | grep -oE 'anxwifi_(8000|swgroup)=[0-9]+'; echo; } >"$r"
    sh "$here/wifi-report.sh" "$w/more" >/dev/null 2>&1; cat "$w/more" >>"$r" 2>/dev/null; rm -f "$w/more"; sync
    echo; sed -n '3,8p' "$r"; echo; say "wrote $(basename "$r"). Please send us that file"
    [ "$who" != "the card leaves them encrypted" ] || say "One more try would help: sudo sh \"$here/wifi-8265.sh\" soft" ;;
*) die "use: sudo sh wifi-8265.sh go|test|soft" ;;
esac
