#!/bin/bash
# the host test of laptop_policy.h, then once more with each of its rules broken: every one has to be noticed
set -e; cd "$(dirname "$0")"; T=$(mktemp -d); CXX=${CXX:-g++}
$CXX -std=gnu++17 -Wall -Werror -fsanitize=address,undefined -o "$T/t" test_policy.cpp && "$T/t"
cp test_policy.cpp "$T/test_policy.cpp"; n=0 missed=0
while read -r line; do
    from=${line%% =>*} to=${line#*=>}
    FROM="$from" TO="$to" python3 -I -c 'import os,sys; s=open(sys.argv[1]).read(); f=os.environ["FROM"]; assert s.count(f)==1, (s.count(f), f); open(sys.argv[2],"w").write(s.replace(f,os.environ["TO"]))' laptop_policy.h "$T/laptop_policy.h"
    $CXX -std=gnu++17 -o "$T/m" "$T/test_policy.cpp"; n=$((n+1))
    if (timeout 20 "$T/m") >/dev/null 2>&1; then echo "NOT NOTICED: $from -> $to"; missed=$((missed+1)); fi
done <<'M'
asks = 1; last = seconds; => asks++; last = seconds;
return before == 1 ? kLidLight : kLidNothing; => return kLidNothing;
if (before == -1) return kLidNothing; => if (before == -1) before = 0;
external ? kLidNothing : kLidDark => kLidDark
!asks || asks => asks
asks >= kMostAsks => false
|| !lit || => ||
!lit || external => !lit
seconds - last < kAskAgainAfter => false
asks++; last = seconds; => asks++;
discharging && !online => !online
discharging && !online => discharging
millivolt && otherCharge => otherCharge
&& otherCharge <= kEmptyPercent =>
(critical && percent <= kCriticalPercent) => critical
|| (critical && percent <= kCriticalPercent) =>
{ low = 0; return empty = false; } => { return empty = false; }
before < 0 || =>
before - percent > kJump => false
kReadings = 3 => kReadings = 1
kSecondsAfterJump = 120 => kSecondsAfterJump = 20
low >= kReadings && seconds => seconds
&& seconds - since >= need =>
last = -1; low = 0; empty = false; => low = 0; empty = false;
M
rm -r "$T"; echo "$n rules broken, $missed not noticed"; [ $missed = 0 ]
