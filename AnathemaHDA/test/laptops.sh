#!/bin/bash
# the driver on the codecs of real laptops (laptops.txt), without a machine: laptops.sh [SUBSYSTEM|screens|faults|lineout|late|pch] shows one of them talking
set -euo pipefail
H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/sys" "$T/IOKit/audio" "$T/IOKit/pci" "$T/kern" "$T/pexpert"
for h in IOLib IOMessage IOWorkLoop IOBufferMemoryDescriptor IOFilterInterruptEventSource IOTimerEventSource IOLocks pci/IOPCIDevice audio/IOAudioDevice audio/IOAudioEngine \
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
for h in kern/clock pexpert/pexpert sys/proc; do echo '#include "fakeaudio.h"' >"$T/$h.h"; done
F="-w -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -D_GNU_SOURCE -I$T -I$H -I$H/../azalia"
for c in azalia_codec azalia_widget; do ${CC:-clang} $F -c "$H/../azalia/$c.c" -o "$T/$c.o"; done
${CXX:-clang++} -std=c++20 $F -c "$H/../hdmi.cpp" -o "$T/hdmi.o"
${CXX:-clang++} -std=c++20 $F -DKERNEL "$H/laptops.cpp" "$T/hdmi.o" "$T/azalia_codec.o" "$T/azalia_widget.o" -o "$T/t"
ASAN_OPTIONS=detect_leaks=0 timeout "${LIMIT:-600}" "$T/t" "$H/laptops.txt" "$@"
