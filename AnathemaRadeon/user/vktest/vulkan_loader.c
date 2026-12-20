// SPDX-License-Identifier: MIT
/* libvulkan.1.dylib for a machine with one driver: programs that load "the Vulkan loader" (Anathema's Metal layer looks
 * for /Library/Anathema/Vulkan/lib/libvulkan.1.dylib) get RADV's own entry points. No layers, no second driver. */
#include <dlfcn.h>
#include <stddef.h>
#include <stdio.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#define DRIVER "/Library/Anathema/Vulkan/lib/libvulkan_radeon.dylib"

__attribute__((visibility("default"))) PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance instance, const char *name);
PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
	static PFN_vkGetInstanceProcAddr driver;

	if (driver == NULL) {
		void *h = dlopen(DRIVER, RTLD_NOW | RTLD_LOCAL);
		if (h == NULL)
			fprintf(stderr, "libvulkan: cannot load %s: %s\n", DRIVER, dlerror());
		else
			driver = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
	}
	return driver != NULL ? driver(instance, name) : NULL;
}
