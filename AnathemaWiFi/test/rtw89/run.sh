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
# RTW89_TRACE_TO=file: the commands of one session, to compare with a trace of Linux
[ -z "${RTW89_TRACE_TO:-}" ] || ASAN_OPTIONS=detect_leaks=0 RTW89_TRACE=$RTW89_TRACE_TO "$O/test_pci"
