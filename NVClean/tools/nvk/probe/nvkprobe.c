/* nvkprobe DRIVER.dylib: loads a Vulkan driver without a loader, makes an instance, lists its GPUs, makes a device on each. MIT */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan_core.h>
typedef PFN_vkVoidFunction (*gipa_t)(VkInstance, const char *);
typedef VkResult (*neg_t)(uint32_t *);
int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IOLBF, 0);
    void *h = argc > 1 ? dlopen(argv[1], RTLD_NOW | RTLD_LOCAL) : 0;
    if (!h) { printf("FAIL dlopen: %s\n", dlerror()); return 2; }
    gipa_t gipa = (gipa_t)dlsym(h, "vk_icdGetInstanceProcAddr");
    neg_t neg = (neg_t)dlsym(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t v = 7, n = 0, i;
    if (!gipa || !neg) { printf("FAIL entry points\n"); return 2; }
    printf("ok   load, interface %d version %u\n", neg(&v), v);
#define I(name) PFN_##name name = (PFN_##name)gipa(inst, #name); if (!name) { printf("FAIL no " #name "\n"); return 1; }
    VkInstance inst = 0;
    I(vkEnumerateInstanceExtensionProperties) I(vkCreateInstance)
    vkEnumerateInstanceExtensionProperties(0, &n, 0);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "nvkprobe", 1, 0, 0, VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, 0, 0, &app };
    VkResult r = vkCreateInstance(&ici, 0, &inst);
    printf("%s instance %d, %u instance extensions\n", r ? "FAIL" : "ok  ", r, n);
    if (r) return 1;
    I(vkEnumeratePhysicalDevices) I(vkGetPhysicalDeviceProperties) I(vkGetPhysicalDeviceMemoryProperties) I(vkCreateDevice) I(vkGetDeviceProcAddr) I(vkDestroyInstance)
    VkPhysicalDevice pd[8]; n = 8;
    r = vkEnumeratePhysicalDevices(inst, &n, pd);
    printf("%s GPUs: result %d, %u found\n", r ? "FAIL" : "ok  ", r, r ? 0 : n);
    if (r) n = 0;
    for (i = 0; i < n; i++) {
        VkPhysicalDeviceProperties p; VkPhysicalDeviceMemoryProperties m; VkDevice d = 0;
        float one = 1;
        VkDeviceQueueCreateInfo q = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &one };
        VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, 0, 0, 1, &q };
        vkGetPhysicalDeviceProperties(pd[i], &p); vkGetPhysicalDeviceMemoryProperties(pd[i], &m);
        printf("     %u: %s %04x:%04x, Vulkan %u.%u.%u\n", i, p.deviceName, p.vendorID, p.deviceID, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
        for (uint32_t k = 0; k < m.memoryTypeCount; k++) printf("     memory type %u: heap %u flags 0x%x\n", k, m.memoryTypes[k].heapIndex, m.memoryTypes[k].propertyFlags);
        r = vkCreateDevice(pd[i], &dci, 0, &d);
        printf("%s device %d\n", r ? "FAIL" : "ok  ", r);
        if (!r) { PFN_vkDestroyDevice dd = (PFN_vkDestroyDevice)vkGetDeviceProcAddr(d, "vkDestroyDevice"); if (dd) dd(d, 0); }
    }
    vkDestroyInstance(inst, 0);
    printf("ok   instance destroyed\nnvkprobe: done\n");
    return 0;
}
