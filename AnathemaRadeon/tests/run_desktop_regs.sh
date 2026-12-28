#!/bin/bash
# SPDX-License-Identifier: MIT
# Point ASIC_REG at AMD's MIT-licensed asic_reg include tree from Linux v6.12.
# No chip assignment, address-space mapping or hardware access.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
: "${ASIC_REG:?provide the AMD asic_reg include folder}"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test"; rmdir "$tmp"' EXIT
for rev in 3_1_4 3_1_5 3_1_6 3_2_0; do
    hub=2_3_0
    flags=(-DHUB23)
    if [[ "$rev" == 3_2_0 ]]; then hub=3_0_0; flags=(-DHUB30); fi
    "${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -I"$ASIC_REG" "${flags[@]}" \
        -DDCN_OFFSETS="\"dcn/dcn_${rev}_offset.h\"" \
        -DDCN_MASKS="\"dcn/dcn_${rev}_sh_mask.h\"" \
        -DHUB_OFFSETS="\"mmhub/mmhub_${hub}_offset.h\"" \
        "$here/desktop_regs.c" -o "$tmp/test"
    "$tmp/test"
    echo "DCN $rev and MMHUB $hub guard register layout passed"
done
