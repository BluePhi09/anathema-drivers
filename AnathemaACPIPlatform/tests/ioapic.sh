#!/bin/bash
# ioapic.sh [orders|threads|storm]: ioapic_test.cpp on the class AnathemaIOAPIC as it is in this tree (SRC=DIR: in another one).
# XNU=FILE: with the functions of Apple's published IOInterruptController.cpp under it instead of ours.
set -euo pipefail
cd "$(dirname "$0")"
SRC=$(realpath "${SRC:-..}"); O=$(mktemp -d); trap 'rm -rf -- "$O"' EXIT
{
  echo '#include "storm.h"'
  sed -n '/^class AnathemaIOAPIC/,/^};/p' "$SRC/anacpi.h" | sed 's/volatile uint32_t \*regs/Regs regs/; s/volatile bool open/V<bool> open/'
  echo 'template <class P> auto lockIt(P *p, int) -> decltype(p->lock, void()) { p->lock = IOSimpleLockAlloc(); }'
  echo 'template <class P> void lockIt(P *, long) {}'
  echo 'template <class P> auto unlockIt(P *p, int) -> decltype(p->lock, void()) { p->lock->held = false; }'
  echo 'template <class P> void unlockIt(P *, long) {}'
  sed -n '/^OSDefineMetaClassAndStructors(AnathemaIOAPIC/,$p' "$SRC/interrupts.cpp" | sed '/^bool AnathemaIOAPIC::addChip/,/^}/d; /^bool AnathemaIOAPIC::setUp/,/^}/d; s/__asm__ volatile("mfence" ::: "memory")/FENCE()/; s/while (vector->interruptActive) {}/while (vector->interruptActive) spin();/'
} > "$O/ioapic.inc"
D=
if [ -n "${XNU:-}" ]; then
  D=-DXNU
  for f in unregisterInterrupt enableInterrupt disableInterrupt; do
    echo IOReturn; sed -n "/^IOInterruptController::$f(/,/^}/p" "$XNU"
  done | sed 's/while (vector->interruptActive) {/while (vector->interruptActive) { spin();/' > "$O/xnu.inc"
fi
c++ -std=gnu++17 -O2 -Wall -Wno-unused-parameter $D '-DLOCK_IT(p)=lockIt(p, 0)' '-DUNLOCK_IT(p)=unlockIt(p, 0)' -I"$O" -I"$SRC" -o "$O/t" ioapic_test.cpp -pthread
"$O/t" "$@"
