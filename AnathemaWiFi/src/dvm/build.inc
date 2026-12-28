# sourced by the Wi-Fi kexts' build.sh: the backend for Intel's Wireless-N 105, 2230 and 6235 (uses their cc1, cxx1, F, SRC, B, O).
# Its firmware is never in the kext: read from the installed system.
# The station code and the IOKit side are rtw89's sources, compiled here under other names (dvm_names.h)
RF=$F
cc1 $SRC/dvm/dvm_ccmp.c dv_ccmp
F="$RF -I$SRC -include $SRC/dvm/dvm_names.h"
printf '#include "rtw89/rtw89_xnu.h"\nconst struct rtw89_fw_image rtw89_fw_images[] = { { nullptr, nullptr, 0 } };\n' > "$B/dvm_fw_table.cpp"
cxx1 "$B/dvm_fw_table.cpp" dv_fw_table
F="$F -DRTW_XNU_CHIP_H=\"../dvm/dvm_xnu_chip.h\""
cxx1 $SRC/rtw89/rtw89_xnu.cpp dv_xnu
cxx1 $SRC/dvm/DvmBackend.cpp dv_backend
# (as ../ath9k/build.inc: our stand-ins before the SDK's headers, 16 KB of stack)
GF="$RF -std=gnu11 -fno-strict-aliasing -Wframe-larger-than=2048 -Werror=frame-larger-than -Wno-unused-variable -Wno-missing-braces -Wno-initializer-overrides"
F="-I$SRC/rtw89/include $GF -I$SRC -include $SRC/dvm/dvm_names.h"
cc1 $SRC/rtw89/rtw89_lnx.c dv_rtw89_lnx; cc1 $SRC/dvm/dvm_sta.c dv_sta; cc1 $SRC/dvm/dvm_drv.c dv_drv; cc1 $SRC/dvm/dvm_hw.c dv_hw
F="$GF -I$SRC/ath9k -include $SRC/dvm/dvm_names.h"
cc1 $SRC/ath9k/ath9k_rate.c dv_rate
F=$RF
