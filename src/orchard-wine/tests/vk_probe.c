// Does Vulkan work on the Mac's GPU through MoltenVK (Vulkan -> Metal), which Wine uses for
// Direct3D? Loads MoltenVK, reports the device, the features DirectX translation needs and the
// extensions, then clears a 4096x4096 image on the GPU, copies it back and checks the pixels.
//   vk_probe /path/to/libMoltenVK.dylib
// Exit 0 when the pixels are right. Self-contained: the Vulkan types it uses are declared here.
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef void *H;   // dispatchable handles
typedef uint64_t N; // non-dispatchable handles
typedef void (*PFN)(void);
typedef PFN (*GetProc)(H, const char *);

struct AppInfo { uint32_t sType; const void *pNext; const char *app; uint32_t appVer; const char *engine; uint32_t engineVer, api; };
struct InstInfo { uint32_t sType; const void *pNext; uint32_t flags; const struct AppInfo *app; uint32_t nLayers; const char *const *layers; uint32_t nExt; const char *const *ext; };
struct QueueInfo { uint32_t sType; const void *pNext; uint32_t flags, family, count; const float *prio; };
struct DevInfo { uint32_t sType; const void *pNext; uint32_t flags, nQueues; const struct QueueInfo *queues; uint32_t nLayers; const char *const *layers; uint32_t nExt; const char *const *ext; const void *features; };
struct QueueFamily { uint32_t flags, count, timestampBits, gw, gh, gd; };
struct MemType { uint32_t flags, heap; };
struct MemHeap { uint64_t size; uint32_t flags; };
struct MemProps { uint32_t nTypes; struct MemType types[32]; uint32_t nHeaps; struct MemHeap heaps[16]; };
struct ExtProps { char name[256]; uint32_t version; };
struct ImageInfo { uint32_t sType; const void *pNext; uint32_t flags, type, format, w, h, d, mips, layers, samples, tiling, usage, sharing, nQfi; const uint32_t *qfi; uint32_t layout; };
struct BufInfo { uint32_t sType; const void *pNext; uint32_t flags; uint64_t size; uint32_t usage, sharing, nQfi; const uint32_t *qfi; };
struct MemReq { uint64_t size, align; uint32_t bits; };
struct AllocInfo { uint32_t sType; const void *pNext; uint64_t size; uint32_t type; };
struct PoolInfo { uint32_t sType; const void *pNext; uint32_t flags, family; };
struct CbInfo { uint32_t sType; const void *pNext; N pool; uint32_t level, count; };
struct BeginInfo { uint32_t sType; const void *pNext; uint32_t flags; const void *inherit; };
struct Range { uint32_t aspect, mip, nMips, layer, nLayers; };
struct Barrier { uint32_t sType; const void *pNext; uint32_t srcAccess, dstAccess, oldLayout, newLayout, srcQ, dstQ; N image; struct Range range; };
struct Copy { uint64_t offset; uint32_t rowLength, imageHeight; uint32_t aspect, mip, layer, nLayers; int32_t x, y, z; uint32_t w, h, d; };
struct SubmitInfo { uint32_t sType; const void *pNext; uint32_t nWait; const N *wait; const uint32_t *stages; uint32_t nCb; const H *cbs; uint32_t nSignal; const N *signal; };
struct FenceInfo { uint32_t sType; const void *pNext; uint32_t flags; };

#define CHECK(call) do { int32_t r_ = (call); if (r_) { printf("%s failed: %d\n", #call, r_); return 1; } } while (0)

