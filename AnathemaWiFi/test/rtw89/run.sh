#!/bin/bash
# host tests of the RTL8852CE driver. RTW89_FW=directory with linux-firmware's rtw89/rtw8852c_fw-2.bin (unpacked): without it
# only our helpers are tested. O=directory for the objects (kept, so that a second run is quick)
set -e
cd "$(dirname "$0")/../.."
R=src/rtw89; O=${O:-$(mktemp -d)}; mkdir -p "$O"
F="-DRTW_HOST_MMIO -std=gnu11 -g -O1 -fsanitize=address,undefined -fno-sanitize=alignment,shift-base,function -fno-strict-aliasing -fno-omit-frame-pointer -I$R/include
 -Wall -Wno-pointer-sign -Wno-unused-function -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-const-variable -Wno-address-of-packed-member
 -Wno-gnu-variable-sized-type-not-at-end -Wno-missing-braces -Wno-initializer-overrides"
for f in util cam efuse regd sar ps chan ser core mac80211 mac phy fw coex pci rtw8852c rtw8852ce rtw8852c_rfk rtw8852c_rfk_table rtw8852c_table; do
	[ "$O/$f.o" -nt $R/linux/$f.c ] && [ "$O/$f.o" -nt $R/rtw89_os.h ] && [ "$O/$f.o" -nt $R/rtw89_80211.h ] || nice -n 39 clang $F -c $R/linux/$f.c -o "$O/$f.o"
done
for f in rtw89_lnx rtw89_acpi rtw89_watch; do nice -n 39 clang $F -c $R/$f.c -o "$O/$f.o"; done
nice -n 39 clang -g -fsanitize=address -c test/rtw89/os_host.c -o "$O/os_host.o"
for t in rtw89 pci; do
nice -n 39 clang $F -c test/rtw89/test_$t.c -o "$O/test.o"
nice -n 39 clang -fsanitize=address,undefined "$O"/{util,cam,efuse,regd,sar,ps,chan,ser,core,mac80211,mac,phy,fw,coex,pci,rtw8852c,rtw8852ce,rtw8852c_rfk,rtw8852c_rfk_table,rtw8852c_table,rtw89_lnx,rtw89_acpi,rtw89_watch,os_host,test}.o -lpthread -o "$O/test_$t"
ASAN_OPTIONS=detect_leaks=0 "$O/test_$t"
done
# what a card can say that cannot be: indexes, lengths and counts (a card that is gone reads as all ones)
nice -n 39 clang $F -c $R/rtw89_sta.c -o "$O/sta.o"
nice -n 39 clang $F -I$R/linux -c test/rtw89/test_bounds.c -o "$O/test.o"
nice -n 39 clang -fsanitize=address,undefined "$O"/{util,cam,efuse,regd,sar,ps,chan,ser,core,mac80211,mac,phy,fw,coex,rtw8852c,rtw8852ce,rtw8852c_rfk,rtw8852c_rfk_table,rtw8852c_table,rtw89_lnx,rtw89_acpi,rtw89_watch,os_host,sta,test}.o -lpthread -o "$O/test_bounds"
ASAN_OPTIONS=detect_leaks=0 "$O/test_bounds"
# the backend on top of it, while keys change and the link ends (ASan with real threads and no leaks looked for, as above)
sh test/host/forward.sh "$O/inc"
bash ../AnxWiFi80211/test/test_iface_stop.sh "$O"
nice -n 39 clang $F -c test/rtw89/sending_card.c -o "$O/sending_card.o"
nice -n 39 clang -g -O1 -w -fsanitize=address,undefined -c src/iwl/bss_params.c -o "$O/bss_params.o"
nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control ${SENDING_FLAGS:-} -I"$O/inc" -Isrc/iwl -c test/rtw89/test_sending.cpp -o "$O/test_sending.o"
nice -n 39 clang++ -fsanitize=address,undefined "$O"/{util,cam,efuse,regd,sar,ps,chan,ser,core,mac80211,mac,phy,fw,coex,pci,rtw8852c,rtw8852ce,rtw8852c_rfk,rtw8852c_rfk_table,rtw8852c_table,rtw89_lnx,rtw89_acpi,rtw89_watch,os_host,sending_card,bss_params,test_sending}.o -lpthread -o "$O/test_sending"
ASAN_OPTIONS=detect_leaks=0 "$O/test_sending"
# and the machine going to sleep while the card starts
nice -n 39 clang $F -c test/rtw89/sleeping_card.c -o "$O/sleeping_card.o"
nice -n 39 clang++ -std=gnu++17 -g -O1 -w -fsanitize=address,undefined -fno-access-control -I"$O" -I"$O/inc" -Isrc/iwl -c test/rtw89/test_sleep_start.cpp -o "$O/test_sleep_start.o"
nice -n 39 clang++ -fsanitize=address,undefined "$O"/{util,cam,efuse,regd,sar,ps,chan,ser,core,mac80211,mac,phy,fw,coex,pci,rtw8852c,rtw8852ce,rtw8852c_rfk,rtw8852c_rfk_table,rtw8852c_table,rtw89_lnx,rtw89_acpi,rtw89_watch,os_host,sleeping_card,bss_params,test_sleep_start}.o -lpthread -o "$O/test_sleep_start"
ASAN_OPTIONS=detect_leaks=0 "$O/test_sleep_start"
[ -z "${RTW89_FW:-}" ] || O=$O bash test/rtw89/mutants_lost.sh
# RTW89_TRACE_TO=file: the commands of one session, to compare with a trace of Linux
[ -z "${RTW89_TRACE_TO:-}" ] || ASAN_OPTIONS=detect_leaks=0 RTW89_TRACE=$RTW89_TRACE_TO "$O/test_pci"
