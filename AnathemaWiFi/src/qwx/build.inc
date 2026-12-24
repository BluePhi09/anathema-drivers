# sourced by the Wi-Fi kexts' build.sh when QWX_FW_DIR is set: the Qualcomm backend's objects (uses their cc1, cxx1,
# SRC, B, O). QWX_CHIPS="wcn6855" leaves the other chip's firmware out (the two are 17 MB).
# qwx.c and if_qwx_pci.c are OpenBSD's text: its unused variables are not ours to warn about, nor is a kernel stack
# frame of its size (checked by -Wframe-larger-than)
python3 -I $SRC/qwx/fw_blob.py "$QWX_FW_DIR" "$B" ${QWX_CHIPS:-}
QF=$F
F="$F -I$SRC/qwx -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-const-variable -Wno-address-of-packed-member -Wframe-larger-than=4096"
for c in qwx if_qwx_pci qwx_xnu; do cc1 $SRC/qwx/$c.c q_$c; done
cc1 $B/qwx_fw_table.c q_fw_table
cc1 $B/qwx_fw_blob.S q_fw_blob
cxx1 $SRC/qwx/QwxBackend.cpp q_backend
F=$QF
