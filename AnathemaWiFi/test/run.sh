#!/bin/bash
# host tests: the firmware file parser, the device table and firmware names, the PNVM section finder, the byte-count table entries, the WPA2 station logic (with the OpenBSD crypto it uses) and the CCMP
# replay counters
cd "$(dirname "$0")/.." || exit 1
t=$(mktemp -d) || exit 1
. test/red.sh; trap 'red_end test/run.sh; r=$?; rm -rf "$t"; exit $r' EXIT
CF="-Wno-pointer-sign -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -g -fsanitize=address,undefined"
clang $CF -Isrc/crypto src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,sae}.c test/test_wpa.c -o "$t/test_wpa"
clang $CF -Isrc/crypto src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c test/test_pmf.c -o "$t/test_pmf"
"$t/test_pmf"
clang $CF -Isrc/crypto -Iinclude src/crypto/{aes,ccmp}.c test/host/test_ccmp.c -o "$t/test_ccmp"
"$t/test_ccmp"
"$t/test_wpa"
clang $CF test/test_ccmp_replay.c -o "$t/test_ccmp_replay"
"$t/test_ccmp_replay"
clang $CF test/test_rx_rules.c -o "$t/test_rx_rules"
"$t/test_rx_rules"
clang $CF src/iwl/fw.c src/iwl/test_fw.c -o "$t/test_fw"
"$t/test_fw" "$@"
clang $CF src/iwl/iwl_devices.c test/test_devices.c -o "$t/test_devices"
"$t/test_devices"
clang $CF src/iwl/gen3/pnvm.c test/test_pnvm.c -o "$t/test_pnvm"
"$t/test_pnvm"
if [ -n "${PNVM_DIR:-}" ]; then for f in "$PNVM_DIR"/iwlwifi-*.pnvm; do "$t/test_pnvm" "$f"; done; fi   # real files, optional
clang++ -std=gnu++17 $CF test/test_bc_entry.cpp -o "$t/test_bc_entry"
"$t/test_bc_entry"
clang $CF src/iwl/bss_params.c test/test_bss_params.c -o "$t/test_bss_params"
"$t/test_bss_params"
clang $CF test/test_rx_frame.c -o "$t/test_rx_frame"
"$t/test_rx_frame"
clang $CF test/test_rx_legacy.c -o "$t/test_rx_legacy"
"$t/test_rx_legacy"
clang++ -std=gnu++17 $CF test/test_scan_channel.cpp -o "$t/test_scan_channel"
"$t/test_scan_channel"
clang $CF -c src/iwl/fw.c -o "$t/fw_versions.o"
clang++ -std=gnu++17 $CF "$t/fw_versions.o" test/test_fw_versions.cpp -o "$t/test_fw_versions"
"$t/test_fw_versions" ${BE_FW:-}                  # real files, optional: BE_FW="FILE..."
clang++ -std=gnu++17 $CF test/test_scd_queue.cpp -o "$t/test_scd_queue"
"$t/test_scd_queue"
clang++ -std=gnu++17 $CF test/test_bc_entry_gen1.cpp -o "$t/test_bc_entry_gen1"
"$t/test_bc_entry_gen1"
clang $CF src/iwl/amrr.c test/test_amrr.c -o "$t/test_amrr"
"$t/test_amrr"
clang++ -std=gnu++17 $CF -Iinclude ../AnxWiFi80211/test/test_join_key.cpp -o "$t/test_join_key"
"$t/test_join_key"
clang++ -std=gnu++17 $CF ../AnxWiFi80211/test/test_scan_plan.cpp -o "$t/test_scan_plan"
clang++ -std=gnu++17 $CF ../AnxWiFi80211/test/test_beacon.cpp -o "$t/test_beacon"
bash ../AnxWiFi80211/test/test_iface_stop.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_unload.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_restart.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_late_down.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_station_mac.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_back.sh "$t" -fsanitize=address,undefined
MUTANTS=1 bash test/test_eth_restart.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_start_again.sh "$t" -fsanitize=address,undefined
bash ../AnxWiFi80211/test/test_offer_again.sh "$t"
"$t/test_beacon"
# every maker's driver hands its beacons up: without them macOS' question whether a network is hidden has no answer
# (ath9k, rtw88 and dvm are Rtw89Backend.cpp under another name)
for f in src/*/*Backend.cpp; do grep -q 'client->wifiBeacon(\|^#include "../rtw89/Rtw89Backend.cpp"' "$f" || { echo "$f: no wifiBeacon()"; false; }; done
"$t/test_scan_plan"
# the Intel driver's own source on a stand-in for IOKit (test/host): no contiguous memory, one request at a time
sh test/host/forward.sh "$t/inc"
O=
for f in src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c src/iwl/{fw,iwl_devices,bss_params,amrr}.c src/iwl/gen3/pnvm.c; do
	clang $CF -Isrc/crypto -Isrc/iwl -c $f -o "$t/$(basename $f).o"; O="$O $t/$(basename $f).o"; done
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/inc" -Isrc/crypto -Isrc/iwl test/host/test_alloc.cpp $O -o "$t/test_alloc"
ASAN_OPTIONS=detect_leaks=0 "$t/test_alloc"
# MediaTek; MT76_FW="patch.bin ram.bin ..." also checks the real firmware files
clang $CF -Isrc/mt76 test/test_mt76_diag.c -o "$t/test_mt76_diag"
"$t/test_mt76_diag"
clang $CF src/mt76/mt76_fw.c src/mt76/mt76_air.c src/mt76/test_fw.c -o "$t/test_mt76_fw"
"$t/test_mt76_fw" ${MT76_FW:-}
# the Intel driver's own source on a stand-in for IOKit (test/host): management frames anybody can write
sh test/host/forward.sh "$t/mgmt"
O=
for f in src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c src/iwl/{fw,iwl_devices,bss_params,amrr}.c src/iwl/gen3/pnvm.c; do
	clang $CF -Isrc/crypto -Isrc/iwl -c $f -o "$t/mgmt/$(basename $f).o"; O="$O $t/mgmt/$(basename $f).o"; done
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/mgmt" -Isrc/crypto -Isrc/iwl test/host/test_mgmt.cpp $O -o "$t/test_mgmt"
ASAN_OPTIONS=detect_leaks=0 "$t/test_mgmt"
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/mgmt" -Isrc/crypto -Isrc/iwl test/host/test_scan_key.cpp $O -o "$t/test_scan_key"
ASAN_OPTIONS=detect_leaks=0 "$t/test_scan_key"
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/mgmt" -Isrc/crypto -Isrc/iwl test/host/test_header.cpp $O -o "$t/test_header"
ASAN_OPTIONS=detect_leaks=0 "$t/test_header"
# and numbers out of range from a card, or one that is gone
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/mgmt" -Isrc/crypto -Isrc/iwl test/host/test_bounds.cpp $O -o "$t/test_bounds"
ASAN_OPTIONS=detect_leaks=0 "$t/test_bounds"
# the fake access point's WPA2 and CCMP against published vectors
clang++ -std=gnu++17 $CF test/host/test_fake_wpa2.cpp -o "$t/test_fake_wpa2"
"$t/test_fake_wpa2"
# the 8265 on a fake card written from iwm(4) by somebody who didn't see the driver: start, scan, join, frames, trouble
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/mgmt" -Isrc/crypto -Isrc/iwl test/host/test_8265.cpp $O -o "$t/test_8265"
ASAN_OPTIONS=detect_leaks=0 "$t/test_8265"
# the 7260, 3160, 7265 and 7265D on the same card's 7000 side
clang++ -std=gnu++17 $CF -Wno-format -Wno-mismatched-tags -Wno-unused-function -Wno-inconsistent-missing-override \
	-fno-access-control -I"$t/mgmt" -Isrc/crypto -Isrc/iwl test/host/test_7260.cpp $O -o "$t/test_7260"
ASAN_OPTIONS=detect_leaks=0 "$t/test_7260"
# the kit for the first real 8265
sh test/test_kit.sh
# the tester report: no names, no addresses
sh test/test_report.sh
bash test/test_judge.sh        # what the lists of mutants call caught
# Realtek; RTW89_FW=directory with rtw8852c_fw-2.bin runs the driver's own code too (test/rtw89/run.sh)
bash test/rtw89/run.sh
# its Wi-Fi 5 cards; RTW88_FW=directory with rtw8821c_fw.bin and its like (test/rtw88/run.sh)
bash test/rtw88/run.sh || { [ $? = 2 ] && [ -z "${RTW88_FW:-}" ]; }	# 2: only compiled, for want of the firmware; it has said so
# the gate every frame passes, with real threads
clang++ -std=gnu++17 -O2 -w -pthread test/host/test_gate.cpp -o "$t/test_gate"
"$t/test_gate"
# the Intel driver's own source on a stand-in for IOKit (test/host): a new key waits until the card has sent what it holds
sh test/host/forward.sh "$t/rekey"
O=
for f in src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c src/iwl/{fw,iwl_devices,bss_params,amrr}.c src/iwl/gen3/pnvm.c; do
	clang $CF -Isrc/crypto -Isrc/iwl -c $f -o "$t/rekey/$(basename $f).o"; O="$O $t/rekey/$(basename $f).o"; done
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/iwl test/host/test_rekey.cpp $O -o "$t/test_rekey"
ASAN_OPTIONS=detect_leaks=0 "$t/test_rekey"
OBJS=$O INC=$t/rekey bash test/mutants_rekey.sh
# protected management frames in the same driver: forged goodbyes, the access point's own ones, an old association, plain networks as before
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/iwl test/host/test_pmf_drv.cpp $O -o "$t/test_pmf_drv"
ASAN_OPTIONS=detect_leaks=0 "$t/test_pmf_drv"
OBJS=$O INC=$t/rekey bash test/mutants_pmf_drv.sh
clang $CF -O1 src/crypto/{sha2,sha1,hmac,ec_p256_m31}.c src/wpa/sae.c test/host/test_sae.c -o "$t/test_sae"
"$t/test_sae"
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/iwl test/host/test_sae_drv.cpp $O -o "$t/test_sae_drv"
ASAN_OPTIONS=detect_leaks=0 "$t/test_sae_drv"
OBJS=$O INC=$t/rekey bash test/mutants_sae.sh
# the MediaTek driver's own source on the same stand-in: frames whose report got lost, at a new key and on leaving
O=
for f in src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31}.c src/wpa/{wpa,pmf,sae}.c src/crypto/ccmp.c src/mt76/{mt76_fw,mt76_air}.c; do
	clang $CF -Isrc/crypto -Isrc/mt76 -c $f -o "$t/rekey/mt-$(basename $f).o"; O="$O $t/rekey/mt-$(basename $f).o"; done
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_lost.cpp $O -o "$t/test_lost"
ASAN_OPTIONS=detect_leaks=0 "$t/test_lost"
OBJS=$O INC=$t/rekey bash test/mutants_lost.sh
# WPA3 and protected management frames in it
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_wpa3_mt76.cpp $O -o "$t/test_wpa3_mt76"
ASAN_OPTIONS=detect_leaks=0 "$t/test_wpa3_mt76"
OBJS=$O bash test/mutants_wpa3_mt76.sh
# the machine stands still for seconds while the link is up: it stays, and an access point that is gone is still noticed
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_stall.cpp $O -o "$t/test_stall"
ASAN_OPTIONS=detect_leaks=0 "$t/test_stall"
OBJS=$O INC=$t/rekey bash test/mutants_stall.sh
# a whole start: the firmware fails at each command of it, and each request for a lock, a thread or an event source is refused once
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_start_mt76.cpp $O -o "$t/test_start_mt76"
ASAN_OPTIONS=detect_leaks=0 "$t/test_start_mt76"
OBJS=$O INC=$t/rekey bash test/mutants_start.sh
# and a "filled" word of the receive rings that never arrives
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_hole.cpp $O -o "$t/test_hole"
ASAN_OPTIONS=detect_leaks=0 "$t/test_hole"
OBJS=$O INC=$t/rekey bash test/mutants_hole.sh
OBJS_MT=$O
# the same source when macOS has only small pieces of memory left, as with firmware that comes long after the start
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_pieces.cpp $O -o "$t/test_pieces"
ASAN_OPTIONS=detect_leaks=0 "$t/test_pieces"
OBJS=$O INC=$t/rekey bash test/mutants_pieces.sh
# a new group key there, on a chip that says which key a frame was under, one that doesn't, and one that is wrong
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/mt76 test/host/test_groupkey.cpp $O -o "$t/test_groupkey"
ASAN_OPTIONS=detect_leaks=0 "$t/test_groupkey"
OBJS=$O INC=$t/rekey bash test/mutants_groupkey.sh
# and the Qualcomm driver's station code, on a card that keeps numbers as qwx_xnu.c does
O=
for f in src/crypto/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31,ccmp}.c src/wpa/{wpa,sae,pmf}.c src/iwl/bss_params.c; do
	clang $CF -w -Isrc/crypto -Isrc/iwl -c $f -o "$t/rekey/q-$(basename $f).o"; O="$O $t/rekey/q-$(basename $f).o"; done
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/qwx test/host/test_lost_qwx.cpp $O -o "$t/test_lost_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_lost_qwx"
OBJS=$O INC=$t/rekey bash test/mutants_lost_qwx.sh
# WPA3 and protected management frames there, on a whole made-up access point, and qwx.c's part in them
mkdir -p "$t/noinc/libkern"; : > "$t/noinc/libkern/libkern.h"
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/qwx test/host/test_wpa3_qwx.cpp $O -o "$t/test_wpa3_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_wpa3_qwx"
clang -std=gnu11 $CF -fno-sanitize=alignment -O1 -w -ffunction-sections -fdata-sections -I"$t/noinc" -Isrc/qwx test/host/test_mgmt_qwx.c \
	-no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/test_mgmt_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_mgmt_qwx"
OBJS=$O NOINC=$t/noinc bash test/mutants_wpa3_qwx.sh
# an access point that loses its answers: asked again before it is given up, in all four makers' drivers
bash test/join_tries.sh
# there the machine stands still for seconds in the middle of a wait, and while the watchdog of qwx_xnu.c counts
mkdir -p "$t/noinc/libkern"; : > "$t/noinc/libkern/libkern.h"
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/qwx test/host/test_stall_qwx.cpp $O -o "$t/test_stall_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_stall_qwx"
clang -std=gnu11 $CF -fno-sanitize=alignment -O1 -w -ffunction-sections -fdata-sections -I"$t/noinc" -Isrc/qwx test/host/test_stall_qwx.c \
	-no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/test_stall_qwx_c"
ASAN_OPTIONS=detect_leaks=0 "$t/test_stall_qwx_c"
OBJS=$O INC=$t/rekey NOINC=$t/noinc bash test/mutants_stall_qwx.sh
# its memory outlives the kext
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/qwx test/host/test_reserve_qwx.cpp $O -o "$t/test_reserve_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_reserve_qwx"
# a card that interrupts without end (test/host/storm.h: test_hole, test_lost_qwx, test_storm_rtw)
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" test/host/test_storm_rtw.cpp -o "$t/test_storm_rtw"
ASAN_OPTIONS=detect_leaks=0 "$t/test_storm_rtw"
OBJS_MT=$OBJS_MT OBJS_QWX=$O INC=$t/rekey bash test/mutants_storm.sh
# a slot that lost its power: what is kept and when it is written back
bash test/card_back.sh
# all four makers' own sources there: when the card may use the bus
sh test/host/forward.sh "$t/rekey"
OI=$(ls "$t"/rekey/{sha1,hmac,aes,key_wrap,pkcs5_pbkdf2,cmac,sha2,ec_p256_m31,wpa,pmf,sae,fw,iwl_devices,bss_params,amrr,pnvm}.c.o | tr '\n' ' ') OM=$(echo "$t"/rekey/mt-*.o) OQ=$O
for m in "INTEL iwl $OI" "MEDIATEK mt76 $OM" "QUALCOMM qwx $OQ" "REALTEK rtw89"; do
	set -- $m; def=$1 dir=$2; shift 2
	clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -D$def -I"$t/rekey" -Isrc/crypto -Isrc/$dir test/host/test_master.cpp "$@" -o "$t/test_master"
	ASAN_OPTIONS=detect_leaks=0 "$t/test_master"
	case $def in MEDIATEK | QUALCOMM)			# deleted while its thread waits for a silent card; Intel has the same wait to come
		clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -D$def -I"$t/rekey" -Isrc/crypto -Isrc/$dir test/host/test_thread_end.cpp "$@" -o "$t/test_thread_end"
		ASAN_OPTIONS=detect_leaks=0 timeout 300 "$t/test_thread_end" ;;
	esac
	[ $def = REALTEK ] && continue				# which key a received frame was under: test/rtw89 has Realtek's
	# no password and no key stays in memory
	clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -D$def -I"$t/rekey" -Isrc/crypto -Isrc/iwl -Isrc/$dir test/host/test_secrets.cpp "$@" -o "$t/test_secrets"
	ASAN_OPTIONS=detect_leaks=0:detect_stack_use_after_return=0 "$t/test_secrets"
	bash test/mutants_secrets.sh $def $dir "$@"
	clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -D$def -I"$t/rekey" -Isrc/crypto -Isrc/iwl -Isrc/$dir test/host/test_keynum.cpp "$@" -o "$t/test_keynum"
	ASAN_OPTIONS=detect_leaks=0 "$t/test_keynum"
done
# and through qwx.c itself, from the chip's descriptor on
mkdir -p "$t/noinc/libkern"; : > "$t/noinc/libkern/libkern.h"
clang -std=gnu11 $CF -fno-sanitize=alignment -O1 -w -ffunction-sections -fdata-sections -I"$t/noinc" -Isrc/qwx test/host/test_rxkey_qwx.c \
	-no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/test_rxkey_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_rxkey_qwx"
# and the register of the fuse power, with answers that cannot be right
clang -std=gnu11 $CF -fno-sanitize=alignment -O1 -w -ffunction-sections -fdata-sections -I"$t/noinc" -Isrc/qwx test/host/test_fuse_qwx.c \
	-no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/test_fuse_qwx"
ASAN_OPTIONS=detect_leaks=0 "$t/test_fuse_qwx"
# and the places in the rings that the card names, right and wrong ones; and what the card is told when keys are set
for x in ring mhi key; do
	clang -std=gnu11 $CF -fno-sanitize=alignment -O1 -w -ffunction-sections -fdata-sections -I"$t/noinc" -Isrc/qwx test/host/test_${x}_qwx.c \
		-no-pie -Wl,--gc-sections -Wl,--unresolved-symbols=ignore-all -o "$t/test_${x}_qwx"
	ASAN_OPTIONS=detect_leaks=0 "$t/test_${x}_qwx"
done
NOINC=$t/noinc bash test/mutants_ring.sh
# no memory for the Qualcomm card's rings and buffers: each request refused once (qwx_xnu.c: its packets and its memory)
NOINC=$t/noinc bash test/nomem_qwx.sh
OI=$OI OM=$OM OQ=$OQ OR= INC=$t/rekey bash test/mutants_master.sh
# the Bz transport (BE200, BE201) on a made-up chip: start, stop, power loss, no answer, all ones
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/iwl test/host/test_bz.cpp $OI -o "$t/test_bz"
ASAN_OPTIONS=detect_leaks=0 "$t/test_bz"
# faults of the older cards: firmware that dies late in a start, one odd answer to the question for the address
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/iwl test/host/test_intel_faults.cpp $OI -o "$t/test_intel_faults"
ASAN_OPTIONS=detect_leaks=0 "$t/test_intel_faults"
# a wrong answer about the country, on every generation: the card's own channels, one line, and it goes on
clang++ -std=gnu++17 $CF -O1 -w -fno-access-control -I"$t/rekey" -Isrc/crypto -Isrc/iwl test/host/test_country.cpp $OI -o "$t/test_country"
ASAN_OPTIONS=detect_leaks=0 "$t/test_country"
OBJS=$OI INC=$t/rekey bash test/mutants_bz.sh
# the 7000 family: power, firmware, commands held awake, NVM, scan
OBJS=$OI bash test/mutants_7000.sh
# every byte that a card is given has been written by somebody
bash test/unset.sh
# both front ends match the same cards, each Intel one has a row
python3 -I test/test_ids.py
python3 -I test/test_names.py
python3 -I ../AnxWiFi80211/test/test_build_objects.py
