#!/bin/bash
# the host tests of laptop_policy.h, laptop_glue.h and acpi_power.h, then once more with each of their rules broken: every
# one has to be noticed. usage: test_policy.sh [part of a header's name]
set -e; cd "$(dirname "$0")"; T=$(mktemp -d); CXX=${CXX:-g++}; FLAGS="-std=gnu++17 -Wall -Werror"
for t in test_policy test_glue test; do $CXX $FLAGS -fsanitize=address,undefined -o "$T/$t" $t.cpp; "$T/$t"; cp $t.cpp "$T/"; done
# one broken rule in a folder of its own: prints what nobody noticed
broken() {
    local file=$1 from=${2%% =>*} to=${2#*=>} d=$3 t
    mkdir "$d"; cp test_policy.cpp test_glue.cpp test.cpp laptop_policy.h laptop_glue.h acpi_power.h "$d/"
    FROM="$from" TO="$to" python3 -I -c 'import os,sys; p=sys.argv[1]; s=open(p).read(); f,t=(os.environ[k].replace("\\n","\n") for k in ("FROM","TO")); assert s.count(f)==1, (s.count(f), f); open(p,"w").write(s.replace(f,t))' "$d/$file" || { echo "NO SUCH RULE in $file: $from"; return; }
    for t in test_policy test_glue test; do
        $CXX -std=gnu++17 -w -o "$d/m" "$d/$t.cpp" || { echo "DOES NOT COMPILE: $from -> $to"; return; }
        timeout 20 "$d/m" >/dev/null 2>&1 || return 0
    done
    echo "NOT NOTICED in $file: $from -> $to"
}
n=0
while read -r line; do
    case $line in "") continue;; "== "*) file=${line#== }; continue;; esac
    case $file in *"$1"*) ;; *) continue;; esac
    n=$((n+1)); while [ "$(jobs -rp | wc -l)" -ge "${JOBS:-4}" ]; do wait -n || :; done
    broken "$file" "$line" "$T/$n" >> "$T/missed" 2>/dev/null &
