// SPDX-License-Identifier: MIT
// A program's own memory for a device: wired for reading and writing for as long as the device may reach it, whatever the
// program does with its mapping meanwhile.
//
// Taken: memory of the calling program that it may write itself and that only the kernel's memory manager stands behind (its
// own, shared memory, an IOSurface). Refused, although the program can write there, too:
//   - a mapped file. The kernel sees by the CPU's page tables that a file's page was changed and checks it again; a device's
//     write passes no page table. And whoever deletes the file waits until its pages are let go. A private mapping counts as
//     one, too, until the program has written all of its pages: then they are its own copies, and taken;
//   - what a driver shows by its physical addresses: its owner's release waits in the same way. And a device's registers.
#pragma once
#include <IOKit/IOMemoryDescriptor.h>
#include <mach/mach_types.h>
#include <mach/vm_region.h>

// Public xnu: osfmk/mach/mach_vm.defs, osfmk/vm/vm_kern_xnu.h, osfmk/x86_64/pmap.h (not all in the SDK's headers)
extern "C" kern_return_t mach_vm_region(vm_map_t, mach_vm_address_t *, mach_vm_size_t *, vm_region_flavor_t, vm_region_info_t,
                                        mach_msg_type_number_t *, mach_port_t *);
extern "C" vm_map_t kernel_map;
extern "C" boolean_t pmap_valid_page(ppnum_t);

// is the page in the memory the machine started with (and not a device's)?
static inline bool anaIsRam(uint64_t phys) { return !(phys >> 39) && pmap_valid_page((ppnum_t)(phys >> 12)); }

// Does all of it have no outside pager? Asked about the kernel's own mapping of md: another thread of the program could change
// what is at the program's addresses between an answer about them and prepare().
static inline bool anaOwnMemory(IOMemoryDescriptor *md)
{
	IOMemoryMap *map = md->createMappingInTask(kernel_task, 0, kIOMapAnywhere | kIOMapReadOnly);
	if (!map) return false;
	mach_vm_address_t at = map->getAddress();
	const mach_vm_address_t end = at + md->getLength();
	bool own = true;
	while (own && at < end) {
		mach_vm_address_t from = at;
		mach_vm_size_t size = 0;
		vm_region_extended_info_data_t info;
		mach_msg_type_number_t count = VM_REGION_EXTENDED_INFO_COUNT;
		mach_port_t object;
		own = !mach_vm_region(kernel_map, &from, &size, VM_REGION_EXTENDED_INFO, (vm_region_info_t)&info, &count, &object) &&
		      from <= at && size && !info.external_pager && info.share_mode != SM_EMPTY;
		at = from + size;
	}
	map->release();
	return own;
}

// *out: wired, to be given back with complete() and release(). task is who opened the connection. macOS lets no program hand a
// connection on; if one ever got to another program all the same, it must not reach into the memory of the first.
static inline IOReturn anaUserMemory(task_t task, uint64_t address, uint64_t size, IOMemoryDescriptor **out)
{
	*out = nullptr;
	if (current_task() != task) return kIOReturnNotPrivileged;
	// Persistent: it takes a reference on the memory at once. So prepare() wires what anaOwnMemory saw, and the memory still has
	// an owner when the program has unmapped it: xnu has one thread for memory without one, and that waits for wired pages.
	IOAddressRange range = {address, size};
	IOMemoryDescriptor *md = IOMemoryDescriptor::withAddressRanges(&range, 1, kIODirectionInOut | kIOMemoryPersistent, task);
	if (!md) return kIOReturnBadArgument;                  // nothing there, or not writable
	IOReturn rc = anaOwnMemory(md) ? md->prepare(kIODirectionInOut) : kIOReturnNotPermitted;
	if (rc != kIOReturnSuccess) {
		md->release();
		return rc == kIOReturnNotPermitted ? rc : kIOReturnBadArgument;
	}
	*out = md;
	return kIOReturnSuccess;
}
