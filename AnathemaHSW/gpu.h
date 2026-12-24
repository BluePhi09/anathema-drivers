// SPDX-License-Identifier: MIT
#pragma once
#include <IOKit/IOService.h>
extern bool hswByDefault;                       // the desktop is drawn on this chip without a boot argument (intel_desk.h)
uint64_t hswClientLevel(void);                  // HSW_CLIENT_*, from anhswclient or the default; 0: nobody
IOService *hswGpuPublish(IOService *owner, bool works);             // gpu.cpp; nullptr at level 0
void hswGpuGone(IOService *g);
