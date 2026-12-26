// Reads the calling program's memory (AnathemaVirtGPU's command streams and lists, virtgpu3d.cpp); checked on the build machine by
// user_copy_test.cpp. SPDX-License-Identifier: MIT
//
// Through the program's own mapping: an IOMemoryDescriptor's readBytes copies by physical address through the kernel's map of
// physical memory, which ends a little behind the RAM, and the address may be one of a host blob (device memory, far above it).
// So it has to be the program itself that calls, not one it gave its connection to.
#pragma once
#include <stdint.h>

static inline IOReturn vgFromUser(task_t task, uint64_t addr, void *dst, uint64_t len)
{
	if (!len) return kIOReturnSuccess;
	if (current_task() != task) return kIOReturnNotPrivileged;
	if (addr + len < addr) return kIOReturnVMError;
	return copyin((user_addr_t)addr, dst, (vm_size_t)len) ? kIOReturnVMError : kIOReturnSuccess;
}
