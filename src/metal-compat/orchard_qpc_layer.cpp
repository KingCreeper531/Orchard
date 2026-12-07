// Orchard QPC time-domain layer.
//
// Orchard's Metal translator (metal2vulkan-runtime) refuses any Vulkan device that cannot calibrate
// its timestamps against Windows' QueryPerformanceCounter (VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER).
// Mesa's software driver (lavapipe) offers everything else the translator needs, but on Windows it
// lists only its own device clock. This layer sits between the translator and the driver and adds
// that one time domain: it lists QUERY_PERFORMANCE_COUNTER among the driver's time domains, and in
// vkGetCalibratedTimestamps answers for it itself with QueryPerformanceCounter(), read just before
// and after the driver's own reading (the deviation it reports covers that window).
//
// Self-contained: the few Vulkan and loader-interface types it needs are declared below.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

#define VKAPI __stdcall
typedef int32_t VkResult;
typedef uint32_t VkStructureType;
typedef struct VkInstance_T* VkInstance;
typedef struct VkPhysicalDevice_T* VkPhysicalDevice;
typedef struct VkDevice_T* VkDevice;
typedef void (VKAPI* PFN_vkVoidFunction)(void);
typedef PFN_vkVoidFunction (VKAPI* PFN_vkGetInstanceProcAddr)(VkInstance, const char*);
typedef PFN_vkVoidFunction (VKAPI* PFN_vkGetDeviceProcAddr)(VkDevice, const char*);
typedef PFN_vkVoidFunction (VKAPI* PFN_GetPhysicalDeviceProcAddr)(VkInstance, const char*);

enum : int32_t { VK_SUCCESS = 0, VK_INCOMPLETE = 5, VK_ERROR_INITIALIZATION_FAILED = -3, VK_ERROR_LAYER_NOT_PRESENT = -6 };
enum : uint32_t { VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO = 47, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO = 48 };
enum : uint32_t { VK_LAYER_LINK_INFO = 0 };
enum : uint32_t { VK_TIME_DOMAIN_QPC = 3 };

struct VkBase { VkStructureType sType; const void* pNext; };
struct VkLayerInstanceLink {
    VkLayerInstanceLink* pNext;
    PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
    PFN_GetPhysicalDeviceProcAddr pfnNextGetPhysicalDeviceProcAddr;
};
struct VkLayerInstanceCreateInfo {
    VkStructureType sType; const void* pNext; uint32_t function;
    union { VkLayerInstanceLink* pLayerInfo; void* other[2]; } u;
};
struct VkLayerDeviceLink {
    VkLayerDeviceLink* pNext;
    PFN_vkGetInstanceProcAddr pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr pfnNextGetDeviceProcAddr;
};
struct VkLayerDeviceCreateInfo {
    VkStructureType sType; const void* pNext; uint32_t function;
    union { VkLayerDeviceLink* pLayerInfo; void* other; } u;
};
struct VkNegotiateLayerInterface {
    uint32_t sType; void* pNext; uint32_t loaderLayerInterfaceVersion;
    PFN_vkGetInstanceProcAddr pfnGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr pfnGetDeviceProcAddr;
    PFN_GetPhysicalDeviceProcAddr pfnGetPhysicalDeviceProcAddr;
};
struct VkCalibratedTimestampInfo { VkStructureType sType; const void* pNext; uint32_t timeDomain; };
struct VkLayerProperties { char layerName[256]; uint32_t specVersion; uint32_t implementationVersion; char description[256]; };
struct VkExtensionProperties { char extensionName[256]; uint32_t specVersion; };

typedef VkResult (VKAPI* PFN_vkCreateInstance)(const void*, const void*, VkInstance*);
typedef void (VKAPI* PFN_vkDestroyInstance)(VkInstance, const void*);
typedef VkResult (VKAPI* PFN_vkCreateDevice)(VkPhysicalDevice, const void*, const void*, VkDevice*);
typedef void (VKAPI* PFN_vkDestroyDevice)(VkDevice, const void*);
typedef VkResult (VKAPI* PFN_TimeDomains)(VkPhysicalDevice, uint32_t*, uint32_t*);
typedef VkResult (VKAPI* PFN_Calibrated)(VkDevice, uint32_t, const VkCalibratedTimestampInfo*, uint64_t*, uint64_t*);
typedef VkResult (VKAPI* PFN_EnumDevExt)(VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);

static const char kLayerName[] = "VK_LAYER_ORCHARD_qpc_timestamps";

