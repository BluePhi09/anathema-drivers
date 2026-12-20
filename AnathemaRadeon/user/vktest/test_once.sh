#!/bin/sh
# host test of vktest-once.sh with a stand-in vktest
set -e
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir "$t/bin"
printf '#!/bin/sh\necho "stub $2"\n[ "$2" != "$FAIL_AT" ] || exit 1\n[ "$2" != "$HANG_AT" ] || exec sleep 30\n' > "$t/bin/vktest"
chmod +x "$t/bin/vktest"
run() { rm -f "$t/vktest-ran-7" "$t/log"; ANVK_DIR=$t ANVK_LOG=$t/log ANVK_SETTLE=0 ANVK_LIMIT=2 ANVK_BOOTARGS="-v radeon=sdma radeonapps=1" sh "$here/vktest-once.sh"; }
run; grep -q "all steps passed" "$t/log"; [ "$(grep -c ': exit 0' "$t/log")" = 5 ]
# a second boot does nothing
: > "$t/log"; ANVK_DIR=$t ANVK_LOG=$t/log ANVK_SETTLE=0 ANVK_BOOTARGS="radeonapps=1" sh "$here/vktest-once.sh"; [ ! -s "$t/log" ]
# without radeonapps=1 nothing, and no marker
rm "$t/vktest-ran-7"; ANVK_DIR=$t ANVK_LOG=$t/log ANVK_BOOTARGS="radeon=gfx" sh "$here/vktest-once.sh"; [ ! -e "$t/vktest-ran-7" ]
! FAIL_AT=fill run; grep -q "stop-after fill: exit 1" "$t/log"; ! grep -q "stop-after copy" "$t/log"
! HANG_AT=device run; grep -q "no result after 2 s" "$t/log"
echo "vktest-once: ok"
