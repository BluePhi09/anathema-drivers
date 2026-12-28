/*
 * waitonly: submissions that only wait, without any command buffer, on whatever Vulkan driver is there.
 *
 * RADV used to join the waits of such a submission through sync files, that is file descriptors, which AnathemaRadeon
 * refuses (xkpi_gate.h): the first one lost the device for good. Three cases: a value the processor gives only later, a value
 * another queue gives after long work (what comes next on the queue must really wait), and several waits of both kinds with a
 * signal behind them.
 *   waitonly [--library PATH] [--device WORD] [--no-sync-files]
 * --no-sync-files (Linux) has the kernel refuse the two ioctls that turn sync objects into files and back, as our gate does.
 * Exit code: 0 right, 1 wrong, 2 not tested.
 */
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan_core.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

static void no_sync_files(void)
{
	struct sock_filter f[] = {
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ioctl, 0, 5),
		BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1])),
		BPF_STMT(BPF_ALU | BPF_AND | BPF_K, 0xffff),
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x64c1, 1, 0),	/* DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD */
		BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0x64c2, 0, 1),	/* DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE */
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EACCES),
		BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
	};
	struct sock_fprog p = { sizeof(f) / sizeof(f[0]), f };
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &p)) {
		perror("waitonly: seccomp");
		exit(2);
	}
}
#endif

#define BYTES (64u << 20)
#define ROUNDS 40u
#define LIMIT 10000000000ull

static VkInstance inst;
static VkDevice dev;
static PFN_vkGetInstanceProcAddr gipa;
#define IFN(f) PFN_##f f = (PFN_##f)gipa(inst, #f)
#define DFN(f) PFN_##f f = (PFN_##f)vkGetDeviceProcAddr(dev, #f)

static void check(VkResult r, const char *what)
{
	if (r != VK_SUCCESS) {
		printf("waitonly: FAIL: %s returned %d%s\n", what, (int)r, r == VK_ERROR_DEVICE_LOST ? " (device lost)" : "");
		exit(1);
	}
}

static void wrong(const char *what)
{
	printf("waitonly: FAIL: %s\n", what);
	exit(1);
}

