/* AnathemaIGC: what OpenBSD's igc shared code (igc/) takes from the OpenBSD kernel, in macOS kernel terms.
 * igc/igc_hw.h includes this in place of its OpenBSD system headers. */
#ifndef ANATHEMA_IGC_OSDEP_H
#define ANATHEMA_IGC_OSDEP_H

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <sys/types.h>
#include <libkern/libkern.h>
#include <IOKit/IOLib.h>

#define ETHER_ADDR_LEN      6
#define ETHER_MAX_LEN       1518
#define ETHERTYPE_VLAN      0x8100
#define PCI_MAPREG_START    0x10

/* the PCI product IDs igc_set_mac_type() knows, as in OpenBSD's pcidevs.h */
#define PCI_PRODUCT_INTEL_I225_IT        0x0d9f
#define PCI_PRODUCT_INTEL_I226_LM        0x125b
#define PCI_PRODUCT_INTEL_I226_V         0x125c
#define PCI_PRODUCT_INTEL_I226_IT        0x125d
#define PCI_PRODUCT_INTEL_I221_V         0x125e
#define PCI_PRODUCT_INTEL_I226_BLANK_NVM 0x125f
#define PCI_PRODUCT_INTEL_I225_LM        0x15f2
#define PCI_PRODUCT_INTEL_I225_V         0x15f3
#define PCI_PRODUCT_INTEL_I220_V         0x15f7
#define PCI_PRODUCT_INTEL_I225_I         0x15f8
#define PCI_PRODUCT_INTEL_I225_BLANK_NVM 0x15fd
#define PCI_PRODUCT_INTEL_I225_K         0x3100
#define PCI_PRODUCT_INTEL_I225_K2        0x3101
#define PCI_PRODUCT_INTEL_I226_K         0x3102
#define PCI_PRODUCT_INTEL_I225_LMVP      0x5502
#define PCI_PRODUCT_INTEL_I226_LMVP      0x5503

/* busy wait, as OpenBSD's DELAY() */
#define DELAY(us)           IODelay(us)

#endif