done <<'M'
== laptop_policy.h
asks = 1; last = seconds;\n            return external => asks++; last = seconds;\n            return external
asks = 1; last = gone = seconds; => asks++; last = gone = seconds;
asks = 1; last = gone = seconds; => asks = 1; last = seconds;
seconds - gone < kAskAgainAfter => true
fresh ? kPulledAgain : kAskAgainAfter => kPulledAgain
if (!fresh) asks++; => asks++;
{ opened = seconds; return kLidLight; } => { opened = seconds; return kLidNothing; }
{ opened = seconds; return kLidLight; } => return kLidLight;
settling(seconds) && !lit ? => !lit ?
settling(seconds) && !lit ? => settling(seconds) ?
settling(seconds) && !lit ? => false ?
return opened && => return
seconds - opened <= kSettles; => true;
seconds - opened <= kSettles; => seconds - opened < kSettles;
if (before == -1) return kLidNothing; => if (before == -1) before = 0;
external ? kLidNothing : kLidDark => kLidDark
!asks || asks => asks
asks >= kMostAsks => false
|| !lit || => ||
!lit || external => !lit
seconds - last < (fresh ? kPulledAgain : kAskAgainAfter) => false
if (external) there = true; => if (external && before != -1) there = true;
if (external) there = true; => if (external) there = false;
else if (there && lit && => else if (there &&
else if (there && lit && => else if (lit &&
else if (there && lit && => else if (there && asks && lit &&
!(awake && seconds - awake < kWakes) => true
!(awake && seconds - awake < kWakes) => !awake
seconds - awake < kWakes => seconds - awake <= kWakes
{ awake = seconds; if => { if
asks++;\n        last = seconds; => asks++;
if (closed == 1 && asks) => if (closed == 1)
{ asks = 1; last = seconds; } } => { last = seconds; } }
{ asks = 1; last = seconds; } } => { asks = 1; } }
discharging && !online => !online
discharging && !online => discharging
if (!millivolt) { low = 0; return empty = false; } =>
if (!millivolt) { low = 0; return empty = false; } => if (!millivolt) { last = percent; low = 0; return empty = false; }
&& otherCharge <= kEmptyPercent =>
(critical && percent <= kCriticalPercent) => critical
|| (critical && percent <= kCriticalPercent) =>
if (!now) { low = 0; return empty = false; } => if (!now) return empty = false;
last < 0 || =>
last - percent > kJump => false
else if (percent > kEmptyPercent) jumped = false; => else jumped = false;
else if (percent > kEmptyPercent) jumped = false; =>
kReadings = 3 => kReadings = 1
kSecondsAfterJump = 120 => kSecondsAfterJump = 20
low >= kReadings && seconds => seconds
&& seconds - since >= need =>
*this = EmptyPolicy(); => low = 0; empty = false;
== laptop_glue.h
(look || policy.settling(h.seconds())) && => look &&
slot[i].percent > most) => true)
i != than && => 
most = slot[i].percent; => most = 50;
(i != than => (i != than + 1
seconds - slot[i].at <= kStale && =>
slot[i].present && seconds => seconds
if (i < kSlots && !slot[i].present) => if (i < kSlots)
slot[i] = {true, 100, seconds}; => ;
slot[i].present = false; => ;
kMute = 3 => kMute = 1
++mute >= kMute || =>
(h.adapter(&online) && online)) lost => false) lost
now = now && mayShutDown; =>
"anbat_empty" => "anbat_full"
mayShutDown = may != 0; => mayShutDown = may == 0;
slot = number; =>
policy.unknown(); notice(h, false); h.pace(0); => policy.unknown(); h.pace(0);
policy.unknown(); notice(h, false); h.pace(0); => notice(h, false); h.pace(0);
if (haveInfo && fresh.guessed && !info.guessed && fresh.design_mah == info.design_mah) return true; =>
if (installed) { => {
all.gone(slot); =>
all.gone(slot);\n            lost(h); => all.gone(slot);
|| newInfo || => ||
|| (policy.low && !up)) =>)
mute = 0;\n        if (!knowAC) => if (!knowAC)
if (lastFlow && flow != lastFlow) newInfo = true; =>
all.read(slot, (int)s.percent, h.seconds()); =>
all.read(slot, (int)s.percent => all.read(slot, 100
s.voltage_known ? s.voltage_mv : 0 => s.voltage_mv
all.other(slot, h.seconds()), h.seconds())); => -1, h.seconds()));
policy.step(s.discharging, online != 0, => policy.step(s.discharging, false,
up ? kPaceEmpty : =>
void sleeps(H &h) { lost(h); => void sleeps(H &h) {
s[i].external && => true &&
s[i].unplug && =>
return looked && => return
seconds - looked <= kLookedWithin => true
seconds - looked <= kLookedWithin => seconds - looked < kLookedWithin
if (policy.closed != 1) return; open = 0; => return;
&& !s[i].firmware =>
(count > 1 || !s[i].builtIn) => true
(count > 1 || !s[i].builtIn) => !s[i].builtIn
(count > 1 || !s[i].builtIn) => count > 1
kLargerThanLaptops = 50 => kLargerThanLaptops = 51
kLargerThanLaptops = 50 => kLargerThanLaptops = 47
if (w && h && w * w => if (h && w * w
if (w && h && w * w => if (w && w * w
!e || length < 128 => !e
memcmp(e, head, sizeof head) || =>
|| !whole(e)) => )
x[0] != 2 || =>
|| !whole(x)) => )
x[2] > 127 || =>
x[i] >> 5 == 3 && => x[i] >> 5 &&
i < x[2]; i += n + 1 => i < x[2]; i++
&& n >= 3 =>
&& i + n < x[2] =>
&& x[i + 3] == 0x00) return true; => ) return true;
x[i + 1] == 0x03 && =>
x[i + 2] == 0x0c && =>
"anlid_sleep" => "anlid_dark"
maySleep = may != 0; => maySleep = may == 0;
if (!h.lid(&open)) { => h.lid(&open); if (false) {
if (awoke) policy.woke(h.seconds()); =>
h.screenPower() > 1 => true
h.screenPower() > 1 => h.screenPower() > 0
look && h.external() => false
if (!closed) seenOpen = true; =>
if (!closed) seenOpen = true; => seenOpen = true;
if (what == kLidDark) h.darken(true); =>
maySleep && (!closed => (!closed
(told == kRootClosed || !h.batteryEmpty()) => true
(told == kRootClosed || !h.batteryEmpty()) => !h.batteryEmpty()
before == 1 ? kRootOpened : kRootOpen => kRootOpen
before == 1 ? kRootOpened : kRootOpen => kRootOpened
|| (awoke && tell)) =>)
told = state; =>
awoke = false;\n        if => if
if (what == kLidLight) h.darken(false); =>
== acpi_power.h
(!i->full_mah || => (false ||
|| (uint64_t)i->full_mah * 2 > (uint64_t)i->design_mah * 3); =>);
if (i->guessed) i->full_mah = i->design_mah; =>
s->voltage_known = n[3] < ACPI_UNKNOWN; => s->voltage_known = true;
M
wait; missed=$(wc -l < "$T/missed"); cat "$T/missed"; rm -r "$T"
echo "$n rules broken, $missed not noticed"; [ "$missed" = 0 ]
