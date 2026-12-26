#!/bin/bash
# irq_test.sh [orders|threads]: AnathemaAMDGPIO's interrupt code (SRC=DIR: of another tree) in ../AnathemaACPIPlatform/tests/ioapic_test.cpp
# XNU=FILE: with the functions of Apple's published IOInterruptController.cpp under it instead of ours.
set -euo pipefail
cd "$(dirname "$0")"
SRC=$(realpath "${SRC:-.}"); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
export SRC O
python3 -I - <<'P'
import os, re
s = open(os.environ['SRC'] + '/amdgpio.cpp').read()
c = s[s.index('class AnathemaAMDGPIO'):]
c = c[:c.index('\n};') + 4].replace('class AnathemaAMDGPIO', 'struct AnathemaAMDGPIO', 1)
def drop(t, a, b):
    i = t.index(a); return t[:i] + t[t.index(b, i):]
c = drop(c, '\t/* the pin and flags a client', '\tbool pin_wanted' if 'bool pin_wanted' in c else '\tint amdgpio_pin_intr')
c = drop(c, '\tbool start(', '\tIOInterruptAction getInterruptHandlerAddress')
c = c.replace('return *(volatile uint32_t *)(sc_base + off)', 'return pinRead(off)').replace('*(volatile uint32_t *)(sc_base + off) = v', 'pinWrite(off, v)')
c += '\n#undef override\n'
sleep = s[s.index('void\nAnathemaAMDGPIO::amdgpio_' + ('save' if '::amdgpio_save' in s else 'restore')):s.index('IOReturn\nAnathemaAMDGPIO::registerInterrupt')]
f = s[s.index('int\nAnathemaAMDGPIO::getVectorType'):s.index('/* "AnathemaAMDGPIO state"')]
t = c + sleep + f
t = t.replace('__asm__ volatile("mfence" ::: "memory")', 'FENCE()')
open(os.environ['O'] + '/ioapic.inc', 'w').write(t)
P
D=
if [ -n "${XNU:-}" ]; then
  D=-DXNU
  for f in unregisterInterrupt enableInterrupt disableInterrupt; do
    echo IOReturn; sed -n "/^IOInterruptController::$f(/,/^}/p" "$XNU"
  done | sed 's/while (vector->interruptActive) {/while (vector->interruptActive) { spin();/' > "$O/xnu.inc"
fi
# AMDGPIO_SAME: a pin is looked at once, for each read more multiplies the orders; test_driver.sh has the odd reads
c++ -std=gnu++17 -O2 -Wall -Wno-unused-parameter -DAMD -DAMDGPIO_SAME=1 $D '-DLOCK_IT(p)=lockIt(p, 0)' '-DUNLOCK_IT(p)=unlockIt(p, 0)' -I"$O" -I"$SRC" -o "$O/t" ../AnathemaACPIPlatform/tests/ioapic_test.cpp -pthread
"$O/t" "$@"
