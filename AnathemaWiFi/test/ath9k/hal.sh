#!/bin/bash
# host test of the hardware layer over made-up registers. O=directory for the objects, SAN= builds without sanitizers, OPT=-O2 optimizes more
LOW="nice -n 39"; command -v chrt >/dev/null && LOW="$LOW chrt -b 0"	# right in front of the program: whoever starts this may have a priority of its own
set -e
cd "$(dirname "$0")/../.."
O=${O:-$(mktemp -d)}/hal; mkdir -p "$O"
F="${OPT:--O1} -g -std=gnu11 -fno-strict-aliasing ${SAN--fsanitize=address,undefined -fno-sanitize=alignment,shift,shift-base,function} -I src/ath9k/hal -I src/ath9k/hal/ar9300 -I src/ath9k"
export F O
ls src/ath9k/hal/ah.c src/ath9k/hal/ah_regdomain.c src/ath9k/hal/ar9300/*.c src/ath9k/ath9k_hal_glue.c | grep -v '_sim.c\|tx99\|raw_adc\|txbf\|_mci.c\|_aic.c\|spectral\|_radar.c\|_paprd.c' |
	xargs -P "${J:-6}" -I{} sh -c 'o=$O/$(basename {} .c).o; [ "$o" -nt {} ] || nice -n 39 clang $F -w -c {} -o "$o"'
nice -n 39 clang $F -Wall test/ath9k/test_hal.c "$O"/*.o -o "$O/test_hal"
timeout 60 $LOW "$O/test_hal" "$@"
