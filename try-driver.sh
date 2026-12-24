#!/bin/sh
# Tries another driver set on an installed Anathema, in macOS and without a network:
#   sudo sh try-driver.sh         makes a kernel collection with the drivers in assets/ and puts it next to the boot files.
#                                 The next start uses it once; the start after that is back on the old one, whatever happened.
#   sudo sh try-driver.sh keep    after a start with it that worked: use it from now on (the old one stays as xkc-before.bin)
#   sudo sh try-driver.sh undo    go back to the old one
#   sudo sh try-driver.sh report  writes report.txt next to this script: the wired cards, their driver, address and speed.
#                                 Card addresses (MAC) and IP addresses are cut to their first half, user names taken out.
# Next to this script: anathema-core (x86_64 macOS), assets/ and Apple's Kernel Debug Kit dmg (or that in the folder above),
# or anathema-core and a finished xkc-try.bin from `anathema-core collection` on another computer.
# A driver set or file that doesn't fit the installed system (it lacks kexts that system uses) is refused.
# On the boot partition only anathema/xkc*.bin are touched, never macOS or your files.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
say() { echo "try-driver: $*"; }
[ "$(id -u)" = 0 ] || { say "start it with sudo"; exit 1; }
w=$(mktemp -d /private/tmp/anathema-try.XXXXXX); m=$w/boot; mkdir "$m"; on=
cleanup() {
    [ -z "$on" ] || umount "$m" 2>/dev/null || diskutil unmount force "$m" >/dev/null || return 0
    rmdir "$m" 2>/dev/null || return 0   # still mounted: deleting $w would delete the boot files
    rm -rf "$w"
}
trap cleanup EXIT
a=$m/anathema; why=
closeesp() { umount "$m" 2>/dev/null || diskutil unmount force "$m" >/dev/null || return 1; on=; }
# mounts the boot partition with Anathema's files at $m (-r: to read); every other one is only looked at (it may be Windows')
mountesp() {
    local d found= opt=${1:-}
    for d in $(diskutil list | awk '/ EFI / {print $NF}'); do
        diskutil unmount "$d" >/dev/null 2>&1 || true
        mount -r -t msdos "/dev/$d" "$m" 2>/dev/null || continue
        on=$d
        [ ! -f "$a/xkc.bin" ] || found="$found $d"
        closeesp || { why="the boot partition $d can't be closed"; return 1; }
    done
    set -- $found
    [ $# -gt 0 ] || { why="no boot partition with Anathema's files found"; return 1; }
    [ $# = 1 ] || { why="two drives have Anathema's boot files. Unplug the installer's USB drive (or the other one) and try again"; return 1; }
    mount $opt -t msdos "/dev/$1" "$m" && on=$1 || { why="the boot partition $1 can't be opened"; return 1; }
}
# is the running system the one start with the new collection? (the loader writes boot.log every time and boot-try.log only then)
trial() {
    [ -s "$a/xkc-tried.bin" ] && [ -f "$a/boot-try.log" ] && ! [ "$a/boot.log" -nt "$a/boot-try.log" ] &&
        kmutil showloaded 2>/dev/null | grep -q net.summyt.anathema.rge
}
if [ "${1:-}" = report ]; then
    r=$here/report.txt
    mountesp -r || true
    [ ! -f "$r" ] || r=$here/report-$(date +%H%M%S).txt
    { date -u; sw_vers; uname -v
      echo "== machine: $(diskutil list | grep -c ' EFI ') boot partitions"; sysctl -n machdep.cpu.brand_string kern.boottime
      echo "== cards"; ioreg -r -c IOPCIDevice -l -w0 | grep -E '\+-o |"(IOName|vendor-id|device-id|revision-id|subsystem-vendor-id|subsystem-id|AnathemaRGE chip revision)"' |
          awk '/\+-o / {if (k) printf "%s", b; b = ""; k = 0} {b = b substr($0, 1, 160) "\n"}
               /\+-o ethernet/ || /"vendor-id" = <ec10/ {k = 1} END {if (k) printf "%s", b}'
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
      echo "== our driver"; ioreg -r -c AnathemaRGE -l -w0 | grep -E '\+-o |"(IOModel|IOLinkSpeed|IOLinkStatus|IOActiveMedium|BSD Name|AnathemaRGE state)"' | cut -c1-460
      echo "== Apple's driver"; ioreg -r -c AppleEthernetRL -w0 | head -5 | cut -c1-160
      echo "== loaded"; kmutil showloaded 2>/dev/null | grep -iE 'rge|EthernetRL' | cut -c1-160
      echo "== lines"; dmesg | grep -oE '(\[[ 0-9.]*\]: )?(AnathemaRGE:|rl::).*' | head -60 | cut -c1-160   # lines of others can run into ours
      echo "== interfaces"; ifconfig -a | grep -E '^[a-z]|ether|inet |media|status'
      echo "== counters"; netstat -ib | grep -E 'Name|en[0-9].*Link'
      echo "== internet"; ping -c 5 -t 10 1.1.1.1 | tail -3
      echo "== boot files"
      if [ -n "$on" ]; then
          ls -lT "$a" | awk '/xkc|boot/ {print $5, $6, $7, $8, $9, $NF}'
          if trial; then echo "this start: the new collection"; else
              echo "this start: the usual collection"
              [ ! -f "$a/report.txt" ] || { echo "== the start before this one, as the loader found it in memory"; tail -250 "$a/report.txt" | cut -c1-200; }
          fi
      else echo "$why"; fi
    } 2>&1 | sed -E -e 's/(([0-9a-f]{2}:){3})([0-9a-f]{2}:){2}[0-9a-f]{2}/\1xx:xx:xx/g' \
        -e 's/([0-9]+\.[0-9]+)\.[0-9]+\.[0-9]+/\1.x.x/g' -e 's/[0-9a-f]{1,4}(:[0-9a-f]{0,4}){4,}/(ipv6)/g' -e 's#/Users/[^/ ]+#/Users/xx#g' >"$r"
    sync; say "wrote $r"; exit 0
fi
new=$here/xkc-try.bin
if [ "${1:-try}" = try ] && [ -f "$here/SHA256SUMS" ]; then
    (cd "$here" && shasum -a 256 -c SHA256SUMS >"$w/sums" 2>&1) ||
        { grep -v ': OK$' "$w/sums"; say "a file in this folder is damaged or missing. Copy the folder to the drive again; nothing was changed"; exit 1; }
fi
if [ "${1:-try}" = try ]; then
    [ -f "$here/anathema-core" ] || { say "anathema-core is not next to this script; nothing was changed"; exit 1; }
    if [ ! -s "$new" ]; then
        kdk=
        for f in "$here"/Kernel_Debug_Kit_27.3_build_26C60*.dmg "$here"/../Kernel_Debug_Kit_27.3_build_26C60*.dmg; do [ -f "$f" ] && kdk=$f; done
        [ -n "$kdk" ] || { say "Kernel_Debug_Kit_27.3_build_26C60.dmg is not on the drive; nothing was changed"; exit 1; }
        [ "$(stat -f %z "$kdk")" = 1258773035 ] || { say "$(basename "$kdk") is not complete (it must be 1258773035 bytes). Download it again; nothing was changed"; exit 1; }
        [ "$(df -m "$w" | awk 'NR == 2 {print $4}')" -ge 6000 ] || { say "this needs 6 GB of free space on the macOS drive; nothing was changed"; exit 1; }
    fi
    # before the long wait; the new collection takes over the installed one's list of system programs and has to have its kexts
    mountesp -r && cp "$a/xkc.bin" "$w/installed.bin" && closeesp || { say "${why:-the boot partition is busy}; nothing was changed"; exit 1; }
    cp "$here/anathema-core" "$w/anathema-core" && chmod 755 "$w/anathema-core"
    if [ -s "$new" ]; then set -- --made "$new"; else
        say "making the kernel collection. This takes 2 to 10 minutes and shows nothing meanwhile"
        mkdir -p "$w/cache/kdk"
        ln -s "$kdk" "$w/cache/kdk/26C60.dmg"
        new=$w/xkc-try.bin
        set -- --cache "$w/cache" --assets "$here/assets" --out "$w"
    fi
    "$w/anathema-core" collection --installed-xkc "$w/installed.bin" "$@" >"$w/log" 2>&1 || {
        no=$(sed -n '/"code":"other-system"/s/.*"text":"\([^"]*\)".*/\1/p' "$w/log")
        [ -z "$no" ] || { say "$no. Nothing was changed"; exit 1; }
        tail -15 "$w/log"; say "that did not work; nothing was changed. Please send us the lines above"; exit 1
    }
    set -- try
fi
mountesp || { say "$why; nothing was changed"; exit 1; }
# an update or a new installation since "keep" brought its own collection: the one from before "keep" is too old then
outdated() { [ -f "$a/xkc-before.bin" ] && [ -f "$a/xkc-kept.sum" ] && [ "$(shasum -a 256 <"$a/xkc.bin")" != "$(cat "$a/xkc-kept.sum")" ]; }
same() { [ "$(shasum -a 256 <"$1")" = "$(shasum -a 256 <"$2")" ]; }
case ${1:-try} in
try)
    [ -s "$new" ] || { say "no new collection; nothing was changed"; exit 1; }
    rm -f "$a/xkc-tried.bin" "$a/xkc-try.bin"
    cp "$new" "$a/xkc-try.new" && sync && same "$new" "$a/xkc-try.new" ||
        { rm -f "$a/xkc-try.new"; say "the copy failed (boot partition full?); nothing was changed"; exit 1; }
    mv "$a/xkc-try.new" "$a/xkc-try.bin"
    say "ready. Restart now: that one start uses the new driver, the one after it doesn't." ;;
keep)
    [ -s "$a/xkc-tried.bin" ] || { say "there was no start with a new driver yet; nothing was changed"; exit 1; }
    trial || { say "this start is not with the new driver, so nothing was changed. 'keep' only works in the start where you saw it work"; exit 1; }
    ! outdated || rm -f "$a/xkc-before.bin"
    [ -f "$a/xkc-before.bin" ] || {
        cp "$a/xkc.bin" "$a/xkc-before.new" && sync && same "$a/xkc.bin" "$a/xkc-before.new" ||
            { rm -f "$a/xkc-before.new"; say "the copy failed (boot partition full?); nothing was changed"; exit 1; }
        mv "$a/xkc-before.new" "$a/xkc-before.bin"
    }
    mv -f "$a/xkc-tried.bin" "$a/xkc.bin"
    shasum -a 256 <"$a/xkc.bin" >"$a/xkc-kept.sum"
    say "kept: every start uses the new driver from now on. 'undo' goes back." ;;
undo)
    rm -f "$a/xkc-try.bin" "$a/xkc-tried.bin"
    if outdated; then
        rm -f "$a/xkc-before.bin" "$a/xkc-kept.sum"; sync
        say "an update has replaced the drivers since 'keep', so there is nothing to go back to. The next start uses the update's."; exit 0
    fi
    [ ! -f "$a/xkc-before.bin" ] || mv -f "$a/xkc-before.bin" "$a/xkc.bin"
    rm -f "$a/xkc-kept.sum"
    say "back on the old driver from the next start." ;;
*) say "use: try-driver.sh [keep|undo|report]"; exit 1 ;;
esac
sync
