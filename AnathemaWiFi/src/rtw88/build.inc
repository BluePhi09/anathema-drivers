# sourced by the Wi-Fi kexts' build.sh when RTW88_FW_DIR is set: the backend for Realtek's Wi-Fi 5 cards (uses their cc1, cxx1, F, SRC,
# B, O). RTW88_FW_DIR has linux-firmware's rtw88/rtw8821c_fw.bin and its like, unpacked, or is "none" (WIFI_FW=files); a kext built with
# them carries them, so hand it out only with LICENCE.rtlwifi_firmware.txt and linux/LICENSE.BSD-3-Clause.
# The station code and the IOKit side are rtw89's sources, compiled here under other names (rtw88_names.h)
RF=$F
F="$RF -I$SRC -include $SRC/rtw88/rtw88_names.h"
if [ "$RTW88_FW_DIR" = none ]; then
	printf '#include "rtw89/rtw89_xnu.h"\nconst struct rtw89_fw_image rtw89_fw_images[] = { { nullptr, nullptr, 0 } };\n' > "$B/rtw88_fw_table.cpp"
else python3 -I $SRC/rtw88/fw_blob.py "$RTW88_FW_DIR" "$B"; F=$RF; cc1 "$B/rtw88_fw_blob.S" s_fw_blob; F="$RF -I$SRC -include $SRC/rtw88/rtw88_names.h"; fi
cxx1 "$B/rtw88_fw_table.cpp" s_fw_table
F="$F -DRTW_XNU_CHIP_H=\"../rtw88/rtw88_xnu_chip.h\""
cxx1 $SRC/rtw89/rtw89_xnu.cpp s_xnu
cxx1 $SRC/rtw88/Rtw88Backend.cpp s_backend
# (as ../rtw89/build.inc: our stand-ins before the SDK's headers, warnings about Realtek's text off, 16 KB of stack)
GF="$RF -std=gnu11 -fno-strict-aliasing -Wframe-larger-than=2048 -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-const-variable
 -Wno-conversion -Wno-shadow -Wno-conditional-uninitialized -Wno-address-of-packed-member -Wno-gnu-variable-sized-type-not-at-end -Wno-missing-braces -Wno-initializer-overrides"
F="-I$SRC/rtw89/include $GF -include $SRC/rtw88/rtw88_names.h"
cc1 $SRC/rtw89/rtw89_lnx.c s_rtw89_lnx; cc1 $SRC/rtw88/rtw88_sta.c s_sta
F="-I$SRC/rtw88/include -I$SRC/rtw89/include $GF -include $SRC/rtw88/rtw88_80211.h"
for c in main mac80211 mac phy fw efuse regd sar coex ps rx tx sec bf util pci rtw8723x rtw8723b rtw8723b_table rtw8723d rtw8723d_table rtw8821c rtw8821c_table rtw8822b rtw8822b_table \
	rtw8822c rtw8822c_table; do cc1 $SRC/rtw88/linux/$c.c s_$c; done
cc1 $SRC/rtw88/rtw88_card.c s_card
F="$F -DRTW88_EXTRA_C"; cc1 $SRC/rtw88/rtw88_mac.c s_mac80211_calls
F=$RF
