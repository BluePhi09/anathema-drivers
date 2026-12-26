# sourced by the Wi-Fi kexts' build.sh: the backend for Qualcomm's QCA6164, QCA6174 and QCA9377 (uses their cc1, cxx1, F, SRC, B, O).
# Its firmware is never in the kext: read from the installed system.
# The station code and the IOKit side are rtw89's sources, compiled here under other names (ath10k_names.h)
RF=$F
F="$RF -I$SRC -include $SRC/ath10k/ath10k_names.h"
printf '#include "rtw89/rtw89_xnu.h"\nconst struct rtw89_fw_image rtw89_fw_images[] = { { nullptr, nullptr, 0 } };\n' > "$B/ath10k_fw_table.cpp"
cxx1 "$B/ath10k_fw_table.cpp" a10_fw_table
F="$F -DRTW_XNU_CHIP_H=\"../ath10k/ath10k_xnu_chip.h\""
cxx1 $SRC/rtw89/rtw89_xnu.cpp a10_xnu
cxx1 $SRC/ath10k/Ath10kBackend.cpp a10_backend
# (as ../rtw88/build.inc: our stand-ins before the SDK's headers, warnings about the driver's text off, 16 KB of stack)
GF="$RF -std=gnu11 -fno-strict-aliasing -Wno-everything -Werror=implicit-function-declaration -Werror=int-conversion -Werror=incompatible-pointer-types
 -Wframe-larger-than=2048 -Werror=frame-larger-than"
F="-I$SRC/rtw89/include $GF -include $SRC/ath10k/ath10k_names.h"
cc1 $SRC/rtw89/rtw89_lnx.c a10_rtw89_lnx; cc1 $SRC/ath10k/ath10k_sta.c a10_sta
F="-I$SRC/ath10k/include -I$SRC/rtw89/include -I$SRC/ath10k/athk/ath10k $GF -include $SRC/ath10k/ath10k_80211.h"
for c in core pci ce bmi hw htc htt htt_rx htt_tx txrx wmi wmi-tlv mac p2p swap; do cc1 $SRC/ath10k/athk/ath10k/$c.c a10_$c; done
cc1 $SRC/ath10k/athk/regd.c a10_regd; cc1 $SRC/ath10k/ath10k_os.c a10_os; cc1 $SRC/ath10k/ath10k_card.c a10_card
F="$F -DATH10K_EXTRA_C"; cc1 $SRC/ath10k/ath10k_mac.c a10_mac80211_calls
F=$RF
