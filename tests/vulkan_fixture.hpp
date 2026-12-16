#pragma once
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <vulkan/vulkan.hpp>

namespace vera_test {
inline void expect(bool ok, const char *message) {
    if (!ok)
        throw std::runtime_error(message);
}
struct TestContext {
    vk::UniqueInstance instance;
    vk::PhysicalDevice gpu;
    vk::UniqueDevice device;
    vk::Queue queue;
    vk::UniqueCommandPool pool;
    vk::UniqueCommandBuffer cmd;
    vk::PhysicalDeviceMemoryProperties memory;
    vk::UniqueQueryPool stamps;
    float period;
    TestContext() {
        vk::ApplicationInfo app("vera compute test", 1, nullptr, 0, VK_API_VERSION_1_4);
        instance = vk::createInstanceUnique(vk::InstanceCreateInfo({}, &app));
        auto gpus = instance->enumeratePhysicalDevices();
        expect(!gpus.empty(), "no Vulkan GPU");
        gpu = gpus.front();
        auto props = gpu.getProperties();
        period = props.limits.timestampPeriod;
        std::cout << props.deviceName << '\n';
        memory = gpu.getMemoryProperties();
        auto families = gpu.getQueueFamilyProperties();
        uint32_t family = 0;
        while (family < families.size() && !(families[family].queueFlags & vk::QueueFlagBits::eCompute))
            ++family;
        expect(family < families.size(), "missing compute queue");
        float priority = 1;
        vk::DeviceQueueCreateInfo q({}, family, 1, &priority);
        vk::PhysicalDeviceVulkan13Features f;
        f.setSynchronization2(true).setMaintenance4(true);
        vk::DeviceCreateInfo d({}, q);
        d.setPNext(&f);
        device = gpu.createDeviceUnique(d);
        queue = device->getQueue(family, 0);
        pool = device->createCommandPoolUnique({vk::CommandPoolCreateFlagBits::eResetCommandBuffer, family});
        cmd = std::move(
            device->allocateCommandBuffersUnique({*pool, vk::CommandBufferLevel::ePrimary, 1}).front());
        if (families[family].timestampValidBits == 64)
            stamps = device->createQueryPoolUnique({{}, vk::QueryType::eTimestamp, 2});
    }
    vk::UniqueDeviceMemory allocate(vk::MemoryRequirements req, vk::MemoryPropertyFlags flags) {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags)
                return device->allocateMemoryUnique({req.size, i});
        throw std::runtime_error("no suitable memory");
    }
};

inline std::vector<uint32_t> shader(const char *path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    auto size = file.tellg();
    expect(size > 0 && size % 4 == 0, "missing or invalid SPIR-V");
    std::vector<uint32_t> code(size_t(size) / 4);
    file.seekg(0);
    expect(static_cast<bool>(file.read(reinterpret_cast<char *>(code.data()), size)), "truncated SPIR-V");
    return code;
}
} // namespace vera_test
