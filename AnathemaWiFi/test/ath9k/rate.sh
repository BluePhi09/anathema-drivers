#!/bin/bash
# host test of the rate choice and the aggregate arithmetic
cd "$(dirname "$0")/../.." || exit 1
O=${O:-$(mktemp -d)}
clang -g -O1 -fsanitize=address,undefined -Wall -Wno-format-extra-args test/ath9k/test_rate.c src/ath9k/ath9k_rate.c -o "$O/test_rate" && "$O/test_rate"
