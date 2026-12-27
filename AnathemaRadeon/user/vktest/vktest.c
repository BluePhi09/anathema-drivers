// SPDX-License-Identifier: MIT
/* The first Vulkan program for the Radeon on the machine: a queue submit of a fill, a copy and a compute shader, each
 * checked word by word. Every step is printed before it runs, so a hang or a reset shows where.
 *   vktest [--library PATH] [--stop-after list|device|fill|copy|compute]
 * PATH: a Vulkan loader or a driver (vk_icdGetInstanceProcAddr); the default is the installed RADV, then the loader.
 * On Anathema the GPU must have been started with radeon=sdma radeonapps=1. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include "vktest_spv.h"
#ifdef _WIN32
#include <windows.h>
#define sleep_ms(n) Sleep(n)
#define OPEN(p) ((void *)LoadLibraryA(p))
#define SYM(h, n) ((void *)GetProcAddress((HMODULE)(h), n))
static const char *kLibs[] = { "vulkan-1.dll" };
#else
#include <dlfcn.h>
#include <unistd.h>
#define sleep_ms(n) usleep((n) * 1000)
static void *open_library(const char *p)
{
	void *h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
	if (h == NULL)
		printf("vktest: cannot load %s: %s\n", p, dlerror());	/* the reason is the whole diagnosis */
	return h;
}
#define OPEN(p) open_library(p)
#define SYM(h, n) dlsym(h, n)
static const char *kLibs[] = { "/Library/Anathema/Vulkan/lib/libvulkan_radeon.dylib",
    "/Library/Anathema/Vulkan/lib/libvulkan.1.dylib", "libvulkan.so.1", "libvulkan.1.dylib" };
#endif

#define WORDS 65536u
#define WAIT_MS 5000

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
static VkDevice dev;
#define IFN(f) PFN_##f f = (PFN_##f)gipa(inst, #f)
#define DFN(f) PFN_##f f = (PFN_##f)vkGetDeviceProcAddr(dev, #f)

static void step(const char *s)
{
	printf("vktest: %s\n", s);
	fflush(stdout);
}

static void check(VkResult r, const char *what)
{
	if (r != VK_SUCCESS) {
		printf("vktest: FAIL: %s returned %d\n", what, (int)r);
		exit(1);
	}
}

static void stop(const char *after, const char *stop_after)
{
	if (stop_after != NULL && strcmp(after, stop_after) == 0) {
		printf("vktest: stopped after %s as asked\n", after);
		exit(0);
	}
}

/* the first type among BITS with all of WANT */
static uint32_t memory_type(const VkPhysicalDeviceMemoryProperties *m, uint32_t bits, VkMemoryPropertyFlags want)
{
	for (uint32_t i = 0; i < m->memoryTypeCount; i++)
		if ((bits & (1u << i)) != 0 && (m->memoryTypes[i].propertyFlags & want) == want)
			return i;
	printf("vktest: FAIL: no memory type with flags %#x\n", (unsigned)want);
	exit(1);
}

