#!/bin/bash
# test_buttons.sh: buttons.h on a made-up chip, then with a deliberate mistake each: every one has to be noticed
set -euo pipefail
cd "$(dirname "$0")"
O=${TMPDIR:-/tmp}/anathema-test-buttons; mkdir -p "$O"     # overwritten by each run, nothing to delete
cp test_buttons.cpp "$O/"
go() { ${CXX:-clang++} -std=gnu++17 -Wall -fsanitize=address,undefined -o "$O/t" "$O/test_buttons.cpp" && timeout 60 "$O/t"; }
cp buttons.h "$O/"; go
while IFS= read -r line; do
    FROM="${line%% =>*}" TO="${line#*=>}" python3 -I -c 'import os,sys; s=open("buttons.h").read(); f,t=os.environ["FROM"],os.environ["TO"]; assert f in s, f; open(sys.argv[1],"w").write(s.replace(f,t,1))' "$O/buttons.h"
    if go >/dev/null 2>&1; then echo "NOT NOTICED: $line"; exit 1; fi
done <<'M'
            clear(h, pressed); =>
            stuck |= read(h) & pressed; =>
        stuck &= now; =>
return bits & has; =>return bits & 0x300;
if (v != 0xffff) bits =>bits
        clear(h, has); =>
        arm(h, has & ~stuck); =>
h.out(port, v | bits); =>h.out(port, bits);
h.in(enable[0]) == 0xffff ? 0 : =>
return pressed | taken; =>return pressed;
 & ~stuck & ~counted; => & ~stuck;
 & ~stuck & ~counted; => & ~counted;
has & ~armed & ~stuck =>has & ~armed
        armed &= ~off; =>
arm(h, again); =>;
flags & 1u << 20 =>false
|| size < 4 =>
length < 116 =>length < 90
kSleep = 750 =>kSleep = 0
kSleep = 750 =>kSleep = 1500
kDialog = 2000 =>kDialog = 750
canSleep ? kSleep : kDialog =>kSleep
        down = pressed; =>        down |= kButtonPower;
if (down) { =>if (down && !pressed) {
down = 0; left = 0; return was; =>left = 0; return was;
M
echo "every mistake noticed"
