# sourced by the Wi-Fi kexts' build.sh when MT76_FW_DIR is set: the MediaTek backend's objects (uses their cc1, cxx1,
# F, SRC, B, O). MT76_FW_DIR has linux-firmware's WIFI_*.bin[.zst] (fetch_firmware_mt76.py puts them in a directory);
# a kext built here carries them, so hand it out only with MediaTek's LICENCE.mediatek
if [ "$MT76_FW_DIR" = none ]; then   # WIFI_FW=files
	printf '#include "mt76_fw_images.h"\nconst struct anx_mt76_fw_image anx_mt76_fw_images[] = { { 0, 0, 0 } };\nconst unsigned int anx_mt76_fw_image_count = 0;\n' > "$B/mt76_fw_blob.c"
else python3 -I $SRC/mt76/fw_blob.py "$MT76_FW_DIR" "$B/mt76_fw_blob.c"; fi
MF=$F
F="$F -I$SRC/mt76"
cc1 $SRC/mt76/mt76_fw.c mt76_fw
cc1 $SRC/mt76/mt76_air.c mt76_air
cc1 "$B/mt76_fw_blob.c" mt76_fw_blob
cxx1 $SRC/mt76/Mt76Backend.cpp mt76_backend
F=$MF
