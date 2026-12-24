/* Copyright (c) 2026 the Anathema project. SPDX-License-Identifier: BSD-3-Clause */
/* stand-in when the Intel backend is not compiled in (NO_INTEL=1) */
#include "wifi_backend.h"
anxwifi::WiFiBackend *anxwifi_intel_create(IOService *, void *, anxwifi::WiFiBackendClient *) { return nullptr; }
