/* Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
#pragma once
#include <stdint.h>
#include <stdbool.h>
bool dvm_ccmp_open(const uint8_t key[16], uint8_t *frame, uint32_t len);	/* in place, header to check sum; false: not under this key, or changed */
