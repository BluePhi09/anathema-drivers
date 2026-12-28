#!/bin/bash
# SPDX-License-Identifier: MIT
set -euo pipefail
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -f "$tmp/test"; rmdir "$tmp"' EXIT
for test in test_edp_aux test_radeon_bl test_mst test_mst_aux; do
    "${CXX:-c++}" -std=gnu++17 -Wall -Wextra -Werror "$test.cpp" -o "$tmp/test"
    "$tmp/test"
done
