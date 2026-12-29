#!/bin/bash
# builds AnxWiFi80211.kext (x86_64): the clean-room IO80211 front end (this directory) + the mock backend + the Intel
# backend (AX200, AX201/AX101/AX203; compiled from ../AnathemaWiFi/src, unmodified). Run through tools/m27/kext/portable/build.sh on Linux:
#   bash tools/m27/kext/portable/build.sh tools/m27/kext/AnxWiFi80211
#   IWL_FW_DIR=dir with the Intel firmware files (default /usr/lib/firmware), or IWL_FW=one file: as
#   ../AnathemaWiFi/build.sh; embedded in the local build only.
#   WIFI7=1 embeds the BE200's and BE201's files too, as there; WIFI7000=1 the 7260 family's.
#   NO_INTEL=1 omits Intel. Without optional backends the mock is all that remains.
set -e
cd "$(dirname "$0")"
IMPL=.; INTEL=${ANX_INTEL_SRC:-../AnathemaWiFi}  # step 70 builds a copy of this directory, so it names the real one
B=build; rm -rf "$B"; mkdir -p "$B/gen"
python3 -I $IMPL/tools/gen_abi.py $IMPL/abi "$B/gen"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-pointer-sign -Wno-unused-function"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -Wno-unused-private-field -Wno-overloaded-virtual"
INC="-I$IMPL/include -I$B/gen -I$INTEL/include"
O=
cc1() { clang $F -I$INTEL/src/crypto -I$INTEL/src/iwl -c "$1" -o "$B/$2.o"; O="$O $B/$2.o"; }
cxx1() { clang++ $F $CXX $INC -I$INTEL/src/crypto -I$INTEL/src/iwl -c "$1" -o "$B/$2.o"; O="$O $B/$2.o"; }
cxx1 $IMPL/src/AnxWiFiController.cpp controller
cxx1 $IMPL/src/AnxStaInterface.cpp iface
cxx1 $B/gen/anx_infra_thunks.cpp thunks
cxx1 $IMPL/src/MockBackend.cpp mock
if [ -z "${NO_INTEL:-}" ]; then
	FWS=()
	# WIFI_FW=files: as ../AnathemaWiFi/build.sh
	if [ "${WIFI_FW:-}" = files ]; then MT76_FW_DIR=none; RTW89_FW_DIR=none; RTW88_FW_DIR=none; QWX_FW_DIR=none
	elif [ -n "${IWL_FW:-}" ]; then FWS=("$IWL_FW")
	else for n in $(python3 -I $INTEL/src/iwl/fw_blob.py --names; [ -z "${WIFI7:-}" ] || python3 -I $INTEL/src/iwl/fw_blob.py --names-wifi7; [ -z "${WIFI7000:-}" ] || python3 -I $INTEL/src/iwl/fw_blob.py --names-7000); do
		for c in "${IWL_FW_DIR:-/usr/lib/firmware}/$n" "${IWL_FW_DIR:-/usr/lib/firmware}/$n.zst"; do [ -f "$c" ] && { FWS+=("$c"); break; }; done
	done; fi
	[ "${WIFI_FW:-}" = files ] || { [ ${#FWS[@]} -gt 0 ] && [ -f "${FWS[0]}" ]; } || { echo "no Intel firmware (set IWL_FW_DIR or IWL_FW, or NO_INTEL=1)" >&2; exit 1; }
	python3 -I $INTEL/src/iwl/fw_blob.py "$B/fw_blob.c" "${FWS[@]}"
fi
# All selected hardware backends need the station helpers, including the BSS parser under iwl/.
if [ -z "${NO_INTEL:-}" ] || [ -n "${QWX_FW_DIR:-}${MT76_FW_DIR:-}${RTW89_FW_DIR:-}${RTW88_FW_DIR:-}" ]; then
	for c in sha1 hmac aes ccmp key_wrap pkcs5_pbkdf2 cmac sha2 ec_p256_m31; do cc1 $INTEL/src/crypto/$c.c c_$c; done
	cc1 $INTEL/src/wpa/wpa.c wpa
	cc1 $INTEL/src/wpa/pmf.c pmf
	cc1 $INTEL/src/wpa/sae.c sae
	if [ -z "${NO_INTEL:-}" ]; then
		cc1 $INTEL/src/iwl/fw.c fw
		cc1 $INTEL/src/iwl/iwl_devices.c devices
	fi
	cc1 $INTEL/src/iwl/bss_params.c bssparams
fi
if [ -z "${NO_INTEL:-}" ]; then
	cc1 $INTEL/src/iwl/gen3/pnvm.c pnvm
	cc1 $INTEL/src/iwl/amrr.c amrr
	cc1 $B/fw_blob.c fw_blob
	cxx1 $INTEL/src/iwl/IwlBackend.cpp intel_backend
else
	cxx1 $IMPL/src/no_intel.cpp no_intel
fi
# QWX_FW_DIR=dir: the Qualcomm backend too (WCN6855, QCA6390), see ../AnathemaWiFi/build.sh
HAVE=; SRC=$INTEL/src
python3 -I $INTEL/../shared/fw_pins.py $B/fw_pins.c AnxWiFi80211; F0=$F; F="$F -I$INTEL/../shared"
cc1 $B/fw_pins.c fw_pins; cc1 $INTEL/../shared/fw_check.c fw_check; cxx1 $INTEL/../shared/fw_file.cpp fw_file; F=$F0
[ -z "${QWX_FW_DIR:-}" ] || { . $SRC/qwx/build.inc; HAVE=-DANX_HAVE_QWX; }
[ -z "${MT76_FW_DIR:-}" ] || { . $SRC/mt76/build.inc; HAVE="$HAVE -DANX_HAVE_MT76"; }
# RTW89_FW_DIR=dir with fetch_firmware_rtw89.py's files: Realtek RTL8852CE, RTL8852AE
[ -z "${RTW89_FW_DIR:-}" ] || { . $SRC/rtw89/build.inc; HAVE="$HAVE -DANX_HAVE_RTW89"; }
# RTW88_FW_DIR=dir with linux-firmware's rtw88/*_fw.bin, unpacked: RTL8821CE, 8822BE, 8822CE, 8723DE
[ -z "${RTW88_FW_DIR:-}" ] || { . $SRC/rtw88/build.inc; HAVE="$HAVE -DANX_HAVE_RTW88"; }
# Atheros AR9380, 9485, 9580, 9462, QCA9565, AR1111: no firmware, always in
[ -n "${NO_INTEL:-}" ] || { . $SRC/ath9k/build.inc; HAVE="$HAVE -DANX_HAVE_ATH9K"; }
# Qualcomm QCA6164, 6174, 9377: their firmware always from the disk
[ -n "${NO_INTEL:-}" ] || { . $SRC/ath10k/build.inc; HAVE="$HAVE -DANX_HAVE_ATH10K"; }
# Intel Wireless-N 105, 2230, 6235: their firmware always from the disk
[ -n "${NO_INTEL:-}" ] || { . $SRC/dvm/build.inc; HAVE="$HAVE -DANX_HAVE_DVM"; }
CXX="$CXX $HAVE"; cxx1 $SRC/backend_select.cpp select
cc1 info.c info
cc1 kmod_glue.c glue
# our vtables must match the abi tables slot for slot, or the family calls the wrong method (needs llvm-nm/llvm-objdump)
if command -v llvm-nm >/dev/null && command -v llvm-objdump >/dev/null; then
	python3 -I tools/vtcheck.py "$B/controller.o" AnxWiFiController abi/IO80211Controller.vtable.tsv
	python3 -I tools/vtcheck.py "$B/iface.o" AnxStaInterface abi/IO80211InfraProtocol.vtable.tsv
else echo "llvm-nm/llvm-objdump not found: vtable check skipped" >&2; fi
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic $O -o "$B/AnxWiFi80211"
rm -rf AnxWiFi80211.kext && mkdir -p AnxWiFi80211.kext/Contents/MacOS
cp Info.plist AnxWiFi80211.kext/Contents/ && cp "$B/AnxWiFi80211" AnxWiFi80211.kext/Contents/MacOS/
