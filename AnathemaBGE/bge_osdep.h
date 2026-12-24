/* AnathemaBGE: the few OpenBSD kernel names that if_bgereg.h, bge.cpp and brgphy.cpp use, mapped onto macOS 27's
 * kernel. Written for Anathema; no OpenBSD code. Register access is plain MMIO on BAR0 (the chips are always memory
 * mapped), PCI configuration space goes through IOPCIDevice from AnathemaBGE.cpp. */
#ifndef ANATHEMA_BGE_OSDEP_H
#define ANATHEMA_BGE_OSDEP_H

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <libkern/OSAtomic.h>
#include <machine/endian.h>
#include <sys/types.h>
#include <sys/errno.h>

typedef uint64_t bus_addr_t;
typedef uintptr_t bus_space_handle_t;
typedef int bus_space_tag_t;
typedef uint64_t bus_size_t;

#ifndef ETHER_ADDR_LEN
#define ETHER_ADDR_LEN          6
#endif
#define ETHER_HDR_LEN           14
#define ETHER_CRC_LEN           4
#define ETHER_MIN_LEN           64
#define ETHER_MAX_LEN           1518
#define ETHER_MAX_DIX_LEN       1536
#define ETHER_VLAN_ENCAP_LEN    4
#define ETHER_ALIGN             2

#define bus_space_read_4(t, h, o)       (*(volatile uint32_t *)((h) + (o)))
#define bus_space_write_4(t, h, o, v)   (*(volatile uint32_t *)((h) + (o)) = (uint32_t)(v))

/* pc is unused; tag is the IOPCIDevice (AnathemaBGE.cpp) */
uint32_t bge_pci_conf_read(void *tag, int reg);
void bge_pci_conf_write(void *tag, int reg, uint32_t val);
#define pci_conf_read(pc, tag, reg)         bge_pci_conf_read(tag, reg)
#define pci_conf_write(pc, tag, reg, val)   bge_pci_conf_write(tag, reg, val)

struct pci_attach_args {
    void *pa_pc;
    void *pa_tag;
    int pa_function;
};

#define DELAY(us)       IODelay(us)
#define delay(us)       IODelay(us)
#define printf          IOLog
#define swap32(x)       OSSwapInt32(x)
#ifndef htons
#define htons(x)        OSSwapHostToBigInt16(x)
#endif
#ifndef ntohl
#define ntohl(x)        OSSwapBigToHostInt32(x)
#endif

#endif
