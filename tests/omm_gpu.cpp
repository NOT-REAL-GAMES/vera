#include "core.hpp"
#include "rays.hpp"
#include "checkMicromap.hpp"
#include <vera/assets.hpp>
#include <cstdlib>
#include <iostream>
#include <string_view>

using namespace vera;

int main(int argc, char **argv) try {

    Context ctx;
    VeraConfig config{};
    config.gpu = argc > 1 ? unsigned(std::stoul(argv[1])) : 0;
    config.flags = VERA_ENABLE_RT | VERA_POINT_LIGHTS | VERA_RESTIR_DI | VERA_RESTIR_FAST;
    if (std::getenv("VERA_TEST_VALIDATE"))
        config.flags |= VERA_VALIDATE;
    ctx.init(config);
    const auto d = ctx.device;
    assets::Scene scene;
    scene.revision = 1;

    if (!ctx.opacityMicromap)
        return 77;
    VkPhysicalDeviceOpacityMicromapPropertiesEXT caps{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &caps};
    vkGetPhysicalDeviceProperties2(ctx.physical, &props);
    if (caps.maxOpacity4StateSubdivisionLevel < 5)
        return 77;
    // Two equal quads and one shifted across a repeat seam. Rays land at
    // texel centers, so both hardware and shader results have an exact oracle.
    auto &m = scene.materials.emplace_back().values;
    m[assets::Material::alpha_cutoff] = .5f;
    m[assets::Material::texture_width] = m[assets::Material::texture_height] = 1024;
    for (unsigned y = 0; y < 1024; ++y)
        for (unsigned x = 0; x < 1024; ++x)
            scene.texels.push_back((x < 100 || ((x / 127 + y / 257) % 2) || (y > 900 && x % 4 == 1)) ? ~0u
                                                                                                     : 0u);
    for (unsigned i = 0; i < 3; ++i) {
        for (auto xy : {std::pair{0, 0}, std::pair{1, 0}, std::pair{1, 1}, std::pair{0, 1}}) {
            const float x = xy.first, y = xy.second;
            scene.vertices.push_back({{x + float(i), 1, y}, {0, 1, 0}, {x - (i == 2 ? .25f : 0.f), y}, 0});
        }
        for (auto j : {0, 1, 2, 0, 2, 3})
            scene.indices.push_back(4 * i + j);
    }
    constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    constexpr auto input = storage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    Buffer verts, idx, texels, read;
    verts.init(ctx, sizeof(assets::Vertex) * scene.vertices.size(), input | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
               true, scene.vertices.data());
    idx.init(ctx, sizeof(uint32_t) * scene.indices.size(), input | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true,
             scene.indices.data());
    texels.init(ctx, sizeof(uint32_t) * scene.texels.size(), storage, true, scene.texels.data());
    constexpr unsigned words = 3072 * 1024;
    read.init(ctx, words * sizeof(uint32_t), storage);
    Rays rays(ctx.physical, d, verts.buffer, uint32_t(scene.vertices.size()), idx.buffer,
              uint32_t(scene.indices.size()), &scene, {}, true);

    constexpr auto cf = VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr auto ssbo = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr auto acc = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {3, acc, 1, cf, nullptr}, {4, ssbo, 1, cf, nullptr}, {12, ssbo, 1, cf, nullptr}};
    SetLayout setLayout;
    VkDescriptorSetLayoutCreateInfo sl{};
    sl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sl.bindingCount = std::size(bindings);
    sl.pBindings = bindings;
    VK(vkCreateDescriptorSetLayout(d, &sl, nullptr, setLayout.put(d)));
    Layout layout;

    VkPipelineLayoutCreateInfo pl{};
    pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &setLayout.h;

    VK(vkCreatePipelineLayout(d, &pl, nullptr, layout.put(d)));
    Pool pool;
    const VkDescriptorPoolSize sizes[] = {{ssbo, 2}, {acc, 1}};
    VkDescriptorPoolCreateInfo dp{};
    dp.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp.poolSizeCount = std::size(sizes);
    dp.pPoolSizes = sizes;
    dp.maxSets = 1;
    VK(vkCreateDescriptorPool(d, &dp, nullptr, pool.put(d)));
    VkDescriptorSet set;
    VkDescriptorSetAllocateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    si.descriptorPool = pool;
    si.descriptorSetCount = 1;
    si.pSetLayouts = &setLayout.h;
    VK(vkAllocateDescriptorSets(d, &si, &set));
    VkWriteDescriptorSet write{};
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = ssbo;
    auto bind = [&](uint32_t binding, const Buffer &buf) {
        const VkDescriptorBufferInfo info{buf.buffer, 0, buf.size};
        write.dstBinding = binding;
        write.pBufferInfo = &info;
        vkUpdateDescriptorSets(d, 1, &write, 0, nullptr);
    };
    bind(4, texels);
    bind(12, read);
    auto tlas = rays.tlas();
    VkWriteDescriptorSetAccelerationStructureKHR as{};
    as.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
    as.accelerationStructureCount = 1;
    as.pAccelerationStructures = &tlas;
    write.dstBinding = 3;
    write.descriptorType = acc;
    write.pNext = &as;
    write.pBufferInfo = nullptr;
    vkUpdateDescriptorSets(d, 1, &write, 0, nullptr);

    Handle<VkShaderModule, vkDestroyShaderModule> module;
    VkShaderModuleCreateInfo mc{};
    mc.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mc.codeSize = sizeof(spv::checkMicromap);
    mc.pCode = spv::checkMicromap;
    VK(vkCreateShaderModule(d, &mc, nullptr, module.put(d)));
    Pipeline pipeline;
    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module;
    ci.stage.pName = "checkMicromap";
    ci.layout = layout;
    VK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, nullptr, pipeline.put(d)));
    Handle<VkCommandPool, vkDestroyCommandPool> commands;
    VkCommandPoolCreateInfo cp{};
    cp.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cp.queueFamilyIndex = ctx.family;
    VK(vkCreateCommandPool(d, &cp, nullptr, commands.put(d)));
    VkCommandBuffer cmd;
    VkCommandBufferAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = commands;
    ai.commandBufferCount = 1;
    VK(vkAllocateCommandBuffers(d, &ai, &cmd));
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VK(vkBeginCommandBuffer(cmd, &begin));
    rays.record(cmd);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(cmd, 3072 / 8, 1024 / 8, 1);
    VkMemoryBarrier host{};
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host,
                         0, nullptr, 0, nullptr);
    VK(vkEndCommandBuffer(cmd));
    VkSubmitInfo sub{};
    sub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    sub.commandBufferCount = 1;
    sub.pCommandBuffers = &cmd;
    VK(vkQueueSubmit(ctx.queue, 1, &sub, VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(ctx.queue));

    size_t mismatched = 0, candidates = 0, max = 0;
    for (unsigned y = 0; y < 1024; ++y)
        for (unsigned x = 0; x < 3072; ++x) {
            unsigned a = static_cast<const unsigned *>(read.mapped)[x + y * 3072];
            bool expected = scene.texels[(x + (x >= 2048 ? 768 : 0)) % 1024 + y * 1024] != 0;
            if ((a & 1) != expected)
                ++mismatched;
            candidates += a >> 1;
            max = std::max(max, size_t(a >> 1));
        }
    std::cerr << "rays=3145728 mismatches=" << mismatched << " candidates=" << candidates << " max=" << max
              << std::endl;
    require(mismatched == 0 && candidates < words && candidates > 0, "OMM mismatch");
    require(ctx.errors == 0, "validation failed");
    std::cout << "Micromap checks passed on " << ctx.props.deviceName << '\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    const std::string_view message = e.what();
    if (message == "ray queries/acceleration structures unsupported" ||
        message == "missing ray query features")
        return 77;
    return 1;
}
