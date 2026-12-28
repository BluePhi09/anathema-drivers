// The name macOS shows for a graphics card (System Information, About This Mac): the PCI device's "model".
#ifndef ANATHEMA_GPU_NAME_H
#define ANATHEMA_GPU_NAME_H
#include "gpu_names_table.h"

#define AN_GPU_NAME_ANY_REV 0x100

static inline const char *anGPUNameEntry(uint32_t id, uint16_t rev) {
    size_t low = 0, high = sizeof anGPUNames / sizeof *anGPUNames;
    while (low < high) {
        size_t mid = (low + high) / 2;
        const AnGPUName &e = anGPUNames[mid];
        if (e.id == id && e.rev == rev) return anGPUNameText + e.name;
        if (e.id < id || (e.id == id && e.rev < rev)) low = mid + 1; else high = mid;
    }
    return 0;
}

// Writes the card's name into `out`: from the table, or "Intel Graphics (8086:0412)".
static inline void anGPUName(uint16_t vendor, uint16_t device, uint8_t revision, char *out, size_t size) {
    uint32_t id = (uint32_t)vendor << 16 | device;
    const char *name = anGPUNameEntry(id, revision);
    if (!name) name = anGPUNameEntry(id, AN_GPU_NAME_ANY_REV);
    if (name) { snprintf(out, size, "%s", name); return; }
    const char *maker = vendor == 0x8086 ? "Intel " : vendor == 0x10de ? "NVIDIA " : vendor == 0x1002 ? "AMD " : "";
    snprintf(out, size, "%sGraphics (%04x:%04x)", maker, vendor, device);
}
#endif
