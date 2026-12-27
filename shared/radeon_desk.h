// What AnathemaRadeon (3D), AnathemaFB (screen) and AnathemaGA (accelerator) say to each other about one Radeon: properties on its PCI device.
#pragma once
#include <stdint.h>
// OSData RadeonScreens: memory nobody but the display pipe draws in, set aside while AnathemaRadeon started and found the picture unharmed after
// it. There only while that holds: without it AnathemaFB doesn't move the screen away from the firmware's memory.
#define kRadeonScreensKey "AnathemaRadeonScreens"
#define kRadeonGPUKey "AnathemaRadeonGPU"          // programs may use the 3D side (radeonapps=1)
#define kRadeonDeskWait "AnathemaRadeonWait"       // true: that isn't decided yet, WindowServer's open waits (as with intel_desk.h)
struct RadeonScreens { uint64_t off, room; uint32_t n, version; };       // offsets from the start of the card's memory
static const uint32_t kRadeonScreensVersion = 1;
static inline bool radeonPanelChip(uint16_t vendor, uint16_t device) { return vendor == 0x1002 && device == 0x1638; }     // Cezanne: DCN 2.1