int main(int argc, char **argv) {
    void *lib = dlopen(argc > 1 ? argv[1] : "libMoltenVK.dylib", RTLD_NOW);
    if (!lib) { printf("no MoltenVK: %s\n", dlerror()); return 1; }
    GetProc gip = (GetProc)dlsym(lib, "vkGetInstanceProcAddr");
#define F(ret, name, ...) ret (*name)(__VA_ARGS__) = (ret (*)(__VA_ARGS__))gip(inst, #name)
    H inst = NULL;
    F(int32_t, vkCreateInstance, const struct InstInfo *, const void *, H *);
    struct AppInfo app = {0, NULL, "orchard vk_probe", 1, NULL, 0, (1u << 22) | (2u << 12)};
    struct InstInfo ii = {1, NULL, 0, &app, 0, NULL, 0, NULL};
    CHECK(vkCreateInstance(&ii, NULL, &inst));
    F(int32_t, vkEnumeratePhysicalDevices, H, uint32_t *, H *);
    F(void, vkGetPhysicalDeviceProperties, H, void *);
    F(void, vkGetPhysicalDeviceFeatures, H, uint32_t *);
    F(void, vkGetPhysicalDeviceQueueFamilyProperties, H, uint32_t *, struct QueueFamily *);
    F(void, vkGetPhysicalDeviceMemoryProperties, H, struct MemProps *);
    F(int32_t, vkEnumerateDeviceExtensionProperties, H, const char *, uint32_t *, struct ExtProps *);
    F(int32_t, vkCreateDevice, H, const struct DevInfo *, const void *, H *);

    uint32_t n = 4;
    H pds[4];
    CHECK(vkEnumeratePhysicalDevices(inst, &n, pds));
    if (!n) { printf("no Vulkan device\n"); return 1; }
    H pd = pds[0];
    unsigned char props[4096];
    vkGetPhysicalDeviceProperties(pd, props);
    uint32_t api, drv, vendor, devid, type;
    memcpy(&api, props, 4); memcpy(&drv, props + 4, 4); memcpy(&vendor, props + 8, 4); memcpy(&devid, props + 12, 4); memcpy(&type, props + 16, 4);
    printf("device: %s (vendor %#x, device %#x, type %u), Vulkan %u.%u.%u, %u device(s)\n", (char *)props + 20, vendor, devid, type,
           api >> 22, (api >> 12) & 0x3ff, api & 0xfff, n);
    uint32_t feat[64] = {0};
    vkGetPhysicalDeviceFeatures(pd, feat);
    printf("features: geometry shader %u, tessellation %u, dual-source blend %u, depth clamp %u, multi-viewport %u, BC textures %u, "
           "pipeline statistics %u, vertex stores %u, fragment stores %u\n", feat[4], feat[5], feat[7], feat[11], feat[18], feat[22],
           feat[24], feat[25], feat[26]);
    uint32_t next = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &next, NULL);
    struct ExtProps *ext = calloc(next, sizeof *ext);
    vkEnumerateDeviceExtensionProperties(pd, NULL, &next, ext);
    const char *want[] = {"VK_EXT_transform_feedback", "VK_EXT_robustness2", "VK_EXT_extended_dynamic_state", "VK_KHR_dynamic_rendering",
                          "VK_EXT_custom_border_color", "VK_EXT_depth_clip_enable", "VK_KHR_timeline_semaphore", "VK_EXT_vertex_attribute_divisor",
                          "VK_KHR_portability_subset", NULL};
    int portability = 0;
    printf("%u extensions; of the ones DirectX translation wants:", next);
    for (int k = 0; want[k]; ++k) {
        int has = 0;
        for (uint32_t e = 0; e < next; ++e) has |= !strcmp(ext[e].name, want[k]);
        printf(" %s %s;", want[k] + 3, has ? "yes" : "NO");
        if (!strcmp(want[k], "VK_KHR_portability_subset")) portability = has;
    }
    printf("\n");

    uint32_t nq = 16;
    struct QueueFamily qf[16];
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    uint32_t family = 0;
    while (family < nq && !(qf[family].flags & 1)) ++family;   // graphics
    float prio = 1;
    struct QueueInfo qi = {2, NULL, 0, family, 1, &prio};
    const char *dext[] = {"VK_KHR_portability_subset"};
    struct DevInfo di = {3, NULL, 0, 1, &qi, 0, NULL, portability ? 1u : 0u, dext, NULL};
    H dev;
    CHECK(vkCreateDevice(pd, &di, NULL, &dev));