int main(int argc, char **argv)
{
	const char *lib = NULL, *stop_after = NULL;
	void *h = NULL;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--library") == 0 && i + 1 < argc)
			lib = argv[++i];
		else if (strcmp(argv[i], "--stop-after") == 0 && i + 1 < argc)
			stop_after = argv[++i];
		else {
			printf("usage: vktest [--library PATH] [--stop-after list|device|fill|copy|compute]\n");
			return 2;
		}
	}
	step("loading Vulkan");
	if (lib != NULL)
		h = OPEN(lib);
	for (size_t i = 0; h == NULL && lib == NULL && i < sizeof(kLibs) / sizeof(kLibs[0]); i++)
		if ((h = OPEN(kLibs[i])) != NULL)
			printf("vktest: using %s\n", kLibs[i]);
	if (h == NULL) {
		printf("vktest: FAIL: no Vulkan library\n");
		return 1;
	}
	gipa = (PFN_vkGetInstanceProcAddr)SYM(h, "vk_icdGetInstanceProcAddr");
	if (gipa == NULL)
		gipa = (PFN_vkGetInstanceProcAddr)SYM(h, "vkGetInstanceProcAddr");
	if (gipa == NULL) {
		printf("vktest: FAIL: the library has no vkGetInstanceProcAddr\n");
		return 1;
	}

	step("creating the instance");
	PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 };
	VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
	if (vkCreateInstance == NULL) {
		printf("vktest: FAIL: the library gives no vkCreateInstance (the driver behind it did not load)\n");
		return 1;
	}
	check(vkCreateInstance(&ici, NULL, &inst), "vkCreateInstance");

	step("listing the devices");
	IFN(vkEnumeratePhysicalDevices);
	IFN(vkGetPhysicalDeviceProperties);
	IFN(vkGetPhysicalDeviceMemoryProperties);
	IFN(vkGetPhysicalDeviceQueueFamilyProperties);
	IFN(vkCreateDevice);
	IFN(vkGetDeviceProcAddr);
	VkPhysicalDevice pds[8];
	uint32_t n = 8, pick = 0;
	VkResult r = vkEnumeratePhysicalDevices(inst, &n, pds);
	if (r != VK_INCOMPLETE)
		check(r, "vkEnumeratePhysicalDevices");
	if (n == 0) {
		printf("vktest: FAIL: no Vulkan device (on Anathema: was the GPU started with radeonapps=1?)\n");
		return 1;
	}
	for (uint32_t i = 0; i < n; i++) {
		VkPhysicalDeviceProperties p;
		vkGetPhysicalDeviceProperties(pds[i], &p);
		printf("vktest: device %u: %s (vendor %#x, device %#x, type %d, Vulkan %u.%u)\n", i, p.deviceName, p.vendorID,
		    p.deviceID, (int)p.deviceType, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion));
		if (p.vendorID == 0x1002)
			pick = i;
	}
	stop("list", stop_after);

	step("creating a device with a compute queue");
	VkQueueFamilyProperties q[16];
	uint32_t nq = 16, family = UINT32_MAX;
	vkGetPhysicalDeviceQueueFamilyProperties(pds[pick], &nq, q);
	for (uint32_t i = 0; i < nq && family == UINT32_MAX; i++)
		if (q[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
			family = i;
	if (family == UINT32_MAX) {
		printf("vktest: FAIL: no compute queue\n");
		return 1;
	}
	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
	    .queueCount = 1, .pQueuePriorities = &prio };
	VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
	    .pQueueCreateInfos = &qci };
	check(vkCreateDevice(pds[pick], &dci, NULL, &dev), "vkCreateDevice");
	stop("device", stop_after);

	DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory);
	DFN(vkBindBufferMemory); DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers);
	DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer); DFN(vkResetCommandBuffer); DFN(vkCmdFillBuffer);
	DFN(vkCmdCopyBuffer); DFN(vkCmdPipelineBarrier); DFN(vkCreateFence); DFN(vkResetFences); DFN(vkQueueSubmit);
	DFN(vkGetFenceStatus); DFN(vkCreateShaderModule); DFN(vkCreateDescriptorSetLayout); DFN(vkCreatePipelineLayout);
	DFN(vkCreateComputePipelines); DFN(vkCreateDescriptorPool); DFN(vkAllocateDescriptorSets);
	DFN(vkUpdateDescriptorSets); DFN(vkCmdBindPipeline); DFN(vkCmdBindDescriptorSets); DFN(vkCmdDispatch);
	VkQueue queue;
	vkGetDeviceQueue(dev, family, 0, &queue);

	step("allocating two buffers the processor can read");
	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(pds[pick], &mp);
	VkBuffer buf[2];
	uint32_t *map[2];
	for (int i = 0; i < 2; i++) {
		VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = WORDS * 4,
		    .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
		        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
		check(vkCreateBuffer(dev, &bci, NULL, &buf[i]), "vkCreateBuffer");
		VkMemoryRequirements req;
		vkGetBufferMemoryRequirements(dev, buf[i], &req);
		VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
		    .memoryTypeIndex = memory_type(&mp, req.memoryTypeBits,
		        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
		VkDeviceMemory mem;
		check(vkAllocateMemory(dev, &mai, NULL, &mem), "vkAllocateMemory");
		check(vkBindBufferMemory(dev, buf[i], mem, 0), "vkBindBufferMemory");
		check(vkMapMemory(dev, mem, 0, VK_WHOLE_SIZE, 0, (void **)&map[i]), "vkMapMemory");
		memset(map[i], 0xee, WORDS * 4);
	}

	VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
	    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family };
	VkCommandPool pool;
	check(vkCreateCommandPool(dev, &pci, NULL, &pool), "vkCreateCommandPool");
	VkCommandBufferAllocateInfo cai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
	    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
	VkCommandBuffer cb;
	check(vkAllocateCommandBuffers(dev, &cai, &cb), "vkAllocateCommandBuffers");
	VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	VkFence fence;
	check(vkCreateFence(dev, &fci, NULL, &fence), "vkCreateFence");
	VkCommandBufferBeginInfo begin = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	VkSubmitInfo submit = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb };

	/* end the command buffer, make its writes visible to the processor, run it and wait, polling: the wait does not
	 * depend on the driver's own timeouts */
