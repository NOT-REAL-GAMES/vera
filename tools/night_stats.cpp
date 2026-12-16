// Offline driver statistics for the fused night compute shaders. This executable
// does not submit work. Never enable CAPTURE_STATISTICS during timing.
#include "core.hpp"
#include <fstream>
#include <iostream>
#include <iomanip>

using namespace vera;
namespace {
struct Driver {
    VkInstance instance{};
    VkDevice device{};
    ~Driver() {
        if (device)
            vkDestroyDevice(device, nullptr);
        if (instance)
            vkDestroyInstance(instance, nullptr);
    }
    void init(unsigned index) {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_4;
        VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ii.pApplicationInfo = &app;
        VK(vkCreateInstance(&ii, nullptr, &instance));
        uint32_t count = 0;
        VK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
        std::vector<VkPhysicalDevice> gpus(count);
        VK(vkEnumeratePhysicalDevices(instance, &count, gpus.data()));
        VkPhysicalDevice gpu = gpus.at(index);
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu, &props);
        std::cerr << props.deviceName << " driver=" << props.driverVersion << '\n';
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, nullptr);
        std::vector<VkQueueFamilyProperties> queues(count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, queues.data());
        uint32_t family = 0;
        while (family < count && !(queues[family].queueFlags & VK_QUEUE_COMPUTE_BIT))
            ++family;
        require(family < count, "no compute queue");
        float priority = 1;
        VkDeviceQueueCreateInfo q{
            VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
        VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR stats{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR, nullptr, VK_TRUE};
        VkPhysicalDeviceRayQueryFeaturesKHR rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
                                               &stats, VK_TRUE};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR as{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq, VK_TRUE};
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &as};
        f13.maintenance4 = VK_TRUE;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
        f12.bufferDeviceAddress = VK_TRUE;
        const char *extensions[] = {VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME,
                                    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
                                    VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
        VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12};
        ci.queueCreateInfoCount = 1;
        ci.pQueueCreateInfos = &q;
        ci.ppEnabledExtensionNames = extensions;
        ci.enabledExtensionCount = std::size(extensions);
        VK(vkCreateDevice(gpu, &ci, nullptr, &device));
    }
    void inspect(const char *path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        auto bytes = file.tellg();
        require(bytes > 0 && bytes % 4 == 0, "invalid SPIR-V file");
        std::vector<uint32_t> data(size_t(bytes) / 4);
        file.seekg(0);
        require(bool(file.read(reinterpret_cast<char *>(data.data()), bytes)), "incomplete SPIR-V");
        VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, size_t(bytes),
                                    data.data()};
        Handle<VkShaderModule, vkDestroyShaderModule> module;
        VK(vkCreateShaderModule(device, &mc, nullptr, module.put(device)));
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (uint32_t i = 0; i <= 26; ++i) {
            auto type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            if (i == 3)
                type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            else if (i == 6 || i == 11)
                type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            else if ((i >= 5 && i <= 10) || i == 15)
                type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            else if (i >= 12 && i <= 14)
                type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
            else if (i == 17)
                type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            bindings.push_back({i, type, 1, VK_SHADER_STAGE_COMPUTE_BIT});
        }
        SetLayout set;
        VkDescriptorSetLayoutCreateInfo ds{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                           uint32_t(bindings.size()), bindings.data()};
        VK(vkCreateDescriptorSetLayout(device, &ds, nullptr, set.put(device)));
        Layout layout;
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 128};
        VkPipelineLayoutCreateInfo l{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set.h, 1, &range};
        VK(vkCreatePipelineLayout(device, &l, nullptr, layout.put(device)));
        Pipeline pipeline;
        VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        info.layout = layout;
        info.flags = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
        info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                      nullptr,
                      0,
                      VK_SHADER_STAGE_COMPUTE_BIT,
                      module,
                      "csFull"};
        VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, pipeline.put(device)));
        auto get = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
            vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
        require(get, "driver does not support executable statistics");
        VkPipelineExecutableInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, nullptr, pipeline, 0};
        uint32_t n = 0;
        VK(get(device, &pi, &n, nullptr));
        std::vector<VkPipelineExecutableStatisticKHR> stats(
            n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
        VK(get(device, &pi, &n, stats.data()));
        for (auto &s : stats) {
            std::cout << std::quoted(path) << ',' << std::quoted(s.name) << ',';
            switch (s.format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:
                std::cout << s.value.b32;
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:
                std::cout << s.value.i64;
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:
                std::cout << s.value.u64;
                break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR:
                std::cout << s.value.f64;
                break;
            default:
                throw std::runtime_error("unsupported statistic");
            }
            std::cout << '\n';
        }
    }
};
} // namespace
int main(int argc, char **argv) try {
    require(argc > 2, "usage: vera-night-stats GPU_INDEX csNightFast1.spv ...");
    Driver driver;
    driver.init(std::stoul(argv[1]));
    std::cout << "module,metric,value\n";
    for (int i = 2; i < argc; ++i)
        driver.inspect(argv[i]);
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
