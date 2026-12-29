#!/bin/bash
# builds AnathemaWiFi.kext (x86_64): the Ethernet front end plus the Intel backend, the WPA2 logic and the OpenBSD
# crypto, with the firmware embedded. Run through tools/m27/kext/portable/build.sh on Linux (clang + anathema-kextld).
#   IWL_FW_DIR=dir with the firmware files (src/iwl/fw_blob.py --names; .ucode or .ucode.zst): every one found is
#   embedded, and the backend picks the one for the chip it finds. Default /usr/lib/firmware.
#   IWL_FW=path embeds that one file only (e.g. iwlwifi-cc-a0-77.ucode for an AX200-only build).
#   WIFI7=1 embeds the files of the BE200 and BE201 too (fw_blob.py --names-wifi7; WIFI7000=1 the 7260 family's); the driver takes these cards with the
#   boot argument anxwifi7=1 only.
# The firmware is Intel's (redistributable under its own licence, linux-firmware); it is embedded in the local build
# only and is never committed.
set -e
cd "$(dirname "$0")"
SRC=src
B=build; rm -rf "$B"; mkdir -p "$B"
# WIFI_FW=files: no firmware in the kext, and all four makers' drivers: the files are read from the installed system
FWS=()
if [ "${WIFI_FW:-}" = files ]; then QWX_FW_DIR=none; MT76_FW_DIR=none; RTW89_FW_DIR=none; RTW88_FW_DIR=none
elif [ -n "${IWL_FW:-}" ]; then FWS=("$IWL_FW")
else for n in $(python3 -I $SRC/iwl/fw_blob.py --names; [ -z "${WIFI7:-}" ] || python3 -I $SRC/iwl/fw_blob.py --names-wifi7; [ -z "${WIFI7000:-}" ] || python3 -I $SRC/iwl/fw_blob.py --names-7000); do
	for c in "${IWL_FW_DIR:-/usr/lib/firmware}/$n" "${IWL_FW_DIR:-/usr/lib/firmware}/$n.zst"; do [ -f "$c" ] && { FWS+=("$c"); break; }; done
done; fi
[ "${WIFI_FW:-}" = files ] || { [ ${#FWS[@]} -gt 0 ] && [ -f "${FWS[0]}" ]; } || { echo "no Intel firmware (set IWL_FW_DIR or IWL_FW)" >&2; exit 1; }
python3 -I $SRC/iwl/fw_blob.py "$B/fw_blob.c" "${FWS[@]}"
SDK=$(xcrun --sdk macosx --show-sdk-path); H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
F="-arch x86_64 -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-pointer-sign -Wno-unused-function"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -Wno-unused-parameter -Wno-deprecated-declarations -Wno-inconsistent-missing-override -Wno-unused-private-field"
O=
cc1() { clang $F -I$SRC/crypto -I$SRC/iwl -c "$1" -o "$B/$2.o"; O="$O $B/$2.o"; }
cxx1() { clang++ $F $CXX -I$SRC/crypto -I$SRC/iwl -c "$1" -o "$B/$2.o"; O="$O $B/$2.o"; }
for c in sha1 hmac aes ccmp key_wrap pkcs5_pbkdf2 cmac sha2 ec_p256_m31; do cc1 $SRC/crypto/$c.c c_$c; done
cc1 $SRC/wpa/wpa.c wpa
cc1 $SRC/wpa/pmf.c pmf
cc1 $SRC/wpa/sae.c sae
cc1 $SRC/iwl/fw.c fw
cc1 $SRC/iwl/iwl_devices.c devices
cc1 $SRC/iwl/bss_params.c bssparams
cc1 $SRC/iwl/gen3/pnvm.c pnvm
cc1 $SRC/iwl/amrr.c amrr
cc1 $B/fw_blob.c fw_blob
python3 -I ../shared/fw_pins.py $B/fw_pins.c AnathemaWiFi; F0=$F; F="$F -I../shared"
cc1 $B/fw_pins.c fw_pins; cc1 ../shared/fw_check.c fw_check; cxx1 ../shared/fw_file.cpp fw_file; F=$F0
cxx1 $SRC/iwl/IwlBackend.cpp backend
# QWX_FW_DIR=dir: the Qualcomm backend too (WCN6855, QCA6390), with the firmware fetch_firmware_ath11k.py put there
HAVE=
[ -z "${QWX_FW_DIR:-}" ] || { . $SRC/qwx/build.inc; HAVE=-DANX_HAVE_QWX; }
# MT76_FW_DIR=dir with fetch_firmware_mt76.py's files: MediaTek MT7921 and MT7922
[ -z "${MT76_FW_DIR:-}" ] || { . $SRC/mt76/build.inc; HAVE="$HAVE -DANX_HAVE_MT76"; }
# RTW89_FW_DIR=dir with fetch_firmware_rtw89.py's files: Realtek RTL8852CE, RTL8852AE
[ -z "${RTW89_FW_DIR:-}" ] || { . $SRC/rtw89/build.inc; HAVE="$HAVE -DANX_HAVE_RTW89"; }
# RTW88_FW_DIR=dir with linux-firmware's rtw88/*_fw.bin, unpacked: RTL8821CE, 8822BE, 8822CE, 8723DE
[ -z "${RTW88_FW_DIR:-}" ] || { . $SRC/rtw88/build.inc; HAVE="$HAVE -DANX_HAVE_RTW88"; }
# Atheros AR9380, 9485, 9580, 9462, QCA9565, AR1111: no firmware, always in
. $SRC/ath9k/build.inc; HAVE="$HAVE -DANX_HAVE_ATH9K"
# Qualcomm QCA6164, 6174, 9377: always in, their firmware always from the disk
. $SRC/ath10k/build.inc; HAVE="$HAVE -DANX_HAVE_ATH10K"
# Intel Wireless-N 105, 2230, 6235: always in, their firmware always from the disk
. $SRC/dvm/build.inc; HAVE="$HAVE -DANX_HAVE_DVM"
CXX="$CXX $HAVE"; cxx1 $SRC/backend_select.cpp select
cxx1 AnathemaWiFi.cpp frontend
cc1 anx_sysctl.c sysctl
cc1 info.c info
cc1 kmod_glue.c glue
clang++ -arch x86_64 -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic $O -o "$B/AnathemaWiFi"
rm -rf AnathemaWiFi.kext && mkdir -p AnathemaWiFi.kext/Contents/MacOS
cp Info.plist AnathemaWiFi.kext/Contents/ && cp "$B/AnathemaWiFi" AnathemaWiFi.kext/Contents/MacOS/
