#!/bin/bash
# the driver on the codecs of real laptops (laptops.txt), without a machine: laptops.sh [SUBSYSTEM] shows one of them talking
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/IOKit/audio" "$T/IOKit/pci" "$T/kern"
for h in IOLib IOBufferMemoryDescriptor IOFilterInterruptEventSource IOTimerEventSource IOLocks pci/IOPCIDevice audio/IOAudioDevice audio/IOAudioEngine \
         audio/IOAudioStream audio/IOAudioLevelControl audio/IOAudioSelectorControl audio/IOAudioToggleControl audio/IOAudioDefines audio/IOAudioBlitterLibDispatch; do
  echo '#ifdef __cplusplus
#include "fakeaudio.h"
#else
#include <stdint.h>
#include <stdio.h>
#define IOLog (void)
#define IODelay(x) (void)(x)
#endif' >"$T/IOKit/$h.h"
done
echo '#include "fakeaudio.h"' >"$T/kern/clock.h"
F="-w -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -D_GNU_SOURCE -I$T -I$H -I$H/../azalia"
for c in azalia_codec azalia_widget; do ${CC:-clang} $F -c "$H/../azalia/$c.c" -o "$T/$c.o"; done
${CXX:-clang++} -std=c++20 $F "$H/laptops.cpp" "$T/azalia_codec.o" "$T/azalia_widget.o" -o "$T/t"
ASAN_OPTIONS=detect_leaks=0 "$T/t" "$H/laptops.txt" "$@"
