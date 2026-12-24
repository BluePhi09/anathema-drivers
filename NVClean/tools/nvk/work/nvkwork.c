/* nvkwork DRIVER PART [--console] [--out DIR] [--seconds N]: one kind of Vulkan work on a driver loaded without a loader, every result read back and checked.
 * DIR gets, for every check that found wrong data, what was read back (NAME.read.bin), what was expected (NAME.want.bin) and a list of
 * the differences (NAME.txt); draw always saves its picture, also as a PNG. The driver's own messages go to stderr.
 * PART: device copy sync fill sparse image compute draw all (these eight); big: buffers from 2 MiB to 1 GiB; burn: long dispatches;
 * swap: a swapchain without a window (VK_EXT_headless_surface); with --out and our NVK also what reaches the presenting side is checked.
 * layer: the same on a CAMetalLayer (VK_EXT_metal_surface) that another program around this one provides.
 * --seconds N: copy, compute, draw and burn go on for N more seconds, each round checked. pair: burn here, draw in a second program at the
 * same time (needs --out). fault: the same, but this program's shader writes where nothing is mapped: it must lose its device, the
 * second program must not notice, and a new device must work. selftest writes such files from made-up data and needs no GPU. Built for macOS (NVK) and for Linux (any driver, to check this program).
 * Exit status: 0 passed, 1 a step failed, 2 no driver or no GPU. SPDX-License-Identifier: MIT */
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>
#include <vulkan/vulkan_metal.h>
#include "mul_comp.h"
#include "burn_comp.h"
#include "fault_comp.h"
#include "tri_vert.h"
#include "tri_frag.h"
static const char *out, *self, *driver, *prefix; static uint32_t seconds; static int bda, swap, layer;
void (*nvkwork_hook)(int);         /* for the test on the model, whose shaders do not run: makes the next dispatch fault */
int nvkwork_nodata;                /* set only by that test, never by an option: wrong data is told, not counted */
extern char **environ;
static int passed, failed, skipped, console = -1;
static void say(const char *fmt, ...)
{
    char l[512]; va_list ap; va_start(ap, fmt); int n = vsnprintf(l, sizeof l - 1, fmt, ap); va_end(ap);
    if (n > (int)sizeof l - 2) n = sizeof l - 2;
    puts(l); fflush(stdout); l[n] = '\n'; if (console >= 0 && write(console, l, (size_t)n + 1) < 0) console = -1;
}
#define STEP(c, name, ...) (__extension__({ int ok_ = !!(c); char d_[300]; snprintf(d_, sizeof d_, __VA_ARGS__); say("%s %-22s %s", ok_ ? "ok  " : "FAIL", name, d_); ok_ ? passed++ : failed++; ok_; }))
static void finish(void) { say("nvkwork: %d passed, %d failed, %d skipped", passed, failed, skipped); exit(failed ? 1 : 0); }
#define MUST(e, name) do { VkResult r_ = (e); if (r_) { STEP(0, name, "result %d", r_); finish(); } } while (0)

/* ---- what is kept for later ---- */
static void save(const char *name, const char *ext, const void *d, size_t n)
{
    char p[600]; if (!out) return; snprintf(p, sizeof p, "%s/%s.%s", out, name, ext); FILE *f = fopen(p, "wb");
    int ok = f && fwrite(d, 1, n, f) == n; if (f) ok = !fclose(f) && ok; say("     %s %s.%s, %zu bytes", ok ? "saved" : "NOT SAVED", name, ext, n);
}
/* counts the words that differ; the first time that a check finds some, it saves both sides */
static uint32_t differ(const char *name, const uint32_t *got, const uint32_t *want, uint32_t n)
{
    static char seen[32][32]; static char t[40000]; uint32_t i, w = 0, first = 0, last = 0, k, shown = 0; size_t at = 0;
    for (i = 0; i < n; i++) if (got[i] != want[i]) { if (!w++) first = i; last = i; }
    if (w && nvkwork_nodata) { printf("     model: %s: %u words differ, not counted\n", name, w); return 0; }
    if (!w || !out) return w;
    for (k = 0; k < 32 && seen[k][0]; k++) if (!strcmp(seen[k], name)) return w;
    if (k < 32) snprintf(seen[k], sizeof seen[k], "%s", name);
    at += (size_t)snprintf(t, sizeof t, "%s: %u of %u words are wrong, the first is %u, the last %u\n    word       read   expected\n", name, w, n, first, last);
    for (i = first; i <= last && shown < 1000; i++) if (got[i] != want[i]) { at += (size_t)snprintf(t + at, sizeof t - at, "%8u   %08x   %08x\n", i, got[i], want[i]); shown++; }
    if (shown < w) snprintf(t + at, sizeof t - at, "... %u more\n", w - shown);
    save(name, "read.bin", got, n * 4ul); save(name, "want.bin", want, n * 4ul); save(name, "txt", t, strlen(t)); return w;
}
/* an RGB picture, uncompressed (stored deflate blocks) */
static void png(const char *name, const uint8_t *rgb, uint32_t w, uint32_t h)
{
    size_t raw = (size_t)h * (w * 3 + 1), cap = raw + raw / 65535 * 5 + 200, n = 0, i, len; uint8_t *o = malloc(cap), *z; uint32_t a = 1, b = 0, c; if (!o) return;
#define B32(v) do { uint32_t v_ = (uint32_t)(v); o[n++] = (uint8_t)(v_ >> 24); o[n++] = (uint8_t)(v_ >> 16); o[n++] = (uint8_t)(v_ >> 8); o[n++] = (uint8_t)v_; } while (0)
#define CRC(from) do { c = ~0u; for (i = (from); i < n; i++) { c ^= o[i]; for (int k_ = 0; k_ < 8; k_++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0); } B32(~c); } while (0)
    memcpy(o, "\x89PNG\r\n\x1a\n", 8); n = 8; B32(13); memcpy(o + n, "IHDR", 4); n += 4; B32(w); B32(h); memcpy(o + n, "\x08\x02\0\0\0", 5); n += 5; CRC(12);
    z = o + n; n += 4; size_t idat = n; memcpy(o + n, "IDAT\x78\x01", 6); n += 6;
    for (size_t at = 0; at < raw; at += len) {
        len = raw - at < 65535 ? raw - at : 65535; o[n++] = at + len == raw; o[n++] = (uint8_t)len; o[n++] = (uint8_t)(len >> 8); o[n++] = (uint8_t)~len; o[n++] = (uint8_t)(~len >> 8);
        for (i = at; i < at + len; i++) { size_t col = i % (w * 3 + 1); uint8_t v = col ? rgb[i / (w * 3 + 1) * w * 3 + col - 1] : 0; o[n++] = v; a = (a + v) % 65521; b = (b + a) % 65521; } }
    B32(b << 16 | a); len = n - idat - 4; { size_t keep = n; n = (size_t)(z - o); B32(len); n = keep; } CRC(idat); B32(0); size_t e = n; memcpy(o + n, "IEND", 4); n += 4; CRC(e);
    save(name, "png", o, n); free(o);
}
static void crashed(int s) { void *f[64]; static const char m[] = "nvkwork: crashed, signal "; char d[4] = { (char)('0' + s / 10), (char)('0' + s % 10), '\n', 0 };
    for (int fd = 1; fd < 3; fd++) if (write(fd, m, sizeof m - 1) < 0 || write(fd, d, 3) < 0) break;
    if (console >= 0 && (write(console, m, sizeof m - 1) < 0 || write(console, d, 3) < 0)) console = -1;
    backtrace_symbols_fd(f, backtrace(f, 64), 2); signal(s, SIG_DFL); raise(s); }
