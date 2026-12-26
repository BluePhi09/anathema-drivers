# sourced by the Wi-Fi kexts' build.sh: the backend for Atheros's AR9300 family (uses their cc1, cxx1, F, SRC, B, O). No firmware.
# The station code and the IOKit side are rtw89's sources, compiled here under other names (ath9k_names.h)
RF=$F
F="$RF -I$SRC -include $SRC/ath9k/ath9k_names.h"
printf '#include "rtw89/rtw89_xnu.h"\nconst struct rtw89_fw_image rtw89_fw_images[] = { { nullptr, nullptr, 0 } };\n' > "$B/ath9k_fw_table.cpp"
cxx1 "$B/ath9k_fw_table.cpp" k_fw_table
F="$F -DRTW_XNU_CHIP_H=\"../ath9k/ath9k_xnu_chip.h\""
cxx1 $SRC/rtw89/rtw89_xnu.cpp k_xnu
cxx1 $SRC/ath9k/Ath9kBackend.cpp k_backend
# (as ../rtw88/build.inc: our stand-ins before the SDK's headers, 16 KB of stack)
GF="$RF -std=gnu11 -fno-strict-aliasing -Wframe-larger-than=2048 -Wno-unused-variable -Wno-missing-braces -Wno-initializer-overrides"
F="-I$SRC/rtw89/include $GF -include $SRC/ath9k/ath9k_names.h"
cc1 $SRC/rtw89/rtw89_lnx.c k_rtw89_lnx; cc1 $SRC/ath9k/ath9k_sta.c k_sta; cc1 $SRC/ath9k/ath9k_drv.c k_drv
F="$GF -I$SRC/ath9k"
cc1 $SRC/ath9k/ath9k_rate.c k_rate
# FreeBSD's hardware layer, without what only other chips, tests and Bluetooth coexistence need. Warnings about its text are off (-w would
# silence the stack limit too); its largest frame, 2200 bytes, is the reading of the calibration, once while attaching
F="$F -I$SRC/ath9k/hal -I$SRC/ath9k/hal/ar9300 -Wno-everything -Werror=implicit-function-declaration -Wframe-larger-than=2304 -Werror=frame-larger-than"
cc1 $SRC/ath9k/ath9k_hal_glue.c k_glue
for c in $SRC/ath9k/hal/ah.c $SRC/ath9k/hal/ah_regdomain.c $SRC/ath9k/hal/ar9300/*.c; do
	case $c in *_sim.c|*tx99*|*raw_adc*|*txbf*|*_mci.c|*_aic.c|*spectral*|*_radar.c|*_paprd.c) ;; *) n=${c##*/}; cc1 $c k_${n%.c} ;; esac
done
F=$RF
