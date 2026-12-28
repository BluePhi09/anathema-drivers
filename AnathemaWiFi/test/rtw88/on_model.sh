#!/bin/bash
# on_model.sh: the driver on a QEMU model of its card without a guest (on_model.c says what it does and reads). QEMU_TEST=the QEMU with the
# model, RTW88_FW=firmware, O=the objects of run.sh, which has to run first
set -e
cd "$(dirname "$0")/../.."
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer -Wno-pointer-sign -Wno-everything"
mkdir -p "$O/model"; nice -n 39 clang $F -include src/rtw88/rtw88_names.h -Isrc/rtw89/include -c test/rtw88/on_model.c -o "$O/model/on_model.o"
nice -n 39 clang -D_GNU_SOURCE -g -c test/rtw88/on_model_qemu.c -o "$O/model/qemu.o"
old=; HN=$(ls -t src/rtw88/*.h src/rtw88/*/*.h src/rtw89/*.h src/rtw89/*/*.h | head -n 1)
for f in src/rtw88/linux/*.c src/rtw88/rtw88_card.c src/rtw88/rtw88_mac.c src/rtw89/rtw89_lnx.c test/rtw89/os_host.c; do x="$O/$(basename "$f" .c).o"; [ "$x" -nt "$f" ] && [ "$x" -nt "$HN" ] || old="$old $f"; done
[ -z "$old" ] || { echo "older than their source, run test/rtw88/run.sh with this O first:$old" >&2; exit 2; }
objs=(); for f in "$O"/*.o; do [ "$f" = "$O/test_card.o" ] || objs+=("$f"); done
W=; for s in cfg_read cfg_write bus_master bar_len dma_alloc dma_free; do W="$W -Wl,--wrap=r88_rtw_os_$s"; done
nice -n 39 clang -fsanitize=address,undefined "${objs[@]}" "$O"/model/*.o -lpthread $W -o "$O/on_model"
export RAM="$O/model/ram"; truncate -s 256M "$RAM"
ASAN_OPTIONS=detect_leaks=0 timeout "${LIMIT:-300}" "$O/on_model"