static VKAPI_ATTR VkBool32 VKAPI_CALL message(VkDebugUtilsMessageSeverityFlagBitsEXT s, VkDebugUtilsMessageTypeFlagsEXT t, const VkDebugUtilsMessengerCallbackDataEXT *d, void *u)
{
    (void)t; (void)u; fprintf(stderr, "driver %s: %s: %s\n", s >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : s >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT ? "warning" : "note", d->pMessageIdName ? d->pMessageIdName : "", d->pMessage);
    if (s >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) say("     driver: %s: %s", d->pMessageIdName ? d->pMessageIdName : "", d->pMessage); return 0;
}

typedef PFN_vkVoidFunction (*gipa_t)(VkInstance, const char *);
static gipa_t gipa; static PFN_vkGetDeviceProcAddr gdpa;
static VkInstance inst; static VkDevice dev; static VkPhysicalDevice pd; static VkQueue queue; static VkCommandPool pool; static VkFence fence;
static VkPhysicalDeviceMemoryProperties mp; static VkPhysicalDeviceFeatures have;
static void *need(void *f, const char *n) { if (!f) { say("FAIL no function %s", n); failed++; finish(); } return f; }
#define F(n) PFN_##n n = (PFN_##n)need((void *)(dev ? gdpa(dev, #n) : gipa(inst, #n)), #n)
#define SEC 1000000000ull
static uint64_t now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * SEC + (uint64_t)t.tv_nsec; }
static uint32_t pat(uint32_t i, uint32_t seed) { return i * 2654435761u + seed * 0x01000193u; }

static void setup(const char *path)
{
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) { say("FAIL dlopen: %s", dlerror()); exit(2); }
    gipa = (gipa_t)dlsym(h, "vk_icdGetInstanceProcAddr");
    VkResult (*neg)(uint32_t *) = (VkResult (*)(uint32_t *))dlsym(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t v = 5, n = 1; if (neg) neg(&v);
    if (!gipa) { say("FAIL not a driver"); exit(2); }
    { F(vkCreateInstance);
      VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, 0, "nvkwork", 1, 0, 0, VK_API_VERSION_1_3 };
      const char *ext[] = { VK_EXT_DEBUG_UTILS_EXTENSION_NAME, VK_KHR_SURFACE_EXTENSION_NAME, layer ? VK_EXT_METAL_SURFACE_EXTENSION_NAME : VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME }; VkDebugUtilsMessengerCreateInfoEXT mi = { VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, 0, 0, 0x1111, 7, message, 0 };
      VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, &mi, 0, &app, 0, 0, swap ? 3 : 1, ext }; MUST(vkCreateInstance(&ci, 0, &inst), "instance");
      F(vkCreateDebugUtilsMessengerEXT); VkDebugUtilsMessengerEXT ms; mi.pNext = 0; MUST(vkCreateDebugUtilsMessengerEXT(inst, &mi, 0, &ms), "messages"); }
    F(vkEnumeratePhysicalDevices); F(vkGetPhysicalDeviceProperties); F(vkGetPhysicalDeviceMemoryProperties); F(vkGetPhysicalDeviceFeatures);
    F(vkCreateDevice); F(vkGetPhysicalDeviceQueueFamilyProperties); gdpa = (PFN_vkGetDeviceProcAddr)need((void *)gipa(inst, "vkGetDeviceProcAddr"), "vkGetDeviceProcAddr");
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if ((r && r != VK_INCOMPLETE) || !n) { say("no GPU (result %d)", r); exit(2); }
    VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd, &p); vkGetPhysicalDeviceMemoryProperties(pd, &mp); vkGetPhysicalDeviceFeatures(pd, &have);
    VkQueueFamilyProperties q[8]; n = 8; vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, q);
    STEP(q[0].queueFlags & VK_QUEUE_GRAPHICS_BIT, "GPU", "%s, Vulkan %u.%u.%u, queue flags 0x%x, sparse %u%u", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion),
         VK_API_VERSION_PATCH(p.apiVersion), q[0].queueFlags, have.sparseBinding, have.sparseResidencyBuffer);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) say("     memory type %u: flags 0x%x, heap %llu MiB", i, mp.memoryTypes[i].propertyFlags, (unsigned long long)(mp.memoryHeaps[mp.memoryTypes[i].heapIndex].size >> 20));
    float one = 1; VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, 0, 0, 0, 1, &one };
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES }; f13.dynamicRendering = 1;
    VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13 }; f12.timelineSemaphore = 1; f12.bufferDeviceAddress = bda;
    VkPhysicalDeviceFeatures on = { 0 }; on.sparseBinding = have.sparseBinding; on.sparseResidencyBuffer = have.sparseResidencyBuffer;
    const char *sc = VK_KHR_SWAPCHAIN_EXTENSION_NAME; VkDeviceCreateInfo di = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12, 0, 1, &qi, 0, 0, swap ? 1 : 0, &sc, &on };
    say("     -> device"); uint64_t t = now(); r = vkCreateDevice(pd, &di, 0, &dev);
    if (!STEP(!r, "device", "result %d, %llu us", r, (unsigned long long)(now() - t) / 1000)) finish();
    F(vkGetDeviceQueue); F(vkCreateCommandPool); F(vkCreateFence); vkGetDeviceQueue(dev, 0, 0, &queue);
    VkCommandPoolCreateInfo pi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO }; MUST(vkCreateCommandPool(dev, &pi, 0, &pool), "command pool");
    VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO }; MUST(vkCreateFence(dev, &fi, 0, &fence), "fence");
}
static VkResult wait_(void) { F(vkWaitForFences); F(vkResetFences); VkResult r = vkWaitForFences(dev, 1, &fence, 1, 5 * SEC); if (!r) vkResetFences(dev, 1, &fence); return r; }
static VkResult submit(VkCommandBuffer c, VkSemaphore w, uint64_t wv, VkSemaphore s, uint64_t sv, VkFence f)
{
    F(vkQueueSubmit); VkPipelineStageFlags st = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkTimelineSemaphoreSubmitInfo t = { VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, 0, w ? 1u : 0, &wv, s ? 1u : 0, &sv };
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, &t, w ? 1u : 0, &w, &st, c ? 1u : 0, &c, s ? 1u : 0, &s };
    return vkQueueSubmit(queue, 1, &si, f);
}
/* runs it and then nothing once more: a channel the card killed shows on the second */
static VkResult go(VkCommandBuffer c) { VkResult r = submit(c, 0, 0, 0, 0, fence); if (!r) r = wait_(); if (!r) r = submit(0, 0, 0, 0, 0, fence); return r ? r : wait_(); }
static VkCommandBuffer begin(void)
{
    F(vkAllocateCommandBuffers); F(vkBeginCommandBuffer); VkCommandBuffer c;
    VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, 0, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, 0, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT };
    MUST(vkAllocateCommandBuffers(dev, &ai, &c), "command buffer"); MUST(vkBeginCommandBuffer(c, &bi), "begin"); return c;
}
static VkCommandBuffer end(VkCommandBuffer c) { F(vkEndCommandBuffer); MUST(vkEndCommandBuffer(c), "end"); return c; }
static void barrier(VkCommandBuffer c) { F(vkCmdPipelineBarrier); VkMemoryBarrier m = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &m, 0, 0, 0, 0); }
static VkDeviceMemory memory(VkMemoryRequirements q, VkDeviceSize extra, int cpu)
{
    F(vkAllocateMemory); VkDeviceMemory m = 0; uint32_t i, want = cpu ? 6 : 1, t = ~0u;       /* visible and coherent, or device local and, if there is one, not visible */
    for (int strict = 1; strict >= 0 && t == ~0u; strict--) for (i = 0; i < mp.memoryTypeCount && t == ~0u; i++)
        if (q.memoryTypeBits >> i & 1 && (mp.memoryTypes[i].propertyFlags & want) == want && (cpu || !strict || !(mp.memoryTypes[i].propertyFlags & 2))) t = i;
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, 0, q.size + extra, t }; MUST(t == ~0u ? VK_ERROR_UNKNOWN : vkAllocateMemory(dev, &ai, 0, &m), "memory"); return m;
}
#define LEN (256u * 1024)
#define SKIP 65536u
typedef struct { VkBuffer b; VkDeviceMemory m; uint32_t *cpu; } Buf;
static Buf bufn(VkDeviceSize len, VkDeviceSize skip, int cpu)
{
    F(vkCreateBuffer); F(vkGetBufferMemoryRequirements); F(vkBindBufferMemory); F(vkMapMemory); Buf b = { 0 }; VkMemoryRequirements q; void *p;
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, 0, len, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };
    MUST(vkCreateBuffer(dev, &ci, 0, &b.b), "buffer"); vkGetBufferMemoryRequirements(dev, b.b, &q); b.m = memory(q, skip, cpu);
    MUST(vkBindBufferMemory(dev, b.b, b.m, skip), "bind"); if (cpu) { MUST(vkMapMemory(dev, b.m, skip, len, 0, &p), "map"); b.cpu = p; memset(p, 0xee, len); } return b;
}
static Buf buffer(int cpu) { return bufn(LEN, SKIP, cpu); }
static void drop(Buf *b) { F(vkDestroyBuffer); F(vkFreeMemory); vkDestroyBuffer(dev, b->b, 0); vkFreeMemory(dev, b->m, 0); }
static void put(Buf *b, uint32_t seed) { for (uint32_t i = 0; i < LEN / 4; i++) b->cpu[i] = pat(i, seed); }
static uint32_t want[LEN / 4];
static uint32_t wrong(const char *name, const Buf *b, uint32_t n, uint32_t seed) { for (uint32_t i = 0; i < n; i++) want[i] = pat(i, seed); return differ(name, b->cpu, want, n); }
static void copy(VkCommandBuffer c, VkBuffer a, VkBuffer b) { F(vkCmdCopyBuffer); VkBufferCopy r = { 0, 0, LEN }; vkCmdCopyBuffer(c, a, b, 1, &r); barrier(c); }
static void part(VkCommandBuffer c, VkBuffer a, VkDeviceSize from, VkBuffer b, VkDeviceSize to, VkDeviceSize n) { F(vkCmdCopyBuffer); VkBufferCopy r = { from, to, n }; vkCmdCopyBuffer(c, a, b, 1, &r); }
/* what a link error and a driver bug look different in: when, where, how much, and which bits. The data itself: FILE.read.bin, FILE.want.bin */
static void wrongData(const char *name, const char *file, const uint32_t *got, uint32_t n, uint32_t w, uint32_t round, uint64_t t)
{
    uint32_t i, first = n, last = 0, runs = 0, in = 0, bits = 0, old = 0; char s[400];
    for (i = 0; i < n; i++) { if (got[i] == want[i]) { in = 0; continue; } if (first == n) first = i; last = i; bits |= got[i] ^ want[i]; runs += !in; in = 1; old += got[i] == 0xeeeeeeee; }
    if (first == n) { say("     wrong data: %s: round %u: %u words were wrong, but the CPU reads all of them right now", name, round, w); return; }
    snprintf(s, sizeof s, "wrong data: %s: round %u, after %llu ms: %u of %u words in %u pieces, bytes 0x%x to 0x%x, first 0x%08x (want 0x%08x), bits that differ 0x%08x, never written %u", name, round,
             (unsigned long long)t / 1000000, w, n, runs, first * 4, last * 4 + 3, got[first], want[first], bits, old);
    say("     %s", s); if (out) { char f[64]; snprintf(f, sizeof f, "%s.round", file); save(f, "txt", s, strlen(s)); }
}
/* the same work, whose result is in want, for --seconds more, or until there is a file called $NVKWORK_STOP */
static void again(const char *name, const char *file, VkCommandBuffer c, const Buf *b, uint32_t n)
{
    uint64_t t0 = now(), t, worst = 0; uint32_t i = 0, w = 0; VkResult r = 0; if (!seconds) return; say("     -> again");
    const char *e = getenv("NVKWORK_SPOIL"); const uint32_t spoil = e ? (uint32_t)atoi(e) : 0;     /* only to test this report: spoils two words in that round */
    const char *stop = getenv("NVKWORK_STOP"); int halt = 0;
    do { memset(b->cpu, 0xee, n * 4ul); t = now(); r = go(c); t = now() - t; if (t > worst) worst = t; i++; if (i == spoil) { b->cpu[100] ^= 1; b->cpu[n - 7] ^= 0x80000000; }
        w = differ(file, b->cpu, want, n); if (w) wrongData(name, file, b->cpu, n, w, i, now() - t0); halt = stop && !access(stop, F_OK); } while (!halt && !r && !w && now() - t0 < seconds * SEC);
    if (halt) say("     stopped by %s", stop);
    STEP(!r && !w, name, "result %d, %u rounds in %llu ms, the longest %llu us, wrong words %u", r, i, (unsigned long long)(now() - t0) / 1000000, (unsigned long long)worst / 1000, w);
}
static VkSemaphore sem(int timeline) { F(vkCreateSemaphore); VkSemaphore s = 0; VkSemaphoreTypeCreateInfo t = { VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, 0, VK_SEMAPHORE_TYPE_TIMELINE, 0 };
    VkSemaphoreCreateInfo ci = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, timeline ? &t : 0 }; MUST(vkCreateSemaphore(dev, &ci, 0, &s), "semaphore"); return s; }

