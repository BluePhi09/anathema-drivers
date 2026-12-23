#!/bin/sh
# Tries another driver set on an installed Anathema, in macOS and without a network:
#   sudo sh try-driver.sh         makes a kernel collection with the drivers in assets/ and puts it next to the boot files.
#                                 The next start uses it once; the start after that is back on the old one, whatever happened.
#   sudo sh try-driver.sh keep    after a start with it that worked: use it from now on (the old one stays as xkc-before.bin)
#   sudo sh try-driver.sh undo    go back to the old one
#   sudo sh try-driver.sh report  writes report.txt next to this script: the wired cards, their driver, address and speed.
#                                 Card addresses (MAC) are cut to their first half.
# Next to this script: anathema-core (x86_64 macOS), assets/ and Apple's Kernel Debug Kit dmg (or that in the folder above),
# or a finished xkc-try.bin from `anathema-core collection` on another computer.
# On the boot partition only anathema/xkc*.bin are touched, never macOS or your files.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
say() { echo "try-driver: $*"; }
[ "$(id -u)" = 0 ] || { say "start it with sudo"; exit 1; }
w=$(mktemp -d /private/tmp/anathema-try.XXXXXX); m=$w/boot; mkdir "$m"; on=
cleanup() {
    [ -z "$on" ] || umount "$m" 2>/dev/null || diskutil unmount force "$m" >/dev/null || return 0
    rm -rf "$w"
}
trap cleanup EXIT
if [ "${1:-}" = report ]; then
    r=$here/report.txt
    [ ! -f "$r" ] || r=$here/report-$(date +%H%M%S).txt
    { date; sw_vers; uname -v
      echo "== files: $(diskutil list | grep -c ' EFI ') boot partitions"; sysctl -n machdep.cpu.brand_string kern.boottime
      echo "== cards"; ioreg -r -c IOPCIDevice -l -w0 | grep -E '\+-o |"(IOName|vendor-id|device-id|revision-id|subsystem-vendor-id|subsystem-id|AnathemaRGE chip revision)"' |
          grep -A7 -E '\+-o (ethernet|pci10ec|pci8086|GBE|GLAN|RTL)' | cut -c1-160
      echo "== chip"
      revs=$(ioreg -r -c IOPCIDevice -l -w0 | sed -n 's/.*"AnathemaRGE chip revision" = \([0-9]*\).*/\1/p' | sort -u)
      [ -n "$revs" ] || echo "no Realtek 2.5 or 5 gigabit card seen by our driver (or this start ran without it)"
      for v in $revs; do
          x=$(printf '0x%08x' "$v")
          case $x in
          0x609*|0x641*|0x681*|0x688*|0x689*|0x649*|0x64a*) echo "revision $x: this chip is handled by our driver (AnathemaRGE)" ;;
          0x708*) echo "revision $x (RTL8125CP): this chip is handled by Apple's driver, as before. The new driver changes nothing on this PC" ;;
          0x7cf*) echo "revision $x: the card did not answer. Please tell us" ;;
          *) echo "revision $x: our driver does not know this chip and leaves it to Apple's. Please tell us" ;;
          esac
      done
      echo "== our driver"; ioreg -r -c AnathemaRGE -l -w0 | grep -E '\+-o |"(IOModel|IOLinkSpeed|IOLinkStatus|IOActiveMedium|BSD Name)"' | cut -c1-160
      echo "== Apple's driver"; ioreg -r -c AppleEthernetRL -w0 | head -5 | cut -c1-160
      echo "== loaded"; kmutil showloaded 2>/dev/null | grep -iE 'rge|EthernetRL' | cut -c1-160
      echo "== lines"; dmesg | grep -E 'AnathemaRGE|rl::' | head -60 | cut -c1-200
      echo "== interfaces"; ifconfig -a | grep -E '^[a-z]|ether|inet |media|status'
      echo "== counters"; netstat -ib | grep -E 'Name|en[0-9].*Link'
      echo "== internet"; ping -c 5 -t 10 1.1.1.1 | tail -3
    } 2>&1 | sed -E 's/(([0-9a-f]{2}:){3})([0-9a-f]{2}:){2}[0-9a-f]{2}/\1xx:xx:xx/g' >"$r"
    say "wrote $r"; exit 0
fi
new=$here/xkc-try.bin
if [ "${1:-try}" = try ] && [ ! -s "$new" ]; then
    kdk=
    for f in "$here"/Kernel_Debug_Kit_27.3_build_26C60*.dmg "$here"/../Kernel_Debug_Kit_27.3_build_26C60*.dmg; do [ -f "$f" ] && kdk=$f; done
    [ -n "$kdk" ] || { say "Kernel_Debug_Kit_27.3_build_26C60.dmg is not on the drive; nothing was changed"; exit 1; }
    say "making the kernel collection, this takes some minutes"
    mkdir -p "$w/cache/kdk"
    ln -s "$kdk" "$w/cache/kdk/26C60.dmg"
    cp "$here/anathema-core" "$w/anathema-core" && chmod 755 "$w/anathema-core"
    "$w/anathema-core" collection --cache "$w/cache" --assets "$here/assets" --out "$w" >"$w/log" 2>&1 ||
        { tail -15 "$w/log"; say "that did not work; nothing was changed. Please send us the lines above"; exit 1; }
    new=$w/xkc-try.bin
fi
for d in $(diskutil list | awk '/ EFI / {print $NF}'); do
    diskutil unmount "$d" >/dev/null 2>&1 || true
    mount -r -t msdos "/dev/$d" "$m" 2>/dev/null || continue   # only looking: it may be Windows'
    on=$d
    [ -f "$m/anathema/xkc.bin" ] && ours=1 || ours=
    umount "$m"; on=
    [ -n "$ours" ] && mount -t msdos "/dev/$d" "$m" && { on=$d; break; }
done
[ -n "$on" ] || { say "no boot partition with Anathema's files found; nothing was changed"; exit 1; }
a=$m/anathema
same() { [ "$(shasum -a 256 <"$1")" = "$(shasum -a 256 <"$2")" ]; }
case ${1:-try} in
try)
    [ -s "$new" ] || { say "no new collection; nothing was changed"; exit 1; }
    rm -f "$a/xkc-tried.bin" "$a/xkc-try.bin"
    cp "$new" "$a/xkc-try.new" && sync && same "$new" "$a/xkc-try.new" ||
        { rm -f "$a/xkc-try.new"; say "the copy failed (boot partition full?); nothing was changed"; exit 1; }
    mv "$a/xkc-try.new" "$a/xkc-try.bin"
    say "ready on $on. Restart now: that one start uses the new driver." ;;
keep)
    [ -s "$a/xkc-tried.bin" ] || { say "there was no start with a new driver yet; nothing was changed"; exit 1; }
    [ -f "$a/xkc-before.bin" ] || cp "$a/xkc.bin" "$a/xkc-before.bin"
    mv -f "$a/xkc-tried.bin" "$a/xkc.bin"
    say "kept: every start uses the new driver from now on. 'undo' goes back." ;;
undo)
    rm -f "$a/xkc-try.bin" "$a/xkc-tried.bin"
    [ ! -f "$a/xkc-before.bin" ] || mv -f "$a/xkc-before.bin" "$a/xkc.bin"
    say "back on the old driver from the next start." ;;
*) say "use: try-driver.sh [keep|undo|report]"; exit 1 ;;
esac
sync