int main(int argc, char **argv)
{
	const char *lib = "/Library/Anathema/Vulkan/lib/libvulkan_radeon.dylib", *word = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--library") && i + 1 < argc) lib = argv[++i];
		else if (!strcmp(argv[i], "--device") && i + 1 < argc) word = argv[++i];
#ifdef __linux__
		else if (!strcmp(argv[i], "--no-sync-files")) no_sync_files();
#endif
		else { printf("waitonly: unknown argument %s\n", argv[i]); return 2; }
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	void *h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
	if (!h) { printf("waitonly: %s\n", dlerror()); return 2; }
	gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vk_icdGetInstanceProcAddr");
	if (!gipa) gipa = (PFN_vkGetInstanceProcAddr)dlsym(h, "vkGetInstanceProcAddr");
	if (!gipa) { printf("waitonly: no Vulkan in %s\n", lib); return 2; }
	PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
	VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_2 };
	check(vkCreateInstance(&(VkInstanceCreateInfo){ .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app }, NULL, &inst), "vkCreateInstance");
	IFN(vkEnumeratePhysicalDevices); IFN(vkGetPhysicalDeviceProperties); IFN(vkGetPhysicalDeviceQueueFamilyProperties);
	IFN(vkGetPhysicalDeviceMemoryProperties); IFN(vkCreateDevice); IFN(vkGetDeviceProcAddr);
	VkPhysicalDevice all[8], pd = NULL;
	uint32_t n = 8;
	if (vkEnumeratePhysicalDevices(inst, &n, all) < 0) n = 0;
	VkPhysicalDeviceProperties pp;
	for (uint32_t i = 0; i < n && !pd; i++) {
		vkGetPhysicalDeviceProperties(all[i], &pp);
		if (!word || strstr(pp.deviceName, word)) pd = all[i];
	}
	if (!pd) { printf("waitonly: no such device\n"); return 2; }

	/* the main queue and one of another family, which runs beside it */
	VkQueueFamilyProperties qf[16];
	uint32_t nq = 16, other = ~0u;
	vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
	for (uint32_t i = 1; i < nq; i++)
		if (other == ~0u && (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) other = i;
	printf("waitonly: %s, second queue %s\n", pp.deviceName, other == ~0u ? "none" : "there");
	float one = 1;
	VkDeviceQueueCreateInfo q[2] = {
		{ .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &one },
		{ .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = other, .queueCount = 1, .pQueuePriorities = &one } };
	VkPhysicalDeviceVulkan12Features f12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .timelineSemaphore = 1 };
	check(vkCreateDevice(pd, &(VkDeviceCreateInfo){ .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f12,
		.queueCreateInfoCount = other == ~0u ? 1 : 2, .pQueueCreateInfos = q }, NULL, &dev), "vkCreateDevice");
	DFN(vkGetDeviceQueue); DFN(vkCreateBuffer); DFN(vkGetBufferMemoryRequirements); DFN(vkAllocateMemory); DFN(vkBindBufferMemory);
	DFN(vkMapMemory); DFN(vkCreateCommandPool); DFN(vkAllocateCommandBuffers); DFN(vkBeginCommandBuffer); DFN(vkEndCommandBuffer);
	DFN(vkCmdFillBuffer); DFN(vkCmdCopyBuffer); DFN(vkCmdPipelineBarrier); DFN(vkCreateSemaphore); DFN(vkQueueSubmit);
	DFN(vkSignalSemaphore); DFN(vkWaitSemaphores); DFN(vkGetSemaphoreCounterValue); DFN(vkDeviceWaitIdle);
	VkQueue main_q, other_q = NULL;
	vkGetDeviceQueue(dev, 0, 0, &main_q);
	if (other != ~0u) vkGetDeviceQueue(dev, other, 0, &other_q);

	VkPhysicalDeviceMemoryProperties mp;
	vkGetPhysicalDeviceMemoryProperties(pd, &mp);
	uint32_t fam[2] = { 0, other };
	VkBuffer buf[2];		/* 0: long work, 1: what the processor reads */
	volatile uint32_t *seen = NULL;
	for (int i = 0; i < 2; i++) {
		check(vkCreateBuffer(dev, &(VkBufferCreateInfo){ .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = i ? 4096 : BYTES,
			.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
			.sharingMode = other == ~0u ? VK_SHARING_MODE_EXCLUSIVE : VK_SHARING_MODE_CONCURRENT,
			.queueFamilyIndexCount = other == ~0u ? 0 : 2, .pQueueFamilyIndices = fam }, NULL, &buf[i]), "vkCreateBuffer");
		VkMemoryRequirements mr;
		vkGetBufferMemoryRequirements(dev, buf[i], &mr);
		VkMemoryPropertyFlags want = i ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT : 0;
		uint32_t t = 0;
		while (t < mp.memoryTypeCount && !((mr.memoryTypeBits >> t & 1) && (mp.memoryTypes[t].propertyFlags & want) == want)) t++;
		VkDeviceMemory m;
		check(vkAllocateMemory(dev, &(VkMemoryAllocateInfo){ .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = t }, NULL, &m), "vkAllocateMemory");
		check(vkBindBufferMemory(dev, buf[i], m, 0), "vkBindBufferMemory");
		if (i) check(vkMapMemory(dev, m, 0, VK_WHOLE_SIZE, 0, (void **)&seen), "vkMapMemory");
	}

	/* main queue: cb[0] long buffer's last word to word 0, cb[1] word 1 = 7, cb[2] long buffer = 0; other queue: cb[3] long work that ends in ROUNDS */
	VkCommandBuffer cb[4];
	for (int i = 0; i < (other == ~0u ? 3 : 4); i++) {
		VkCommandPool pool;
		check(vkCreateCommandPool(dev, &(VkCommandPoolCreateInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = i == 3 ? other : 0 }, NULL, &pool), "vkCreateCommandPool");
		check(vkAllocateCommandBuffers(dev, &(VkCommandBufferAllocateInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 1 }, &cb[i]), "vkAllocateCommandBuffers");
		check(vkBeginCommandBuffer(cb[i], &(VkCommandBufferBeginInfo){ .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT }), "vkBeginCommandBuffer");
		VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_READ_BIT };
		if (i == 0) vkCmdCopyBuffer(cb[i], buf[0], buf[1], 1, &(VkBufferCopy){ BYTES - 4, 0, 4 });
		if (i == 1) vkCmdFillBuffer(cb[i], buf[1], 4, 4, 7);
		if (i == 2) vkCmdFillBuffer(cb[i], buf[0], 0, BYTES, 0);
		for (uint32_t r = 1; i == 3 && r <= ROUNDS; r++) {
			vkCmdFillBuffer(cb[i], buf[0], 0, BYTES, r);
			vkCmdPipelineBarrier(cb[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
		}
		vkCmdPipelineBarrier(cb[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
		check(vkEndCommandBuffer(cb[i]), "vkEndCommandBuffer");
	}
	VkSemaphoreTypeCreateInfo tl = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE };
	VkSemaphore gate, done, over, work, bin;	/* gate: the processor; done, over: main queue; work, bin: other queue */
	VkSemaphoreCreateInfo tci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &tl }, bci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
	check(vkCreateSemaphore(dev, &tci, NULL, &gate), "vkCreateSemaphore");
	check(vkCreateSemaphore(dev, &tci, NULL, &done), "vkCreateSemaphore");
	check(vkCreateSemaphore(dev, &tci, NULL, &work), "vkCreateSemaphore");
	check(vkCreateSemaphore(dev, &bci, NULL, &bin), "vkCreateSemaphore");
	check(vkCreateSemaphore(dev, &bci, NULL, &over), "vkCreateSemaphore");
	VkPipelineStageFlags st[3] = { VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT };
	uint64_t d = 0, now;
#define SUBMIT(Q, NW, W, WV, C, NS, S, SV, WHAT) check(vkQueueSubmit(Q, 1, &(VkSubmitInfo){ .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, \
	.pNext = &(VkTimelineSemaphoreSubmitInfo){ .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = NW, .pWaitSemaphoreValues = WV, \
	.signalSemaphoreValueCount = NS, .pSignalSemaphoreValues = SV }, .waitSemaphoreCount = NW, .pWaitSemaphores = W, .pWaitDstStageMask = st, \
	.commandBufferCount = (C) != NULL, .pCommandBuffers = C, .signalSemaphoreCount = NS, .pSignalSemaphores = S }, VK_NULL_HANDLE), WHAT)
