#!/bin/bash
# panel_pwm_test.cpp with the sanitizers, then once more with a deliberate mistake for each check in panel_pwm.h: every one has to be noticed
set -euo pipefail
cd "$(dirname "$0")"
O=$(mktemp -d); trap 'rm -r -- "$O"' EXIT
build() { ${CXX:-c++} -std=gnu++17 -w -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -I"$1" -include "$1/panel_pwm.h" panel_pwm_test.cpp -o "$2"; }
cp panel_pwm.h "$O/panel_pwm.h"; cp panel_pwm_test.cpp "$O/panel_pwm_test.cpp"; mkdir "$O/wrong"; cp panel_pwm_test.cpp "$O/wrong/"
( cd "$O"; build . "$O/t" ); timeout 60 "$O/t"
n=0
while IFS= read -r line; do
	FROM="${line%% =>*}" TO="${line#*=> }" python3 -I -c 'import os,sys; s=open(sys.argv[1]).read(); f,t=os.environ["FROM"],os.environ["TO"]; assert s.count(f)==1, (s.count(f), f); open(sys.argv[2],"w").write(s.replace(f,t))' panel_pwm.h "$O/wrong/panel_pwm.h"
	( cd "$O/wrong"; build . "$O/w" )
	if said=$(timeout 60 "$O/w" 2>&1); then echo "NOT NOTICED: $line"; exit 1; fi
	n=$((n + 1)); [ -z "${VERBOSE:-}" ] || echo "$line  -->  $(grep -m1 -E 'CHECK|cpp:[0-9]+|rror' <<<"$said")"
done <<'M'
if ((id & 0xffff) != 0x8086) return false; => 
|| family == 0xa2c0 => || family == 0xa2c0 || family == 0x9d80
|| family == 0xa2c0 => || family == 0xa2c0 || family == 0xa300
family == 0x8c40 || family == 0x9c40 => true
if (level > LEVELS) level = LEVELS; => 
(period + 19) / 20 => 0
* level * level / (LEVELS * LEVELS) => * level / LEVELS + (level == 100)
haswell && !(c1 & OVERRIDE) => !(c1 & OVERRIDE)
haswell && !(c1 & OVERRIDE) => haswell
if (!known(haswell, pch)) => if (false)
if (pp == GONE || ctl1 == GONE || c2 == GONE) => if (ctl1 == GONE || c2 == GONE)
if (pp == GONE || ctl1 == GONE || c2 == GONE) => if (pp == GONE || c2 == GONE)
if (pp == GONE || ctl1 == GONE || c2 == GONE) => if (pp == GONE || ctl1 == GONE)
if (!(pp & ON)) => if (false)
if (!(ctl1 & ON)) => if (false)
ctl1 &= haswell ? ON | OVERRIDE | POLARITY : ON | POLARITY; => ctl1 &= ON;
if (!period) => if (false)
if (cpuCtl == GONE || cpuData == GONE) => if (cpuData == GONE)
if (cpuCtl == GONE || cpuData == GONE) => if (cpuCtl == GONE)
if (!(cpuCtl & ON)) => if (false)
if (!firmware) => if (false)
if (c1 == GONE || c2 == GONE || !(c2 >> 16) || !(c1 & ON)) return false; => if (c1 == GONE || !(c2 >> 16) || !(c1 & ON)) return false;
if (c1 == GONE || c2 == GONE || !(c2 >> 16) || !(c1 & ON)) return false; => if (c2 == GONE || !(c2 >> 16) || !(c1 & ON)) return false;
if (c1 == GONE || c2 == GONE || !(c2 >> 16) || !(c1 & ON)) return false; => if (c1 == GONE || c2 == GONE) return false;
(d = io.rd(io.c, CPU_DATA)) == GONE => (d = io.rd(io.c, CPU_DATA)) == 1
*others = d != wrote; => *others = false;
*others = d != wrote; => *others = true;
if (c1 == GONE || c2 == GONE) return false; => if (c1 == GONE) return false;
if (c1 == GONE || c2 == GONE) return false; => if (c2 == GONE) return false;
if (lost) p = period; => 
if (want > p) want = p; => 
want = duty(level, p); => want = duty(level, period);
const bool enable = lost || !(c1 & ON); => const bool enable = lost;
const bool enable = lost || !(c1 & ON); => const bool enable = false;
if (enable) c1 = ctl1; => if (enable) c1 |= ON;
if (cc == GONE || data == GONE) => if (data == GONE)
if (cc == GONE || data == GONE) => if (cc == GONE)
if (lost) io.wr(io.c, CTL2, => if (false) io.wr(io.c, CTL2,
((lost ? cpuData : data) & 0xffff0000) | want => (data & 0xffff0000) | want
((lost ? cpuData : data) & 0xffff0000) | want => want
if (!(cc & ON)) io.wr(io.c, CPU_CTL, cpuCtl); => 
wrote == GONE || write(firmware, true) => write(firmware, true)
wrote == GONE || write(firmware, true) => write(level, false)
M
echo "panel_pwm: $n mistakes, all noticed"
