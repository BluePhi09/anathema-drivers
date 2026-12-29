#!/bin/bash
# test_start.sh: test_start.cpp with AnathemaPlatform.cpp itself, then once more with a deliberate mistake for each cure:
# every one has to be noticed. SRC=DIR: the driver in another folder (then without the mistakes)
set -euo pipefail
cd "$(dirname "$0")"
S=$(cd "${SRC:-.}" && pwd); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
mkdir -p "$O/IOKit/pwr_mgt" "$O/IOKit/graphics" "$O/IOKit/hid" "$O/IOKit/acpi" "$O/pexpert"
for h in $(sed -n 's/^#include <\(.*\)>/\1/p' "$S/AnathemaPlatform.cpp"); do : > "$O/$h"; done
build() {       # the driver, the program
    sed -e '/storage_trace.h"/d' -e 's/^private:/public:/' -e '/^static inline .* \(inb_\|outb_\|inw_\|outw_\)(/d' -e "s|#include \"\(.*\)\"|#include \"$S/\1\"|" \
        -e '0,/^static IOACPIPlatformDevice/s//static uint8_t inb_(uint16_t) { return 0; }\nstatic void outb_(uint16_t, uint8_t) {}\nstatic uint16_t inw_(uint16_t p) { return p == 0x600 ? pm1 : p == 0x602 ? pm1on : 0xffff; }\nstatic void outw_(uint16_t p, uint16_t v) { if (p == 0x600) pm1 \&= ~v; else if (p == 0x602) pm1on = v; }\n&/' "$1" > "$O/driver.inc"
    ${CXX:-clang++} -std=gnu++17 -g -w -fpermissive -fno-access-control -fsanitize=address,undefined -fno-sanitize=vptr -I"$O" -o "$2" test_start.cpp
}
export ASAN_OPTIONS=detect_leaks=0
build "$S/AnathemaPlatform.cpp" "$O/t"; timeout 60 "$O/t"
[ -z "${SRC:-}" ] || exit 0
while IFS= read -r line; do
    FROM="${line%% =>*}" TO="${line#*=>}" python3 -I -c 'import os,sys; s=open(sys.argv[1]).read(); f,t=(os.environ[k].replace("\\n","\n") for k in ("FROM","TO")); assert f in s, f; open(sys.argv[2],"w").write(s.replace(f,t,1))' "$S/AnathemaPlatform.cpp" "$O/wrong.cpp"
    build "$O/wrong.cpp" "$O/w"
    if timeout 60 "$O/w" >/dev/null 2>&1; then echo "NOT NOTICED: $line"; exit 1; fi
done <<'M'
        loop = IOWorkLoop::workLoop();\n =>        PMinit();\n        loop = IOWorkLoop::workLoop();\n
        OSSafeReleaseNULL(made); =>
        if (lock) IOLockFree(lock); =>
        OSSafeReleaseNULL(brightnessKey); =>
        OSSafeReleaseNULL(output); =>
{linearKey, value}, {askKey, asked}, {answerKey, asked} => 
if (name == askKey) { => if (name == askKey) { set(v);
levels[i] < least) continue; => false) continue;
|| !macSets => 
            panel->release();\n =>
{ OSSafeReleaseNULL(panel); return false; } => return false;
        if (asleep) return; =>
        if (state && asleep) fresh = true; =>
        fresh = true;\n => 
if (v > kBrightnessRange) return kIOReturnBadArgument; =>
if (chosen) return kIOReturnBusy; =>
v < kBrightnessAtLogin ? (uint32_t)kBrightnessAtLogin : v => v
        messageClients(kIOMessageServicePropertyChange); =>
        OSSafeReleaseNULL(light); =>
if (firmware || => if (
if (!ok) provider->release();\n        else ok = => ok =
if (power == kIODisplayPowerStateOff) best = kPanelLightOff; =>
if (light && power == kIODisplayPowerStateOn) read(); =>
            if (ask(kPanelLightGet, 0, &l) != kIOReturnSuccess) return; =>
i < 2 ? 100 : i - 2 => i
                product->setProperty("builtin-battery", &yes, sizeof(yes)); =>
                product->release(); =>
        if (first) {\n            // IOPS =>        if (true) {\n            // IOPS
uint32_t yes = 1; => uint32_t yes = 0;
M
echo "every mistake noticed"