#define DONE(WHAT) check(vkWaitSemaphores(dev, &(VkSemaphoreWaitInfo){ .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, .semaphoreCount = 1, .pSemaphores = &done, .pValues = &d }, LIMIT), WHAT)
	VkCommandBuffer *none = NULL;

	for (uint64_t r = 1; r <= 20; r++) {
		seen[1] = 0;
		SUBMIT(main_q, 1, &gate, &r, none, 0, NULL, NULL, "late value: the wait");
		d++;
		SUBMIT(main_q, 0, NULL, NULL, &cb[1], 1, &done, &d, "late value: the work behind it");
		usleep(r == 1 ? 200000 : 2000);
		check(vkGetSemaphoreCounterValue(dev, done, &now), "vkGetSemaphoreCounterValue");
		if (now >= d || seen[1]) wrong("late value: the work ran before the value was there");
		check(vkSignalSemaphore(dev, &(VkSemaphoreSignalInfo){ .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, .semaphore = gate, .value = r }), "late value: vkSignalSemaphore");
		DONE("late value: the end");
		if (seen[1] != 7) wrong("late value: the work left nothing");
	}
	printf("waitonly: ok: a value the processor gives later, 20 rounds\n");

	if (!other_q) { printf("waitonly: the other cases need a second queue\n"); return 2; }
	int early = 0;
	for (uint64_t r = 1; r <= 21; r++) {
		int how = r % 3;	/* what comes behind the long work: 1 its value, 2 its binary semaphore, 0 its value as the last of three waits */
		seen[0] = 0;
		d++;
		VkSemaphore s2[2] = { done, over };
		SUBMIT(main_q, 0, NULL, NULL, &cb[2], how ? 1 : 2, s2, ((uint64_t[]){ d, 0 }), "other queue: the clean start");
		DONE("other queue: the clean start's end");
		VkSemaphore s3[2] = { work, bin };
		SUBMIT(other_q, 0, NULL, NULL, &cb[3], how == 2 ? 2 : 1, s3, ((uint64_t[]){ r, 0 }), "other queue: its long work");
		check(vkGetSemaphoreCounterValue(dev, work, &now), "vkGetSemaphoreCounterValue");
		early += now < r;	/* else the wait proves nothing */
		if (how == 1) SUBMIT(main_q, 1, &work, &r, none, 0, NULL, NULL, "other queue: the wait for a value");
		if (how == 2) SUBMIT(main_q, 1, &bin, ((uint64_t[]){ 0 }), none, 0, NULL, NULL, "other queue: the binary wait");
		if (how == 0) {
			VkSemaphore w[3] = { over, gate, work };
			d++;
			SUBMIT(main_q, 3, w, ((uint64_t[]){ 0, 1, r }), none, 1, &done, &d, "several waits and a signal");
			DONE("several waits: the end");
			check(vkGetSemaphoreCounterValue(dev, work, &now), "vkGetSemaphoreCounterValue");
			if (now < r) wrong("several waits: the signal came before the work was over");
		}
		d++;
		SUBMIT(main_q, 0, NULL, NULL, &cb[0], 1, &done, &d, "other queue: the work behind the wait");
		DONE("other queue: the end");
		if (seen[0] != ROUNDS) { printf("waitonly: read %u, not %u\n", seen[0], ROUNDS); wrong("other queue: the work did not wait"); }
	}
	if (early < 15) { printf("waitonly: the long work was over too soon in %d of 21 rounds\n", 21 - early); return 2; }
	printf("waitonly: ok: values from another queue, 21 rounds, %d of them still at work\n", early);
	check(vkDeviceWaitIdle(dev), "vkDeviceWaitIdle");
	printf("waitonly: PASS\n");
	return 0;
}