static void p_device(void) { VkResult r = go(0); STEP(!r, "empty submissions", "result %d", r); }
static void p_copy(void)
{
    Buf a = buffer(1), v = buffer(0), b = buffer(1); VkCommandBuffer c = begin(); copy(c, a.b, v.b); copy(c, v.b, b.b); end(c); put(&a, 1);
    say("     -> copy"); VkResult r = go(c); uint32_t w = wrong("copy", &b, LEN / 4, 1); STEP(!r && !w, "buffer copies", "result %d, to video memory and back, wrong words %u", r, w); if (!r && !w) again("copies again", "copy-again", c, &b, LEN / 4);
}
static void p_sync(void)
{
    F(vkSignalSemaphore); F(vkGetSemaphoreCounterValue);
    Buf a = buffer(1), b = buffer(1); VkCommandBuffer c = begin(); copy(c, a.b, b.b); end(c); VkSemaphore s = sem(0), t = sem(1); VkResult r = 0; uint32_t w = 0, i; uint64_t v = 0, v2 = 0, t0 = now();
    for (i = 0; i < 100 && !r; i++) { put(&a, 100 + i); if (!(r = submit(c, 0, 0, s, 0, 0)) && !(r = submit(0, s, 0, 0, 0, fence))) r = wait_(); w += wrong("sync-binary", &b, LEN / 4, 100 + i); }
    if (!STEP(!r && !w, "binary semaphore", "result %d after %u rounds, wrong words %u, %llu ms", r, i, w, (unsigned long long)(now() - t0) / 1000000)) return;
    put(&a, 7); memset(b.cpu, 0, LEN); r = submit(c, t, 5, t, 6, fence); usleep(30000); vkGetSemaphoreCounterValue(dev, t, &v); uint32_t early = b.cpu[1];
    VkSemaphoreSignalInfo g = { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, 0, t, 5 }; VkResult r2 = vkSignalSemaphore(dev, &g); if (!r && !r2) r = wait_(); vkGetSemaphoreCounterValue(dev, t, &v2);
    w = wrong("sync-timeline", &b, LEN / 4, 7); STEP(!r && !r2 && !v && !early && v2 == 6 && !w, "timeline semaphore", "result %d %d, value %llu before the signal, %llu after, wrong words %u", r, r2, (unsigned long long)v, (unsigned long long)v2, w);
}
static void p_fill(void)
{
    F(vkCmdFillBuffer); F(vkCmdUpdateBuffer); Buf a = buffer(1), v = buffer(0), b = buffer(1); uint32_t d[256], i, w = 0; for (i = 0; i < 256; i++) d[i] = pat(1024 + i, 9);
    VkCommandBuffer c = begin(); put(&a, 9); copy(c, a.b, v.b); vkCmdFillBuffer(c, v.b, 8192, 16384, 0xf111f111); vkCmdFillBuffer(c, v.b, 4096, 1024, 0); barrier(c); vkCmdUpdateBuffer(c, v.b, 4096, 1024, d); barrier(c); copy(c, v.b, b.b); end(c);
    VkResult r = go(c); for (i = 0; i < LEN / 4; i++) want[i] = i >= 2048 && i < 6144 ? 0xf111f111 : pat(i, 9); w = differ("fill", b.cpu, want, LEN / 4); STEP(!r && !w, "fill and update", "result %d, wrong words %u", r, w);
}
static void p_sparse(void)
{
    if (!have.sparseBinding || !have.sparseResidencyBuffer) { say("skip sparse                 not offered"); skipped++; return; }
    F(vkCreateBuffer); F(vkGetBufferMemoryRequirements); F(vkQueueBindSparse); Buf a = buffer(1), b = buffer(1); VkBuffer s; VkMemoryRequirements q; VkResult r[9]; uint32_t w1, w2, z = 0, i;
    VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, VK_BUFFER_CREATE_SPARSE_BINDING_BIT | VK_BUFFER_CREATE_SPARSE_RESIDENCY_BIT, LEN, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT };
    MUST(vkCreateBuffer(dev, &ci, 0, &s), "sparse buffer"); vkGetBufferMemoryRequirements(dev, s, &q); VkDeviceMemory m[3] = { memory(q, 0, 0), memory(q, 0, 0), 0 };
    VkCommandBuffer up = begin(); copy(up, a.b, s); end(up); VkCommandBuffer down = begin(); copy(down, s, b.b); end(down);