namespace {
std::mutex g_lock;
void* key(const void* dispatchable) { return *(void* const*)dispatchable; }

struct InstanceData { VkInstance instance; PFN_vkGetInstanceProcAddr gipa; PFN_TimeDomains td_khr, td_ext; PFN_EnumDevExt enum_dev_ext; };
struct DeviceData { PFN_vkGetDeviceProcAddr gdpa; PFN_Calibrated cal_khr, cal_ext; };
std::unordered_map<void*, InstanceData> g_instances;  // by the instance's dispatch key
std::unordered_map<void*, DeviceData> g_devices;      // by the device's dispatch key
InstanceData g_last{};                                // physical devices map to the instance that made them; one instance is the common case

InstanceData* instance_for(VkInstance i) {
    auto it = g_instances.find(key(i));
    return it == g_instances.end() ? nullptr : &it->second;
}
InstanceData* instance_for_pd(VkPhysicalDevice pd) {
    auto it = g_instances.find(key(pd));
    return it != g_instances.end() ? &it->second : (g_last.gipa ? &g_last : nullptr);
}
DeviceData* device_for(VkDevice d) {
    auto it = g_devices.find(key(d));
    return it == g_devices.end() ? nullptr : &it->second;
}

VkResult add_qpc(PFN_TimeDomains next, VkPhysicalDevice pd, uint32_t* count, uint32_t* out) {
    uint32_t n = 0;
    VkResult r = next(pd, &n, nullptr);
    if (r < 0) return r;
    std::vector<uint32_t> v(n);
    if (n) { r = next(pd, &n, v.data()); if (r < 0) return r; v.resize(n); }
    bool has = false;
    for (uint32_t d : v) has |= d == VK_TIME_DOMAIN_QPC;
    if (!has) v.push_back(VK_TIME_DOMAIN_QPC);
    if (!out) { *count = (uint32_t)v.size(); return VK_SUCCESS; }
    const uint32_t k = *count < v.size() ? *count : (uint32_t)v.size();
    std::memcpy(out, v.data(), k * sizeof(uint32_t));
    *count = k;
    return k < v.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VkResult VKAPI td_khr(VkPhysicalDevice pd, uint32_t* c, uint32_t* o) {
    InstanceData* d; { std::lock_guard<std::mutex> l(g_lock); d = instance_for_pd(pd); }
    PFN_TimeDomains next = d ? (d->td_khr ? d->td_khr : d->td_ext) : nullptr;
    return next ? add_qpc(next, pd, c, o) : VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI td_ext(VkPhysicalDevice pd, uint32_t* c, uint32_t* o) {
    InstanceData* d; { std::lock_guard<std::mutex> l(g_lock); d = instance_for_pd(pd); }
    PFN_TimeDomains next = d ? (d->td_ext ? d->td_ext : d->td_khr) : nullptr;
    return next ? add_qpc(next, pd, c, o) : VK_ERROR_INITIALIZATION_FAILED;
}

VkResult calibrated(PFN_Calibrated next, VkDevice dev, uint32_t n, const VkCalibratedTimestampInfo* infos,
                    uint64_t* stamps, uint64_t* max_dev) {
    std::vector<VkCalibratedTimestampInfo> fwd;
    std::vector<uint32_t> at;
    for (uint32_t i = 0; i < n; ++i)
        if (infos[i].timeDomain != VK_TIME_DOMAIN_QPC) { fwd.push_back(infos[i]); at.push_back(i); }
    LARGE_INTEGER freq, a, b;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&a);
    uint64_t dev_dev = 0;
    if (!fwd.empty()) {
        std::vector<uint64_t> t(fwd.size());
        const VkResult r = next(dev, (uint32_t)fwd.size(), fwd.data(), t.data(), &dev_dev);
        if (r < 0) return r;
        for (size_t j = 0; j < at.size(); ++j) stamps[at[j]] = t[j];
    }
    QueryPerformanceCounter(&b);
    const uint64_t mid = (uint64_t)(a.QuadPart + (b.QuadPart - a.QuadPart) / 2);
    for (uint32_t i = 0; i < n; ++i)
        if (infos[i].timeDomain == VK_TIME_DOMAIN_QPC) stamps[i] = mid;
    // The window the QPC reading came from, in nanoseconds, at least one QPC tick.
    uint64_t window = (uint64_t)((b.QuadPart - a.QuadPart + 1) * 1000000000LL / freq.QuadPart);
    if (max_dev) *max_dev = dev_dev > window ? dev_dev : window;
    return VK_SUCCESS;
}
VkResult VKAPI cal_khr(VkDevice d, uint32_t n, const VkCalibratedTimestampInfo* i, uint64_t* t, uint64_t* m) {
    DeviceData* dd; { std::lock_guard<std::mutex> l(g_lock); dd = device_for(d); }
    PFN_Calibrated next = dd ? (dd->cal_khr ? dd->cal_khr : dd->cal_ext) : nullptr;
    return next ? calibrated(next, d, n, i, t, m) : VK_ERROR_INITIALIZATION_FAILED;
}
VkResult VKAPI cal_ext(VkDevice d, uint32_t n, const VkCalibratedTimestampInfo* i, uint64_t* t, uint64_t* m) {
    DeviceData* dd; { std::lock_guard<std::mutex> l(g_lock); dd = device_for(d); }
    PFN_Calibrated next = dd ? (dd->cal_ext ? dd->cal_ext : dd->cal_khr) : nullptr;
    return next ? calibrated(next, d, n, i, t, m) : VK_ERROR_INITIALIZATION_FAILED;
}

VkResult VKAPI create_instance(const void* ci, const void* alloc, VkInstance* out) {
    auto* link = (VkLayerInstanceCreateInfo*)((const VkBase*)ci)->pNext;
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = (VkLayerInstanceCreateInfo*)link->pNext;
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr next = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    auto create = (PFN_vkCreateInstance)next(nullptr, "vkCreateInstance");
    if (!create) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult r = create(ci, alloc, out);
    if (r != VK_SUCCESS) return r;
    InstanceData d{};
    d.instance = *out;
    d.gipa = next;
    d.td_khr = (PFN_TimeDomains)next(*out, "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR");
    d.td_ext = (PFN_TimeDomains)next(*out, "vkGetPhysicalDeviceCalibrateableTimeDomainsEXT");
    d.enum_dev_ext = (PFN_EnumDevExt)next(*out, "vkEnumerateDeviceExtensionProperties");
    std::lock_guard<std::mutex> l(g_lock);
    g_instances[key(*out)] = d;
    g_last = d;
    return r;
}

void VKAPI destroy_instance(VkInstance i, const void* alloc) {
    PFN_vkDestroyInstance next = nullptr;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (InstanceData* d = instance_for(i)) next = (PFN_vkDestroyInstance)d->gipa(i, "vkDestroyInstance");
    }
    if (next) next(i, alloc);
    std::lock_guard<std::mutex> l(g_lock);
    g_instances.erase(key(i));
}

VkResult VKAPI create_device(VkPhysicalDevice pd, const void* ci, const void* alloc, VkDevice* out) {
    auto* link = (VkLayerDeviceCreateInfo*)((const VkBase*)ci)->pNext;
    while (link && !(link->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO && link->function == VK_LAYER_LINK_INFO))
        link = (VkLayerDeviceCreateInfo*)link->pNext;
    if (!link) return VK_ERROR_INITIALIZATION_FAILED;
    PFN_vkGetInstanceProcAddr next_gipa = link->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr next_gdpa = link->u.pLayerInfo->pfnNextGetDeviceProcAddr;
    link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    VkInstance inst;
    { std::lock_guard<std::mutex> l(g_lock); InstanceData* d = instance_for_pd(pd); inst = d ? d->instance : nullptr; }
    auto create = (PFN_vkCreateDevice)next_gipa(inst, "vkCreateDevice");
    if (!create) return VK_ERROR_INITIALIZATION_FAILED;
    const VkResult r = create(pd, ci, alloc, out);
    if (r != VK_SUCCESS) return r;
    DeviceData d{};
    d.gdpa = next_gdpa;
    d.cal_khr = (PFN_Calibrated)next_gdpa(*out, "vkGetCalibratedTimestampsKHR");
    d.cal_ext = (PFN_Calibrated)next_gdpa(*out, "vkGetCalibratedTimestampsEXT");
    std::lock_guard<std::mutex> l(g_lock);
    g_devices[key(*out)] = d;
    return r;
}

void VKAPI destroy_device(VkDevice dev, const void* alloc) {
    PFN_vkDestroyDevice next = nullptr;
    {
        std::lock_guard<std::mutex> l(g_lock);
        if (DeviceData* d = device_for(dev)) next = (PFN_vkDestroyDevice)d->gdpa(dev, "vkDestroyDevice");
    }
    if (next) next(dev, alloc);
    std::lock_guard<std::mutex> l(g_lock);
    g_devices.erase(key(dev));
}

VkResult VKAPI enum_instance_layers(uint32_t* count, VkLayerProperties* props) {
    if (!props) { *count = 1; return VK_SUCCESS; }
    if (*count < 1) return VK_INCOMPLETE;
    std::memset(props, 0, sizeof(*props));
    std::strcpy(props->layerName, kLayerName);
    props->specVersion = (1u << 22) | (4u << 12);
    props->implementationVersion = 1;
    std::strcpy(props->description, "Adds the QueryPerformanceCounter time domain for Orchard");
    *count = 1;
    return VK_SUCCESS;
}
VkResult VKAPI enum_instance_ext(const char* layer, uint32_t* count, VkExtensionProperties*) {
    if (layer && std::strcmp(layer, kLayerName) == 0) { *count = 0; return VK_SUCCESS; }
    return VK_ERROR_LAYER_NOT_PRESENT;
}
VkResult VKAPI enum_device_ext(VkPhysicalDevice pd, const char* layer, uint32_t* count, VkExtensionProperties* props) {
    if (layer && std::strcmp(layer, kLayerName) == 0) { *count = 0; return VK_SUCCESS; }
    InstanceData* d; { std::lock_guard<std::mutex> l(g_lock); d = instance_for_pd(pd); }
    return d && d->enum_dev_ext ? d->enum_dev_ext(pd, layer, count, props) : VK_ERROR_INITIALIZATION_FAILED;
}

PFN_vkVoidFunction VKAPI get_device_proc(VkDevice dev, const char* name);

PFN_vkVoidFunction own(const char* n) {
#define OWN(s, f) if (std::strcmp(n, s) == 0) return (PFN_vkVoidFunction)&f
    OWN("vkCreateDevice", create_device);
    OWN("vkDestroyDevice", destroy_device);
    OWN("vkGetDeviceProcAddr", get_device_proc);
    OWN("vkGetCalibratedTimestampsKHR", cal_khr);
    OWN("vkGetCalibratedTimestampsEXT", cal_ext);
#undef OWN
    return nullptr;
}

PFN_vkVoidFunction VKAPI get_instance_proc(VkInstance inst, const char* n);

PFN_vkVoidFunction VKAPI get_device_proc(VkDevice dev, const char* n) {
    DeviceData* d; { std::lock_guard<std::mutex> l(g_lock); d = device_for(dev); }
    if (!d) return nullptr;
    if (std::strcmp(n, "vkGetDeviceProcAddr") == 0) return (PFN_vkVoidFunction)&get_device_proc;
    if (std::strcmp(n, "vkDestroyDevice") == 0) return (PFN_vkVoidFunction)&destroy_device;
    if (std::strcmp(n, "vkGetCalibratedTimestampsKHR") == 0 && (d->cal_khr || d->cal_ext)) return (PFN_vkVoidFunction)&cal_khr;
    if (std::strcmp(n, "vkGetCalibratedTimestampsEXT") == 0 && (d->cal_khr || d->cal_ext)) return (PFN_vkVoidFunction)&cal_ext;
    return d->gdpa(dev, n);
}

PFN_vkVoidFunction VKAPI get_instance_proc(VkInstance inst, const char* n) {
#define OWN(s, f) if (std::strcmp(n, s) == 0) return (PFN_vkVoidFunction)&f
    OWN("vkGetInstanceProcAddr", get_instance_proc);
    OWN("vkCreateInstance", create_instance);
    OWN("vkEnumerateInstanceLayerProperties", enum_instance_layers);
    OWN("vkEnumerateInstanceExtensionProperties", enum_instance_ext);
#undef OWN
    if (!inst) return nullptr;
    InstanceData* d; { std::lock_guard<std::mutex> l(g_lock); d = instance_for(inst); }
    if (!d) return nullptr;
#define OWN(s, f) if (std::strcmp(n, s) == 0) return (PFN_vkVoidFunction)&f
    OWN("vkDestroyInstance", destroy_instance);
    OWN("vkEnumerateDeviceExtensionProperties", enum_device_ext);
    OWN("vkCreateDevice", create_device);
    OWN("vkGetDeviceProcAddr", get_device_proc);
    if (d->td_khr || d->td_ext) {
        OWN("vkGetPhysicalDeviceCalibrateableTimeDomainsKHR", td_khr);
        OWN("vkGetPhysicalDeviceCalibrateableTimeDomainsEXT", td_ext);
    }
#undef OWN
    if (PFN_vkVoidFunction f = own(n)) return f;  // device-level entry points asked for through the instance
    return d->gipa(inst, n);
}
}  // namespace

extern "C" __declspec(dllexport) VkResult VKAPI vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* v) {
    if (!v || v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = 2;
    v->pfnGetInstanceProcAddr = &get_instance_proc;
    v->pfnGetDeviceProcAddr = &get_device_proc;
    v->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI vkGetInstanceProcAddr(VkInstance i, const char* n) { return get_instance_proc(i, n); }
extern "C" __declspec(dllexport) PFN_vkVoidFunction VKAPI vkGetDeviceProcAddr(VkDevice d, const char* n) { return get_device_proc(d, n); }
extern "C" __declspec(dllexport) VkResult VKAPI vkEnumerateInstanceLayerProperties(uint32_t* c, VkLayerProperties* p) { return enum_instance_layers(c, p); }
extern "C" __declspec(dllexport) VkResult VKAPI vkEnumerateInstanceExtensionProperties(const char* l, uint32_t* c, VkExtensionProperties* p) { return enum_instance_ext(l, c, p); }
