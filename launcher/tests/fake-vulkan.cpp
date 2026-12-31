// A Vulkan loader for tst_hardwareinfo: lists the GPUs FAKE_VULKAN_DEVICES names, one per
// "type|vendor hex|device-local MiB|name" entry, entries split by ';' (type: discrete, integrated,
// virtual, cpu or other). FAKE_VULKAN_FAIL=1 makes vkCreateInstance fail; FAKE_VULKAN_APPEARS=1 hides
// the last GPU from the first count, the way one plugged in between the two calls shows.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Device {
    VkPhysicalDeviceType type = VK_PHYSICAL_DEVICE_TYPE_OTHER;
    uint32_t vendor = 0;
    uint64_t mib = 0;
    std::string name;
};

std::vector<Device>& devices()
{
    static std::vector<Device> all;
    return all;
}

std::vector<std::string> split(const std::string& s, char by)
{
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t at; (at = s.find(by, start)) != std::string::npos; start = at + 1)
        out.push_back(s.substr(start, at - start));
    out.push_back(s.substr(start));
    return out;
}

int instanceTag;
int countsAsked = 0;

VKAPI_ATTR VkResult VKAPI_CALL createInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*, VkInstance* instance)
{
    if (const char* fail = std::getenv("FAKE_VULKAN_FAIL"); fail && std::strcmp(fail, "1") == 0)
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    devices().clear();
    countsAsked = 0;
    const char* spec = std::getenv("FAKE_VULKAN_DEVICES");
    for (const std::string& entry : split(spec ? spec : "", ';')) {
        const std::vector<std::string> f = split(entry, '|');
        if (f.size() != 4)
            continue;
        Device d;
        d.type = f[0] == "discrete"     ? VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                 : f[0] == "integrated" ? VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU
                 : f[0] == "virtual"    ? VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU
                 : f[0] == "cpu"        ? VK_PHYSICAL_DEVICE_TYPE_CPU
                                        : VK_PHYSICAL_DEVICE_TYPE_OTHER;
        d.vendor = uint32_t(std::strtoul(f[1].c_str(), nullptr, 16));
        d.mib = std::strtoull(f[2].c_str(), nullptr, 10);
        d.name = f[3];
        devices().push_back(d);
    }
    *instance = reinterpret_cast<VkInstance>(&instanceTag);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL destroyInstance(VkInstance, const VkAllocationCallbacks*) {}

VKAPI_ATTR VkResult VKAPI_CALL enumeratePhysicalDevices(VkInstance, uint32_t* count, VkPhysicalDevice* out)
{
    const char* appears = std::getenv("FAKE_VULKAN_APPEARS");
    const bool hidden = appears && std::strcmp(appears, "1") == 0 && countsAsked == 0 && !devices().empty();
    if (!out)
        ++countsAsked;
    const uint32_t have = uint32_t(devices().size()) - (hidden && !out ? 1 : 0);
    if (!out) {
        *count = have;
        return VK_SUCCESS;
    }
    const uint32_t n = *count < have ? *count : have;
    for (uint32_t i = 0; i < n; ++i)
        out[i] = reinterpret_cast<VkPhysicalDevice>(&devices()[i]);
    *count = n;
    return n < have ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL getProperties(VkPhysicalDevice device, VkPhysicalDeviceProperties* p)
{
    const Device& d = *reinterpret_cast<const Device*>(device);
    *p = {};
    p->vendorID = d.vendor;
    p->deviceType = d.type;
    std::strncpy(p->deviceName, d.name.c_str(), VK_MAX_PHYSICAL_DEVICE_NAME_SIZE - 1);
}

VKAPI_ATTR void VKAPI_CALL getMemory(VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties* m)
{
    const Device& d = *reinterpret_cast<const Device*>(device);
    *m = {};
    // system memory first, as drivers list it beside the card's own
    m->memoryHeapCount = 2;
    m->memoryHeaps[0].size = 16ULL << 30;
    m->memoryHeaps[1].size = d.mib << 20;
    m->memoryHeaps[1].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
}

}

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char* name)
{
    const std::string n = name;
    if (n == "vkCreateInstance")
        return reinterpret_cast<PFN_vkVoidFunction>(&createInstance);
    if (n == "vkDestroyInstance")
        return reinterpret_cast<PFN_vkVoidFunction>(&destroyInstance);
    if (n == "vkEnumeratePhysicalDevices")
        return reinterpret_cast<PFN_vkVoidFunction>(&enumeratePhysicalDevices);
    if (n == "vkGetPhysicalDeviceProperties")
        return reinterpret_cast<PFN_vkVoidFunction>(&getProperties);
    if (n == "vkGetPhysicalDeviceMemoryProperties")
        return reinterpret_cast<PFN_vkVoidFunction>(&getMemory);
    return nullptr;
}
