#!/bin/sh
# Tries a rebuilt kernel collection (xkc-try.bin, from `anathema-core collection`) on an installed Anathema, in macOS:
#   sudo sh try-driver.sh         puts xkc-try.bin, from this script's folder, next to the boot files. The next start uses it
#                                 once; the start after that is back on the old one, whatever happened.
#   sudo sh try-driver.sh keep    after a start with it that worked: use it from now on (the old one stays as xkc-before.bin)
#   sudo sh try-driver.sh undo    go back to the old one
# Only the boot partition's anathema folder is touched, never macOS or your files.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
say() { echo "try-driver: $*"; }
[ "$(id -u)" = 0 ] || { say "start it with sudo"; exit 1; }
m=$(mktemp -d /tmp/anathema-boot.XXXXXX); on=
trap '[ -z "$on" ] || umount "$m" || diskutil unmount force "$m"; rmdir "$m" 2>/dev/null || true' EXIT
for d in $(diskutil list | awk '/ EFI / {print $NF}'); do
    diskutil unmount "$d" >/dev/null 2>&1 || true
    mount -t msdos "/dev/$d" "$m" 2>/dev/null || continue
    on=$d
    [ -f "$m/anathema/xkc.bin" ] && break
    umount "$m"; on=
done
[ -n "$on" ] || { say "no boot partition with Anathema's files found; nothing was changed"; exit 1; }
a=$m/anathema
same() { [ "$(shasum -a 256 <"$1")" = "$(shasum -a 256 <"$2")" ]; }
case ${1:-try} in
try)
    [ -s "$here/xkc-try.bin" ] || { say "no xkc-try.bin next to this script; nothing was changed"; exit 1; }
    rm -f "$a/xkc-tried.bin"
    cp "$here/xkc-try.bin" "$a/xkc-try.new" && sync && same "$here/xkc-try.bin" "$a/xkc-try.new" ||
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
*) say "use: try-driver.sh [keep|undo]"; exit 1 ;;
esac
sync
