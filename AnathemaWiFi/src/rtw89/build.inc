# sourced by the Wi-Fi kexts' build.sh when RTW89_FW_DIR is set: the Realtek RTL8852CE/8852AE backend's objects (uses their cc1,
# cxx1, F, SRC, B, O). RTW89_FW_DIR has linux-firmware's rtw8852c_fw-2.bin, rtw8852a_fw-1.bin or both (fetch_firmware_rtw89.py puts it in a directory);
# a kext built here carries it, so hand it out only with LICENCE.rtlwifi_firmware.txt and linux/LICENSE.BSD-3-Clause
if [ "$RTW89_FW_DIR" = none ]; then   # WIFI_FW=files
	printf '#include "rtw89/rtw89_xnu.h"\nconst struct rtw89_fw_image rtw89_fw_images[] = { { nullptr, nullptr, 0 } };\n' > "$B/rtw89_fw_table.cpp"
else python3 -I $SRC/rtw89/fw_blob.py "$RTW89_FW_DIR" "$B"; cc1 "$B/rtw89_fw_blob.S" r_fw_blob; fi
RF=$F
# (our stand-ins for <linux/...> and <net/...> before the SDK's; the warnings are about Realtek's text, not ours to change, and the
# SDK turns more of them on.
# A kernel thread has 16 KB of stack)
F="-I$SRC/rtw89/include $F -std=gnu11 -fno-strict-aliasing -Wframe-larger-than=2048 -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-const-variable
 -Wno-conversion -Wno-shadow -Wno-conditional-uninitialized -Wno-address-of-packed-member -Wno-gnu-variable-sized-type-not-at-end -Wno-missing-braces -Wno-initializer-overrides"
for c in util cam efuse regd sar ps chan ser core mac80211 mac phy fw coex pci rtw8852c rtw8852ce rtw8852c_rfk rtw8852c_rfk_table rtw8852c_table \
	rtw8852a rtw8852ae rtw8852a_rfk rtw8852a_rfk_table rtw8852a_table; do
	cc1 $SRC/rtw89/linux/$c.c r_$c
done
for c in rtw89_lnx rtw89_sta rtw89_acpi rtw89_watch; do cc1 $SRC/rtw89/$c.c r_$c; done
F="$RF -I$SRC"
cxx1 "$B/rtw89_fw_table.cpp" r_fw_table
cxx1 $SRC/rtw89/rtw89_xnu.cpp r_xnu
cxx1 $SRC/rtw89/Rtw89Backend.cpp r_backend
F=$RF