#define BIND(k) (__extension__({ VkSparseMemoryBind x = { 0, q.size, m[k], 0, 0 }; VkSparseBufferMemoryBindInfo y = { s, 1, &x }; VkBindSparseInfo bi = { VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, 0, 0, 0, 1, &y }; VkResult e = vkQueueBindSparse(queue, 1, &bi, fence); e ? e : wait_(); }))
    r[0] = BIND(0); put(&a, 21); r[1] = go(up); r[2] = BIND(1); put(&a, 22); r[3] = go(up); r[4] = go(down); w2 = wrong("sparse-second", &b, LEN / 4, 22); r[5] = BIND(0); r[6] = go(down); w1 = wrong("sparse-first", &b, LEN / 4, 21);
    if (!STEP(!(r[0] | r[1] | r[2] | r[3] | r[4] | r[5] | r[6]) && !w1 && !w2, "sparse rebinding", "results %d %d %d %d %d %d %d, wrong words %u %u", r[0], r[1], r[2], r[3], r[4], r[5], r[6], w2, w1)) return;
    r[7] = BIND(2); r[8] = go(down); for (i = 0; i < LEN / 4; i++) want[i] = 0; z = differ("sparse-unbound", b.cpu, want, LEN / 4); STEP(!r[7] && !r[8] && !z, "unbound reads 0", "results %d %d, words not 0: %u", r[7], r[8], z);
}
#define W 128u
#define H 96u
static VkImage image(VkFormat f, VkImageUsageFlags u)
{
    F(vkCreateImage); F(vkGetImageMemoryRequirements); F(vkBindImageMemory); VkImage i; VkMemoryRequirements q;
    VkImageCreateInfo ci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, 0, 0, VK_IMAGE_TYPE_2D, f, { W, H, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, u | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    MUST(vkCreateImage(dev, &ci, 0, &i), "image"); vkGetImageMemoryRequirements(dev, i, &q); MUST(vkBindImageMemory(dev, i, memory(q, 0, 0), 0), "image memory"); return i;
}
static const VkImageSubresourceRange whole = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
static void layout(VkCommandBuffer c, VkImage i, VkImageLayout from, VkImageLayout to)
{
    F(vkCmdPipelineBarrier); VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, 0, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, i, whole };
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, 0, 0, 0, 1, &b);
}
static const VkBufferImageCopy area = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { W, H, 1 } };
static void p_image(void)
{
    F(vkCmdCopyBufferToImage); F(vkCmdCopyImageToBuffer); F(vkCmdClearColorImage); Buf a = buffer(1), b = buffer(1); VkImage i = image(VK_FORMAT_R32_UINT, 0); VkCommandBuffer c = begin(); uint32_t k, w = 0;
    layout(c, i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); vkCmdCopyBufferToImage(c, a.b, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &area);
    layout(c, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vkCmdCopyImageToBuffer(c, i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.b, 1, &area); barrier(c); end(c); put(&a, 31);
    VkResult r = go(c); for (k = 0; k < LEN / 4; k++) want[k] = k < W * H ? pat(k, 31) : 0xeeeeeeee; for (k = W * H; k < LEN / 4; k++) w += b.cpu[k] != want[k];
    uint32_t all = differ("image-copy", b.cpu, want, LEN / 4); if (!STEP(!r && !all, "image copies", "result %d, into a tiled image and back, wrong pixels %u, words beyond %u", r, all - w, w)) return;
    VkClearColorValue v = { .uint32 = { 0xc1ea2003, 0, 0, 0 } }; c = begin(); layout(c, i, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); vkCmdClearColorImage(c, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &v, 1, &whole);
    layout(c, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vkCmdCopyImageToBuffer(c, i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.b, 1, &area); barrier(c); end(c);
    r = go(c); for (k = 0; k < W * H; k++) want[k] = 0xc1ea2003; w = differ("image-clear", b.cpu, want, W * H); STEP(!r && !w, "image clear", "result %d, wrong pixels %u", r, w);
}
static VkShaderModule module(const uint32_t *s, size_t n) { F(vkCreateShaderModule); VkShaderModule m = 0; VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, 0, 0, n, s }; MUST(vkCreateShaderModule(dev, &ci, 0, &m), "shader"); return m; }
static void p_compute(void)
{
    F(vkCreateDescriptorSetLayout); F(vkCreatePipelineLayout); F(vkCreateComputePipelines); F(vkCreateDescriptorPool); F(vkAllocateDescriptorSets); F(vkUpdateDescriptorSets); F(vkCmdBindPipeline); F(vkCmdBindDescriptorSets); F(vkCmdPushConstants); F(vkCmdDispatch);
    Buf a = buffer(1), v = buffer(0), b = buffer(1); VkDescriptorSetLayout sl; VkPipelineLayout pl; VkPipeline p; VkDescriptorPool dp; VkDescriptorSet ds; uint32_t i, w = 0, n = 16384, push[2] = { 40503, 77 };
    VkDescriptorSetLayoutBinding lb[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0 }, { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0 } };
    VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 2, lb }; MUST(vkCreateDescriptorSetLayout(dev, &li, 0, &sl), "set layout");
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 }; VkPipelineLayoutCreateInfo pi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &sl, 1, &pr }; MUST(vkCreatePipelineLayout(dev, &pi, 0, &pl), "pipeline layout");
    VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, module(spv_mul_comp, sizeof spv_mul_comp), "main" }, pl };
    uint64_t t = now(); VkResult r = vkCreateComputePipelines(dev, 0, 1, &ci, 0, &p); if (!STEP(!r, "compute pipeline", "result %d, %llu us", r, (unsigned long long)(now() - t) / 1000)) return;
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }; VkDescriptorPoolCreateInfo di = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 1, 1, &ps }; MUST(vkCreateDescriptorPool(dev, &di, 0, &dp), "descriptor pool");
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, dp, 1, &sl }; MUST(vkAllocateDescriptorSets(dev, &ai, &ds), "descriptor set");
    VkDescriptorBufferInfo bi[2] = { { a.b, 0, LEN }, { v.b, 0, LEN } }; VkWriteDescriptorSet ws[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi[0] }, { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi[1] } };
    vkUpdateDescriptorSets(dev, 2, ws, 0, 0); VkCommandBuffer c = begin(); copy(c, a.b, v.b); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p); vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, 0);
    vkCmdPushConstants(c, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push); vkCmdDispatch(c, n / 64, 1, 1); barrier(c); copy(c, v.b, b.b); end(c); put(&a, 41); r = go(c);
    for (i = 0; i < LEN / 4; i++) want[i] = i < n ? pat(i / 64 * 64 + 63 - i % 64, 41) * push[0] + push[1] + i : pat(i, 41); w = differ("compute", b.cpu, want, LEN / 4); STEP(!r && !w, "compute shader", "result %d, %u invocations, wrong words %u", r, n, w); if (!r && !w) again("compute again", "compute-again", c, &b, LEN / 4); F(vkDestroyPipeline); if (!r) vkDestroyPipeline(dev, p, 0);
}
/* draw's pixels hold small numbers (x, y, which triangle, 255), so the picture makes them visible: red and green twice the value,
 * blue twenty times, every pixel as 4x4 */
