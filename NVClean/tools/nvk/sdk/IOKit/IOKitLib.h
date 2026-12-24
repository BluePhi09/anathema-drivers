/* IOKit's user side, as far as NVK's backend for AnathemaGPU calls it. Written from the public documentation (names, types and
 * constants), not copied from Apple's SDK. SPDX-License-Identifier: MIT */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef kern_return_t IOReturn;
typedef uint32_t IOOptionBits;
typedef mach_port_t io_object_t, io_service_t, io_iterator_t, io_connect_t, io_registry_entry_t;
#define IO_OBJECT_NULL ((io_object_t)0)
#define kIOMapAnywhere 1u
#define kIOPropertyMatchKey "IOPropertyMatch"
#define AGPU_IORETURN(x) ((IOReturn)(0xe0000000u | (x)))
#define kIOReturnSuccess 0
#define kIOReturnNoMemory AGPU_IORETURN(0x2bd)
#define kIOReturnNoResources AGPU_IORETURN(0x2be)
#define kIOReturnNoDevice AGPU_IORETURN(0x2c0)
#define kIOReturnNotPrivileged AGPU_IORETURN(0x2c1)
#define kIOReturnBadArgument AGPU_IORETURN(0x2c2)
#define kIOReturnExclusiveAccess AGPU_IORETURN(0x2c5)
#define kIOReturnUnsupported AGPU_IORETURN(0x2c7)
#define kIOReturnBusy AGPU_IORETURN(0x2d5)
#define kIOReturnTimeout AGPU_IORETURN(0x2d6)
#define kIOReturnNotReady AGPU_IORETURN(0x2d8)
#define kIOReturnNotAttached AGPU_IORETURN(0x2d9)
#define kIOReturnNotPermitted AGPU_IORETURN(0x2e2)
#define kIOReturnAborted AGPU_IORETURN(0x2eb)
#define kIOReturnNotFound AGPU_IORETURN(0x2f0)
CFMutableDictionaryRef IOServiceMatching(const char *);
CFMutableDictionaryRef IORegistryEntryIDMatching(uint64_t);
kern_return_t IOServiceGetMatchingServices(mach_port_t, CFDictionaryRef, io_iterator_t *);
io_service_t IOServiceGetMatchingService(mach_port_t, CFDictionaryRef);
io_object_t IOIteratorNext(io_iterator_t);
kern_return_t IOObjectRelease(io_object_t);
kern_return_t IORegistryEntryGetRegistryEntryID(io_registry_entry_t, uint64_t *);
kern_return_t IOServiceOpen(io_service_t, task_port_t, uint32_t, io_connect_t *);
kern_return_t IOServiceClose(io_connect_t);
kern_return_t IOConnectCallMethod(mach_port_t, uint32_t, const uint64_t *, uint32_t, const void *, size_t, uint64_t *, uint32_t *, void *, size_t *);
kern_return_t IOConnectMapMemory64(io_connect_t, uint32_t, task_port_t, mach_vm_address_t *, mach_vm_size_t *, IOOptionBits);
kern_return_t IOConnectUnmapMemory64(io_connect_t, uint32_t, task_port_t, mach_vm_address_t);
#ifdef __cplusplus
}
#endif