#define RUN(stage, access) do { \
	VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = (access), \
	    .dstAccessMask = VK_ACCESS_HOST_READ_BIT }; \
	vkCmdPipelineBarrier(cb, (stage), VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL); \
	check(vkEndCommandBuffer(cb), "vkEndCommandBuffer"); \
	check(vkResetFences(dev, 1, &fence), "vkResetFences"); \
	step("submitting"); \
	check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit"); \
	step("waiting for the GPU"); \
	VkResult w = VK_NOT_READY; \
	for (int ms = 0; ms < WAIT_MS && w == VK_NOT_READY; ms++) { \
		w = vkGetFenceStatus(dev, fence); \
		if (w == VK_NOT_READY) \
			sleep_ms(1); \
	} \
	check(w, "the fence (the GPU did not finish in time when this is 1)"); \
} while (0)
#define VERIFY(b, expr, what) do { \
	uint32_t bad = 0; \
	for (uint32_t i = 0; i < WORDS; i++) \
		if (map[b][i] != (uint32_t)(expr) && bad++ == 0) \
			printf("vktest: word %u is %#x, expected %#x\n", i, map[b][i], (uint32_t)(expr)); \
	if (bad != 0) { \
		printf("vktest: FAIL: %s: %u of %u words wrong\n", what, bad, WORDS); \
		return 1; \
	} \
	printf("vktest: PASS: %s\n", what); \
} while (0)

	step("recording a fill");
	check(vkBeginCommandBuffer(cb, &begin), "vkBeginCommandBuffer");
	vkCmdFillBuffer(cb, buf[0], 0, VK_WHOLE_SIZE, 0x5a17c0de);
	RUN(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	VERIFY(0, 0x5a17c0de, "fill");
	stop("fill", stop_after);

	step("recording a copy");
	for (uint32_t i = 0; i < WORDS; i++)
		map[0][i] = i * 2654435761u;
	check(vkResetCommandBuffer(cb, 0), "vkResetCommandBuffer");
	check(vkBeginCommandBuffer(cb, &begin), "vkBeginCommandBuffer");
	VkBufferCopy all = { 0, 0, WORDS * 4 };
	vkCmdCopyBuffer(cb, buf[0], buf[1], 1, &all);
	RUN(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
	VERIFY(1, i * 2654435761u, "copy");
	stop("copy", stop_after);

	step("compiling the compute shader");
	VkShaderModuleCreateInfo smci = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
	    .codeSize = sizeof(vktest_spv), .pCode = vktest_spv };
	VkShaderModule sm;
	check(vkCreateShaderModule(dev, &smci, NULL, &sm), "vkCreateShaderModule");
	VkDescriptorSetLayoutBinding bind = { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL };
	VkDescriptorSetLayoutCreateInfo slci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
	    .bindingCount = 1, .pBindings = &bind };
	VkDescriptorSetLayout sl;
	check(vkCreateDescriptorSetLayout(dev, &slci, NULL, &sl), "vkCreateDescriptorSetLayout");
	VkPipelineLayoutCreateInfo plci = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
	    .pSetLayouts = &sl };
	VkPipelineLayout pl;
	check(vkCreatePipelineLayout(dev, &plci, NULL, &pl), "vkCreatePipelineLayout");
	VkComputePipelineCreateInfo cpci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
	    .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT,
	        .module = sm, .pName = "main" }, .layout = pl };
	VkPipeline pipe;
	check(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpci, NULL, &pipe), "vkCreateComputePipelines");
	VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
	VkDescriptorPoolCreateInfo dpci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
	    .poolSizeCount = 1, .pPoolSizes = &ps };
	VkDescriptorPool dp;
	check(vkCreateDescriptorPool(dev, &dpci, NULL, &dp), "vkCreateDescriptorPool");
	VkDescriptorSetAllocateInfo dsai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
	    .descriptorSetCount = 1, .pSetLayouts = &sl };
	VkDescriptorSet set;
	check(vkAllocateDescriptorSets(dev, &dsai, &set), "vkAllocateDescriptorSets");
	VkDescriptorBufferInfo dbi = { buf[1], 0, VK_WHOLE_SIZE };
	VkWriteDescriptorSet wds = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .descriptorCount = 1,
	    .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi };
	vkUpdateDescriptorSets(dev, 1, &wds, 0, NULL);

	step("recording a dispatch");
	check(vkResetCommandBuffer(cb, 0), "vkResetCommandBuffer");
	check(vkBeginCommandBuffer(cb, &begin), "vkBeginCommandBuffer");
	vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
	vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
	vkCmdDispatch(cb, WORDS / 64, 1, 1);
	RUN(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
	VERIFY(1, 3 * i + 1, "compute");

	/* the process exits: the kernel releases what is left */
	printf("vktest: ALL PASSED\n");
	return 0;
}