static void picture(const char *name, const uint32_t *px)
{
    static uint8_t rgb[H * 4][W * 4][3]; for (uint32_t y = 0; y < H * 4; y++) for (uint32_t x = 0; x < W * 4; x++) { uint32_t g = px[y / 4 * W + x / 4], c[3] = { (g & 255) * 2, (g >> 8 & 255) * 2, (g >> 16 & 255) * 20 };
        for (int k = 0; k < 3; k++) rgb[y][x][k] = (uint8_t)(c[k] > 255 ? 255 : c[k]); }
    png(name, rgb[0][0], W * 4, H * 4);
}
static void selftest(void)
{
    static uint32_t got[W * H], px[W * H]; for (uint32_t i = 0; i < W * H; i++) { uint32_t x = i % W, y = i / W; px[i] = x | y << 8 | (x * H + y * W < W * H ? 11u : 10u) << 16 | 255u << 24; got[i] = i >= 5000 && i < 5100 ? 0xbad00000 + i : px[i]; }
    uint32_t w = differ("selftest", got, px, W * H); picture("selftest", got); fprintf(stderr, "driver error: selftest: a made-up message\n"); say("selftest: %u wrong words (100 expected)", w);
}
static void p_draw(void)
{
    F(vkCreatePipelineLayout); F(vkCreateGraphicsPipelines); F(vkCreateImageView); F(vkCmdBeginRendering); F(vkCmdEndRendering); F(vkCmdBindPipeline); F(vkCmdDraw); F(vkCmdCopyImageToBuffer);
    const VkFormat f = VK_FORMAT_R8G8B8A8_UINT; Buf b = buffer(1); VkImage im = image(f, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT); VkImageView iv; VkPipelineLayout pl; VkPipeline p; uint32_t x, y, w, in = 0;
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, 0, 0, im, VK_IMAGE_VIEW_TYPE_2D, f, { 0 }, whole }; MUST(vkCreateImageView(dev, &vi, 0, &iv), "image view");
    VkPipelineLayoutCreateInfo pi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO }; MUST(vkCreatePipelineLayout(dev, &pi, 0, &pl), "pipeline layout");
    VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_VERTEX_BIT, module(spv_tri_vert, sizeof spv_tri_vert), "main" }, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module(spv_tri_frag, sizeof spv_tri_frag), "main" } };
    VkPipelineVertexInputStateCreateInfo vs = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO }; VkPipelineInputAssemblyStateCreateInfo as = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, 0, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkViewport vp = { 0, 0, W, H, 0, 1 }; VkRect2D sc = { { 8, 4 }, { W - 16, H - 8 } }; VkPipelineViewportStateCreateInfo ps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, 0, 0, 1, &vp, 1, &sc };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO }; rs.lineWidth = 1; VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, 0, 0, VK_SAMPLE_COUNT_1_BIT };
    VkPipelineColorBlendAttachmentState ba = { 0 }; ba.colorWriteMask = 15; VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, 0, 0, 0, 0, 1, &ba };
    VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, 0, 0, 1, &f };
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, st, &vs, &as, 0, &ps, &rs, &ms, 0, &bs, 0, pl };
    uint64_t t = now(); VkResult r = vkCreateGraphicsPipelines(dev, 0, 1, &gi, 0, &p); if (!STEP(!r, "graphics pipeline", "result %d, %llu us", r, (unsigned long long)(now() - t) / 1000)) return;
    VkRenderingAttachmentInfo at = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, 0, iv, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL }; at.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; at.storeOp = VK_ATTACHMENT_STORE_OP_STORE; at.clearValue.color = (VkClearColorValue){ .uint32 = { 1, 2, 3, 4 } };
    VkRenderingInfo rd = { VK_STRUCTURE_TYPE_RENDERING_INFO, 0, 0, { { 0, 0 }, { W, H } }, 1, 0, 1, &at };
    VkCommandBuffer c = begin(); layout(c, im, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); vkCmdBeginRendering(c, &rd); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p); vkCmdDraw(c, 3, 2, 0, 0); vkCmdEndRendering(c);
    layout(c, im, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vkCmdCopyImageToBuffer(c, im, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.b, 1, &area); barrier(c); end(c); r = go(c);
    /* instance 0 covers everything, instance 1 the corner triangle (0,0) (W,0) (0,H) over it; the scissor keeps the clear colour at the rim */
    for (y = 0; y < H; y++) for (x = 0; x < W; x++) { uint32_t g = b.cpu[y * W + x]; int rim = x < 8 || x >= W - 8 || y < 4 || y >= H - 4; int e = (int)((2 * x + 1) * H + (2 * y + 1) * W) - (int)(2 * W * H);     /* < 0: inside, 0: on the edge */
        uint32_t base = x | y << 8 | 255u << 24; want[y * W + x] = rim ? 0x04030201 : e < 0 || (!e && g == (base | 11u << 16)) ? base | 11u << 16 : base | 10u << 16; in += !rim && (g >> 16 & 255) == 11; }
    w = differ("draw", b.cpu, want, W * H); save("picture", "rgba", b.cpu, W * H * 4); picture("picture", b.cpu); if (w) picture("picture-expected", want);
    STEP(!r && !w && (in > 1000 || nvkwork_nodata), "draw", "result %d, two triangles of %ux%u, wrong pixels %u, %u in the small one", r, W, H, w, in); if (!r && !w) again("draws again", "draw-again", c, &b, W * H); F(vkDestroyPipeline); if (!r) vkDestroyPipeline(dev, p, 0);
}
/* ---- a swapchain, without a window (swap) or on a layer (layer) ---- */
/* A program around this one gives the layer: ../wsitest/fakelayer.c for Linux, a window for macOS */
__attribute__((weak)) const void *nvkwork_layer(void) { return 0; }
/* the k-th presented image as the presenting side got it, into got: 1 it is there, 0 the driver wrote none */
static int presented(uint32_t k, uint32_t *got)
{
    char n[600]; uint32_t h[4], y; int ok = 1; snprintf(n, sizeof n, "%s/present-%u.raw", out ? out : ".", k); FILE *f = out ? fopen(n, "rb") : 0;
    for (int w = 0; layer && out && !f && w < 400; w++) { usleep(5000); f = fopen(n, "rb"); }      /* from a layer it comes a little later */
    if (!f) return 0;
    ok = fread(h, sizeof h, 1, f) == 1 && h[0] >= W * 4 && (uint64_t)h[0] * H <= h[1]; memset(got, 0xee, W * H * 4);
    for (y = 0; ok && y < H; y++) ok = !fseek(f, (long)(sizeof h + (size_t)h[0] * y), SEEK_SET) && fread(got + y * W, W * 4, 1, f) == 1;
    fclose(f); return 1;
}
static void p_swap(void)
{
#define FI(n) PFN_##n n = (PFN_##n)need((void *)gipa(inst, #n), #n)
    FI(vkDestroySurfaceKHR); FI(vkGetPhysicalDeviceSurfaceSupportKHR); FI(vkGetPhysicalDeviceSurfaceCapabilitiesKHR); FI(vkGetPhysicalDeviceSurfaceFormatsKHR);
    F(vkCreateSwapchainKHR); F(vkDestroySwapchainKHR); F(vkGetSwapchainImagesKHR); F(vkAcquireNextImageKHR); F(vkQueuePresentKHR); F(vkCmdCopyBufferToImage); F(vkCmdCopyImageToBuffer); F(vkDestroySemaphore);
    VkSurfaceKHR s = 0; VkHeadlessSurfaceCreateInfoEXT hi = { VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT }; VkMetalSurfaceCreateInfoEXT li = { VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT, 0, 0, (CAMetalLayer *)nvkwork_layer() }; VkResult r; VkBool32 yes = 0; VkSurfaceCapabilitiesKHR ca = { 0 }; VkSurfaceFormatKHR fm[32]; uint32_t n = 32, k, i, found = 0; const VkFormat form = layer ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    if (layer && !li.pLayer) { skipped++; say("skip layer                 this program has no layer to draw on"); return; }
    if (layer) { FI(vkCreateMetalSurfaceEXT); r = vkCreateMetalSurfaceEXT(inst, &li, 0, &s); } else { FI(vkCreateHeadlessSurfaceEXT); r = vkCreateHeadlessSurfaceEXT(inst, &hi, 0, &s); }
    if (!r) r = vkGetPhysicalDeviceSurfaceSupportKHR(pd, 0, s, &yes); if (!r) r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, s, &ca); if (!r) r = vkGetPhysicalDeviceSurfaceFormatsKHR(pd, s, &n, fm);
    for (k = 0; !r && k < n; k++) found |= fm[k].format == form;
    if (!STEP(!r && yes && found, layer ? "layer surface" : "headless surface", "result %d, can present %u, at least %u images, %u formats", r, yes, ca.minImageCount, n)) return;
    Buf a = buffer(1), b = buffer(1); static uint32_t got[W * H]; VkSwapchainKHR old = 0, sc; uint32_t first = 0, shown = 0, bad = 0, badShown = 0, seen = 0, none = 0;
    const char *e = getenv("NVKWORK_SPOIL"); const uint32_t spoil = e ? (uint32_t)atoi(e) : 0;     /* only to test this part: one wrong pixel in that image */
    for (int life = 0; life < 2 && !r; life++) {        /* the second swapchain takes over from the first */
        VkSwapchainCreateInfoKHR ci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, 0, 0, s, ca.minImageCount, form, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, { W, H }, 1, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0, 0, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_PRESENT_MODE_FIFO_KHR, 1, old };
        VkImage im[16]; n = 16; r = vkCreateSwapchainKHR(dev, &ci, 0, &sc); if (old) vkDestroySwapchainKHR(dev, old, 0); old = 0; if (!r) r = vkGetSwapchainImagesKHR(dev, sc, &n, im);
        if (!STEP(!r, life ? "swapchain, the next" : "swapchain", "result %d, %u images of %ux%u", r, n, W, H)) return;
        uint32_t used = 0; first += shown; shown = bad = badShown = seen = none = 0;
        for (k = 0; k < 3 * n && !r; k++) {
            const uint32_t seed = 41 + k + 100 * (uint32_t)life; VkSemaphore in = sem(0), done = sem(0); r = vkAcquireNextImageKHR(dev, sc, SEC, in, 0, &i); if (r) break; used |= 1u << i; put(&a, seed); if (spoil && k + 1 == spoil) a.cpu[777] ^= 0x100; memset(b.cpu, 0xee, LEN);
            VkCommandBuffer c = begin(); layout(c, im[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL); vkCmdCopyBufferToImage(c, a.b, im[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &area);
            layout(c, im[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL); vkCmdCopyImageToBuffer(c, im[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.b, 1, &area); layout(c, im[i], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR); barrier(c); end(c);
            r = submit(c, in, 0, done, 0, fence); if (!r) r = wait_(); if (r) break; bad += !!wrong("swap-image", &b, W * H, seed);
            VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, 0, 1, &done, 1, &sc, &i }; r = vkQueuePresentKHR(queue, &pi); if (r) break; shown++;
            if (presented(layer ? first + k : k, got)) { seen++; badShown += !!differ("swap-presented", got, want, W * H); } else none++;
            F(vkDeviceWaitIdle); r = vkDeviceWaitIdle(dev); vkDestroySemaphore(dev, in, 0); vkDestroySemaphore(dev, done, 0);
        }
        STEP(!r && shown == 3 * n && !bad && used == (1u << n) - 1, life ? "images, the next" : "images", "result %d, %u shown, images used 0x%x, %u of them wrong", r, shown, used, bad);
        if (none) { skipped++; say("skip presented             this driver does not write what it presents"); } else STEP(seen && seen == shown && !badShown, life ? "presented, the next" : "presented", "%u images reached the presenting side, %u of them wrong", seen, badShown);
        old = sc;
    }
    vkDestroySwapchainKHR(dev, sc, 0); vkDestroySurfaceKHR(inst, s, 0);
}
/* ---- larger and longer ---- */
static uint32_t *words(size_t n) { return need(malloc(n * 4), "malloc"); }
/* n words at p against the pattern from index 0; on the first error at most the 4 MiB around it are saved */
static uint32_t differBig(const char *name, const uint32_t *p, size_t n, uint32_t seed)
{
    uint32_t w = 0, *e; size_t first = 0, k, m; for (k = 0; k < n; k++) if (p[k] != pat((uint32_t)k, seed) && !w++) first = k;
    if (w && nvkwork_nodata) { printf("     model: %s: %u words differ, not counted\n", name, w); return 0; }
    if (!w || !out) return w;
    first = first > 1024 ? first - 1024 : 0; m = n - first < 1u << 20 ? n - first : 1u << 20; e = words(m); for (k = 0; k < m; k++) e[k] = pat((uint32_t)(first + k), seed);
    say("     %s: %u of %zu words wrong; saved from word %zu on", name, w, n, first); differ(name, p + first, e, (uint32_t)m); free(e); return w;
}
static void putBig(uint32_t *p, size_t n, uint32_t seed) { for (size_t k = 0; k < n; k++) p[k] = pat((uint32_t)k, seed); }
#define MB (1ull << 20)
static void p_big(void)
{
    static const VkDeviceSize size[] = { 2 * MB, 2 * MB + 65536, 5 * MB + 4096, 64 * MB }; const VkDeviceSize top = 64 * MB; Buf a = bufn(top, 0, 1), b = bufn(top, 0, 1); VkResult r = 0; uint32_t w = 0, i, k;
    for (i = 0; i < 4 && !r && !w; i++) { Buf v = bufn(size[i], 0, 0); putBig(a.cpu, size[i] / 4, 50 + i); memset(b.cpu, 0xee, size[i]); VkCommandBuffer c = begin(); part(c, a.b, 0, v.b, 0, size[i]); barrier(c); part(c, v.b, 0, b.b, 0, size[i]); barrier(c); end(c);
        r = go(c); w = differBig("big-copy", b.cpu, size[i] / 4, 50 + i); if (!r) drop(&v); }
    if (!STEP(!r && !w, "2 MiB to 64 MiB", "result %d, %u sizes to video memory and back, wrong words %u", r, i, w)) return;
    /* 1 GiB: its start, its middle across 512 MiB, its end; all written before any is read */
    { const VkDeviceSize n = 4 * MB, at[3] = { 0, 510 * MB, 1020 * MB }; Buf v = bufn(1024 * MB, 0, 0); VkCommandBuffer c = begin(), d; for (i = 0; i < 3; i++) { putBig(a.cpu + i * n / 4, n / 4, 60 + i); part(c, a.b, i * n, v.b, at[i], n); } barrier(c); end(c); r = go(c); memset(b.cpu, 0xee, 3 * n);
      d = begin(); for (i = 0; i < 3; i++) part(d, v.b, at[i], b.b, i * n, n); barrier(d); end(d); if (!r) r = go(d); for (i = 0; i < 3; i++) w += differBig("big-gib", b.cpu + i * n / 4, n / 4, 60 + i);
      if (!STEP(!r && !w, "1 GiB buffer", "result %d, wrong words %u", r, w)) return; drop(&v); }
    /* 128 buffers of 2 MiB that exist at the same time, each with its own pattern */
    { static Buf v[128]; const uint32_t n = 128; uint32_t h = 8192; for (k = 0; k < n; k++) { v[k] = bufn(2 * MB, 0, 0); putBig(a.cpu + k * 2 * h, h, 1000 + k); } memset(b.cpu, 0xee, n * h * 8); VkCommandBuffer c = begin(), d;
      for (k = 0; k < n; k++) part(c, a.b, k * h * 8, v[k].b, 2 * MB - h * 4, h * 4); barrier(c); end(c); r = go(c); d = begin(); for (k = 0; k < n; k++) part(d, v[k].b, 2 * MB - h * 4, b.b, k * h * 8, h * 4); barrier(d); end(d); if (!r) r = go(d);
      for (k = 0; k < n; k++) w += differBig("big-many", b.cpu + k * 2 * h, h, 1000 + k); if (!STEP(!r && !w, "128 buffers", "result %d, 2 MiB each, wrong words %u", r, w)) return; for (k = 0; k < n; k++) drop(&v[k]); }
    /* a sparse buffer of 16 MiB, its 64 KiB pieces in turn from two memories of 8 MiB */
    if (!have.sparseBinding) { say("skip sparse pieces          not offered"); skipped++; return; }
    { F(vkCreateBuffer); F(vkGetBufferMemoryRequirements); F(vkQueueBindSparse); const VkDeviceSize len = 16 * MB, g = 65536; VkBuffer s; VkMemoryRequirements q; static VkSparseMemoryBind x[256];
      VkBufferCreateInfo ci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, 0, VK_BUFFER_CREATE_SPARSE_BINDING_BIT, len, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT }; MUST(vkCreateBuffer(dev, &ci, 0, &s), "sparse buffer"); vkGetBufferMemoryRequirements(dev, s, &q);
      if (g % q.alignment) { say("skip sparse pieces          alignment %llu", (unsigned long long)q.alignment); skipped++; return; } q.size = len / 2; VkDeviceMemory m[2] = { memory(q, 0, 0), memory(q, 0, 0) };
      for (k = 0; k < 256; k++) x[k] = (VkSparseMemoryBind){ k * g, g, m[k & 1], (127 - k / 2) * g, 0 }; VkSparseBufferMemoryBindInfo y = { s, 256, x }; VkBindSparseInfo bi = { VK_STRUCTURE_TYPE_BIND_SPARSE_INFO, 0, 0, 0, 1, &y }; r = vkQueueBindSparse(queue, 1, &bi, fence); if (!r) r = wait_();
      putBig(a.cpu, len / 4, 77); memset(b.cpu, 0xee, len); VkCommandBuffer c = begin(); part(c, a.b, 0, s, 0, len); barrier(c); part(c, s, 0, b.b, 0, len); barrier(c); end(c); if (!r) r = go(c); w = differBig("big-sparse", b.cpu, len / 4, 77); STEP(!r && !w, "sparse pieces", "result %d, 256 of 64 KiB, wrong words %u", r, w); }
}
typedef struct { VkPipelineLayout pl; VkPipeline p; VkDescriptorSet ds; } Comp;
static Comp comp(const uint32_t *spv, size_t n, VkBuffer a, VkBuffer b)
{
    F(vkCreateDescriptorSetLayout); F(vkCreatePipelineLayout); F(vkCreateComputePipelines); F(vkCreateDescriptorPool); F(vkAllocateDescriptorSets); F(vkUpdateDescriptorSets); Comp o; VkDescriptorSetLayout sl; VkDescriptorPool dp;
    VkDescriptorSetLayoutBinding lb[2] = { { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0 }, { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, 0 } };
    VkDescriptorSetLayoutCreateInfo li = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, 0, 0, 2, lb }; MUST(vkCreateDescriptorSetLayout(dev, &li, 0, &sl), "set layout");
    VkPushConstantRange pr = { VK_SHADER_STAGE_COMPUTE_BIT, 0, 8 }; VkPipelineLayoutCreateInfo pi = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, 0, 0, 1, &sl, 1, &pr }; MUST(vkCreatePipelineLayout(dev, &pi, 0, &o.pl), "pipeline layout");
    VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, 0, 0, { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, 0, 0, VK_SHADER_STAGE_COMPUTE_BIT, module(spv, n), "main" }, o.pl }; MUST(vkCreateComputePipelines(dev, 0, 1, &ci, 0, &o.p), "compute pipeline");
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }; VkDescriptorPoolCreateInfo di = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, 0, 0, 1, 1, &ps }; MUST(vkCreateDescriptorPool(dev, &di, 0, &dp), "descriptor pool");
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, 0, dp, 1, &sl }; MUST(vkAllocateDescriptorSets(dev, &ai, &o.ds), "descriptor set");
    VkDescriptorBufferInfo bi[2] = { { a, 0, LEN }, { b, 0, LEN } }; VkWriteDescriptorSet ws[2] = { { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, o.ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi[0] }, { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, 0, o.ds, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, &bi[1] } };
    vkUpdateDescriptorSets(dev, 2, ws, 0, 0); return o;
}
static void dispatch(VkCommandBuffer c, const Comp *o, const uint32_t push[2], uint32_t groups)
{
    F(vkCmdBindPipeline); F(vkCmdBindDescriptorSets); F(vkCmdPushConstants); F(vkCmdDispatch); vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, o->p); vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, o->pl, 0, 1, &o->ds, 0, 0);
    vkCmdPushConstants(c, o->pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 8, push); vkCmdDispatch(c, groups, 1, 1); barrier(c);
}
/* the GPU steps a generator n times for each of 65536 words; x -> A x + C is n steps at once */
static void p_burn(void)
{
    Buf a = buffer(1), v = buffer(0), b = buffer(1); Comp o = comp(spv_burn_comp, sizeof spv_burn_comp, a.b, v.b); const char *e = getenv("NVKWORK_STEPS"); uint32_t push[2] = { e ? (uint32_t)atoi(e) : 1u << 20, 0x5eed }, A = 1, C = 0, sa = 1664525, sc = 1013904223, n, i, w; put(&a, 81);
    for (n = push[0]; n; n >>= 1) { if (n & 1) { C = C * sa + sc; A *= sa; } sc = sc * sa + sc; sa *= sa; }
    VkCommandBuffer c = begin(); dispatch(c, &o, push, LEN / 256); copy(c, v.b, b.b); end(c); uint64_t t = now(); VkResult r = go(c); t = now() - t; for (i = 0; i < LEN / 4; i++) want[i] = (pat(i, 81) ^ push[1]) * A + C; w = differ("burn", b.cpu, want, LEN / 4);
    STEP(!r && !w, "long dispatch", "result %d, 65536 invocations of %u steps in %llu us, wrong words %u", r, push[0], (unsigned long long)t / 1000, w); if (!r && !w) again("long dispatches again", "burn-again", c, &b, LEN / 4); F(vkDestroyPipeline); if (!r) vkDestroyPipeline(dev, o.p, 0);
}
/* a second program: this one again, with another part, for --seconds; its output goes to DIR/second.txt. Returns once it works. */
static pid_t second(const char *what)
{
    char f[600], g[600], sec[16], *av[12]; int n = 0, i; pid_t p = 0; posix_spawn_file_actions_t fa; if (!out) { STEP(0, "second program", "needs --out"); return 0; }
    snprintf(f, sizeof f, "%s/second.txt", out); snprintf(g, sizeof g, "%s/second-log.txt", out); snprintf(sec, sizeof sec, "%u", seconds); av[n++] = (char *)self; av[n++] = (char *)driver; if (prefix) av[n++] = (char *)prefix;
    av[n++] = (char *)what; av[n++] = "--seconds"; av[n++] = sec; av[n++] = "--out"; av[n++] = (char *)out; av[n] = 0; posix_spawn_file_actions_init(&fa); posix_spawn_file_actions_addopen(&fa, 1, f, O_WRONLY | O_CREAT | O_TRUNC, 0644); posix_spawn_file_actions_addopen(&fa, 2, g, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    i = posix_spawn(&p, self, &fa, 0, av, environ); if (i) { STEP(0, "second program", "start: %s", strerror(i)); return 0; }
    for (i = 0; i < 3000; i++) { char t[8192]; FILE *h = fopen(f, "r"); size_t k = h ? fread(t, 1, sizeof t - 1, h) : 0; if (h) fclose(h); t[k] = 0; if (strstr(t, "-> again")) { say("     the second program works (%s)", what); return p; } if (strstr(t, "nvkwork:")) break; usleep(10000); }
    STEP(0, "second program", "it did not get to work, see second.txt"); return p;
}
static void secondEnd(pid_t p)
{
    char f[600], l[700], res[300] = "no result", more[300] = ""; int st = -1, i; pid_t e = 0; if (!p) return; for (i = 0; i < 9000 && !(e = waitpid(p, &st, WNOHANG)); i++) usleep(10000);
    snprintf(f, sizeof f, "%s/second.txt", out); FILE *h = fopen(f, "r"); while (h && fgets(l, sizeof l, h)) { l[strcspn(l, "\n")] = 0; if (strstr(l, "nvkwork:")) snprintf(res, sizeof res, "%s", l); if (strstr(l, " again  ")) snprintf(more, sizeof more, "%s", l); if (strstr(l, "wrong data:")) say("     second: %s", l + strspn(l, " ")); } if (h) fclose(h);
    if (*more) say("     second: %s", more); STEP(e == p && WIFEXITED(st) && !WEXITSTATUS(st), "second program", "ended with 0x%x%s: %s", st, e == p ? "" : " (still running)", *res ? res + (strncmp(res, "nvkwork: ", 9) ? 0 : 9) : res);
}
static void p_pair(void) { if (!seconds) seconds = 20; pid_t p = second("draw"); if (p && !failed) p_burn(); secondEnd(p); }
static void p_fault(void)
{
    if (!seconds) seconds = 15; pid_t p = second("draw"); if (!p || failed) { secondEnd(p); return; }
    Buf a = buffer(1), b = buffer(1); Comp o = comp(spv_fault_comp, sizeof spv_fault_comp, a.b, b.b); const uint32_t at[2] = { 0, 0x70 }; VkCommandBuffer c = begin(); dispatch(c, &o, at, 1); end(c); say("     -> a shader writes to 0x7000000000, where nothing is mapped");
    if (nvkwork_hook) nvkwork_hook(1); uint64_t t = now(); VkResult r = submit(c, 0, 0, 0, 0, fence), r2 = r ? r : wait_(), r3; t = now() - t; r3 = submit(0, 0, 0, 0, 0, fence); if (!r3) r3 = wait_(); if (nvkwork_hook) nvkwork_hook(0);
    STEP((!r2 || r2 == VK_ERROR_DEVICE_LOST) && r3 == VK_ERROR_DEVICE_LOST && t < 5 * SEC, "fault: device lost", "submit %d, wait %d after %llu us, next submission %d (want %d)", r, r2, (unsigned long long)t / 1000, r3, VK_ERROR_DEVICE_LOST);
    { F(vkDestroyDevice); F(vkDestroyCommandPool); F(vkDestroyFence); F(vkDestroyPipeline); vkDestroyPipeline(dev, o.p, 0); vkDestroyFence(dev, fence, 0); vkDestroyCommandPool(dev, pool, 0); vkDestroyDevice(dev, 0); } dev = 0; { F(vkDestroyInstance); vkDestroyInstance(inst, 0); } inst = 0; pd = 0; bda = 0; seconds = 0; say("     -> a new device");
    setup(driver); p_copy(); p_compute(); p_draw(); seconds = 1; secondEnd(p);
}
int main(int argc, char **argv)
{
    static const struct { const char *n; void (*f)(void); } parts[] = { { "device", p_device }, { "copy", p_copy }, { "sync", p_sync }, { "fill", p_fill }, { "sparse", p_sparse }, { "image", p_image }, { "compute", p_compute }, { "draw", p_draw },
        { "big", p_big }, { "burn", p_burn }, { "pair", p_pair }, { "fault", p_fault }, { "swap", p_swap }, { "layer", p_swap } };
    unsigned k, did = 0; if (argc < 3) { puts("usage: nvkwork DRIVER PART [--console] [--out DIR] [--seconds N]"); return 2; }
    for (k = 3; k < (unsigned)argc; k++) { if (!strcmp(argv[k], "--console")) console = open("/dev/console", O_WRONLY | O_NOCTTY); if (!strcmp(argv[k], "--out") && k + 1 < (unsigned)argc) out = argv[++k]; else if (!strcmp(argv[k], "--seconds") && k + 1 < (unsigned)argc) seconds = (uint32_t)atoi(argv[++k]); }
    self = argv[0]; driver = argv[1]; prefix = getenv("NVKWORK_PREFIX"); bda = !strcmp(argv[2], "fault"); layer = !strcmp(argv[2], "layer"); swap = layer || !strcmp(argv[2], "swap"); if (swap && out) setenv("MESA_VK_WSI_HEADLESS_DUMP", out, 1);
    if (!strcmp(argv[2], "selftest")) { selftest(); return 0; }
    signal(SIGSEGV, crashed); signal(SIGBUS, crashed); signal(SIGABRT, crashed); signal(SIGILL, crashed); signal(SIGTRAP, crashed);
    setup(argv[1]);
    for (k = 0; k < sizeof parts / sizeof *parts; k++) if ((!strcmp(argv[2], "all") && k < 8) || !strcmp(argv[2], parts[k].n)) { parts[k].f(); did++; }
    if (!did) { printf("no part %s\n", argv[2]); return 2; }
    F(vkDeviceWaitIdle); VkResult r = vkDeviceWaitIdle(dev); STEP(!r, "idle at the end", "result %d", r);
    say("     -> destroy the device"); F(vkDestroyCommandPool); F(vkDestroyFence); F(vkDestroyDevice); vkDestroyFence(dev, fence, 0); vkDestroyCommandPool(dev, pool, 0); vkDestroyDevice(dev, 0);
    say("     destroyed"); finish();
}