#undef F
#define F(ret, name, ...) ret (*name)(__VA_ARGS__) = (ret (*)(__VA_ARGS__))gip(inst, #name)
    F(void, vkGetDeviceQueue, H, uint32_t, uint32_t, H *);
    F(int32_t, vkCreateImage, H, const struct ImageInfo *, const void *, N *);
    F(int32_t, vkCreateBuffer, H, const struct BufInfo *, const void *, N *);
    F(void, vkGetImageMemoryRequirements, H, N, struct MemReq *);
    F(void, vkGetBufferMemoryRequirements, H, N, struct MemReq *);
    F(int32_t, vkAllocateMemory, H, const struct AllocInfo *, const void *, N *);
    F(int32_t, vkBindImageMemory, H, N, N, uint64_t);
    F(int32_t, vkBindBufferMemory, H, N, N, uint64_t);
    F(int32_t, vkCreateCommandPool, H, const struct PoolInfo *, const void *, N *);
    F(int32_t, vkAllocateCommandBuffers, H, const struct CbInfo *, H *);
    F(int32_t, vkBeginCommandBuffer, H, const struct BeginInfo *);
    F(int32_t, vkEndCommandBuffer, H);
    F(void, vkCmdPipelineBarrier, H, uint32_t, uint32_t, uint32_t, uint32_t, const void *, uint32_t, const void *, uint32_t, const struct Barrier *);
    F(void, vkCmdClearColorImage, H, N, uint32_t, const float *, uint32_t, const struct Range *);
    F(void, vkCmdCopyImageToBuffer, H, N, uint32_t, N, uint32_t, const struct Copy *);
    F(int32_t, vkCreateFence, H, const struct FenceInfo *, const void *, N *);
    F(int32_t, vkQueueSubmit, H, uint32_t, const struct SubmitInfo *, N);
    F(int32_t, vkWaitForFences, H, uint32_t, const N *, uint32_t, uint64_t);
    F(int32_t, vkMapMemory, H, N, uint64_t, uint64_t, uint32_t, void **);

    struct MemProps mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    uint64_t vram = 0;
    for (uint32_t h = 0; h < mp.nHeaps; ++h) if (mp.heaps[h].flags & 1) vram += mp.heaps[h].size;
    printf("memory: %u types, %u heaps, %llu MB device-local\n", mp.nTypes, mp.nHeaps, (unsigned long long)(vram >> 20));

    const uint32_t W = 4096, Hh = 4096;
    H q;
    vkGetDeviceQueue(dev, family, 0, &q);
    struct ImageInfo ci = {14, NULL, 0, 1, 37 /*R8G8B8A8_UNORM*/, W, Hh, 1, 1, 1, 1, 0 /*optimal*/, 1 | 2, 0, 0, NULL, 0};
    N img, buf, imem, bmem;
    CHECK(vkCreateImage(dev, &ci, NULL, &img));
    struct BufInfo bi = {12, NULL, 0, (uint64_t)W * Hh * 4, 2, 0, 0, NULL};
    CHECK(vkCreateBuffer(dev, &bi, NULL, &buf));
    struct MemReq ir, br;
    vkGetImageMemoryRequirements(dev, img, &ir);
    vkGetBufferMemoryRequirements(dev, buf, &br);
    uint32_t it = 99, bt = 99;
    for (uint32_t k = 0; k < mp.nTypes; ++k) {
        if (it == 99 && (ir.bits >> k & 1) && (mp.types[k].flags & 1)) it = k;          // device-local
        if (bt == 99 && (br.bits >> k & 1) && (mp.types[k].flags & 6) == 6) bt = k;      // host-visible, coherent
    }
    if (it == 99 || bt == 99) { printf("no suitable memory types\n"); return 1; }
    struct AllocInfo ai = {5, NULL, ir.size, it}, ab = {5, NULL, br.size, bt};
    CHECK(vkAllocateMemory(dev, &ai, NULL, &imem));
    CHECK(vkAllocateMemory(dev, &ab, NULL, &bmem));
    CHECK(vkBindImageMemory(dev, img, imem, 0));
    CHECK(vkBindBufferMemory(dev, buf, bmem, 0));
    struct PoolInfo pi = {39, NULL, 0, family};
    N pool;
    CHECK(vkCreateCommandPool(dev, &pi, NULL, &pool));
    struct CbInfo cbi = {40, NULL, pool, 0, 1};
    H cb;
    CHECK(vkAllocateCommandBuffers(dev, &cbi, &cb));
    struct BeginInfo bgi = {42, NULL, 1, NULL};
    CHECK(vkBeginCommandBuffer(cb, &bgi));
    struct Range range = {1, 0, 1, 0, 1};
    struct Barrier b1 = {45, NULL, 0, 0x1000 /*transfer write*/, 0, 7, ~0u, ~0u, img, range};
    vkCmdPipelineBarrier(cb, 1, 0x1000, 0, 0, NULL, 0, NULL, 1, &b1);
    float color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    vkCmdClearColorImage(cb, img, 7, color, 1, &range);
    struct Barrier b2 = {45, NULL, 0x1000, 0x800 /*transfer read*/, 7, 6, ~0u, ~0u, img, range};
    vkCmdPipelineBarrier(cb, 0x1000, 0x1000, 0, 0, NULL, 0, NULL, 1, &b2);
    struct Copy cp = {0, 0, 0, 1, 0, 0, 1, 0, 0, 0, W, Hh, 1};
    vkCmdCopyImageToBuffer(cb, img, 6, buf, 1, &cp);
    CHECK(vkEndCommandBuffer(cb));
    struct FenceInfo fi = {8, NULL, 0};
    N fence;
    CHECK(vkCreateFence(dev, &fi, NULL, &fence));
    struct SubmitInfo si = {4, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(vkQueueSubmit(q, 1, &si, fence));
    CHECK(vkWaitForFences(dev, 1, &fence, 1, 10000000000ull));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    unsigned char *px;
    CHECK(vkMapMemory(dev, bmem, 0, (uint64_t)W * Hh * 4, 0, (void **)&px));
    uint64_t wrong = 0;
    for (uint64_t k = 0; k < (uint64_t)W * Hh; k += 997)
        if (abs(px[k * 4] - 64) > 1 || abs(px[k * 4 + 1] - 128) > 1 || abs(px[k * 4 + 2] - 191) > 1 || px[k * 4 + 3] != 255) ++wrong;
    printf("cleared and read back %ux%u on the GPU in %.1f ms: first pixel %u,%u,%u,%u, %llu wrong of the sampled\n", W, Hh,
           (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6, px[0], px[1], px[2], px[3], (unsigned long long)wrong);
    return wrong ? 1 : 0;
}
