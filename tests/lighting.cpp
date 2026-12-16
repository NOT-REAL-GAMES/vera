#include "core.hpp"
#include "atlas.hpp"
#include "rays.hpp"
#include "hit_cache.hpp"
#include "checkLighting.hpp"
#include <vera/assets.hpp>
#include <cstdlib>
#include <iostream>
#include <string_view>

using namespace vera;

static void checkCompactHits() {
    using M = assets::Material;
    assets::Scene s;
    s.materials.resize(2);
    s.materials[0].values[M::alpha_cutoff] = 0;
    auto &m = s.materials[1].values;
    m[M::base_color] = m[M::base_color + 1] = m[M::base_color + 2] = 1;
    m[M::texture_width] = m[M::texture_height] = 1024;
    m[M::alpha_cutoff] = 0.5f;
    s.vertices = {{{0, 0, 0}, {0, 0, -1}, {0, 1}, 1},
                  {{0, 1, 0}, {1, 0, 0}, {-0.5f, 2}, 1},
                  {{1, 0, 0}, {0, 0, 1}, {1, 0}, 1}};
    s.indices = {1, 2, 0};
    auto tags = CompactHit::tags(s);
    require(tags.size() == 2 && tags[0] == 0 && tags[1] == (1 | CompactHit::cutout | CompactHit::plainBase),
            "packed triangle flags");
    CompactHit record{};
    CompactHit::fill(&record, s, s.indices, tags);
    require(record.tag == tags[1] && glm::unpackHalf2x16(record.uv[0]) == glm::vec2(-0.5f, 2) &&
                record.octNormal[1] == 0 && record.octNormal[2] == 0x7fff7fffu,
            "packed triangle order and poles");
    CompactHit::fill(&record, s, s.indices, tags, true);
    require(record.geometricNormal == 0x7fff7fffu, "reconnection must use the triangle plane");
    m[M::emission_luminance] = 1;
    tags = CompactHit::tags(s);
    require(tags.size() == 2 && !(tags[1] & CompactHit::plainBase), "packed emission bypass");
    m[M::alpha_cutoff] = 0.25f;
    require(CompactHit::tags(s).empty(), "packed unsupported cutoff");
    m[M::alpha_cutoff] = 0.5f;
    m[M::texture_width] = 512;
    require(CompactHit::tags(s).empty(), "packed unsupported cutout size");
    m[M::texture_width] = 1024;
    s.vertices[2].uv[0] = 0.1f;
    require(CompactHit::tags(s).empty(), "packed inexact UV");
    s.vertices[2].uv[0] = 1;
    s.vertices[2].normal[2] = 0;
    require(CompactHit::tags(s).empty(), "packed degenerate normal");
}

static void checkRayPartition() {
    using M = assets::Material;
    assets::Scene s;
    s.vertices.resize(9);
    s.materials.resize(2);
    s.indices = {0, 1, 2, 3, 5, 4, 7, 6, 8};
    const auto original = s.indices;
    auto &mask = s.materials[1].values;
    mask[M::alpha_cutoff] = .5f;
    mask[M::texture_width] = 2;
    mask[M::texture_height] = 1;
    s.texels = {0x00ffffffu, ~0u};
    for (auto i : {3, 4, 5})
        s.vertices[i].material = 1;
    require(Rays::partition(s) == std::vector<uint32_t>{0, 1, 2, 7, 6, 8, 3, 5, 4},
            "opaque-majority partition lost triangle order or winding");
    for (auto i : {6, 7, 8})
        s.vertices[i].material = 1;
    require(Rays::partition(s) == std::vector<uint32_t>{3, 5, 4, 7, 6, 8, 0, 1, 2},
            "cutout-majority partition must put the long geometry first");
    require(s.indices == original, "ray partition modified the streaming snapshot");
    mask[M::alpha_cutoff] = -1;
    require(Rays::partition(s).empty(), "stochastic opacity lost its original primitive IDs");
    mask[M::alpha_cutoff] = .5f;
    mask[M::transmission_weight] = .35f;
    require(Rays::partition(s).empty(), "transmission lost its original primitive IDs");
    mask[M::transmission_weight] = 0;
    s.texels[0] = ~0u;
    require(Rays::partition(s).empty(), "all-opaque scene allocated a redundant index buffer");
}

// A horizontal blocker between a lamp and a surface. Move just the receiver
// outside its silhouette and check the shadow atlas and ray query agree.
int main(int argc, char **argv) try {
    checkRayPartition();
    checkCompactHits();
    Context ctx;
    VeraConfig config{};
    config.gpu = argc > 1 ? unsigned(std::stoul(argv[1])) : 0;
    config.flags = VERA_ENABLE_RT;
    if (std::getenv("VERA_TEST_VALIDATE"))
        config.flags |= VERA_VALIDATE;
    ctx.init(config);
    const auto d = ctx.device;
    assets::Scene scene;
    scene.revision = 1;
    scene.vertices = {{{3.5, 1.5, -.5}, {0, 1, 0}, {0, 0}, 0},
                      {{4.5, 1.5, -.5}, {0, 1, 0}, {1, 0}, 0},
                      {{4.5, 1.5, .5}, {0, 1, 0}, {1, 1}, 0},
                      {{3.5, 1.5, .5}, {0, 1, 0}, {0, 1}, 0}};
    scene.indices = {0, 1, 2, 0, 2, 3};
    scene.texels = {0x00ffffffu, ~0u};
    scene.materials.emplace_back();
    scene.materials.reserve(44);
    auto &mat = scene.materials[0].values;
    mat[14] = .5f;
    mat[15] = .3f;
    mat[16] = .8f;
    mat[17] = 50.f;
    // A rough, partially metallic material with all major layers active.
    // Vary one scalar component of each input independently. Tangent changes
    // rotate the anisotropy frame rather than rescaling a unit direction.
    const assets::Material layered{{.53f,  .6f,  .4f,  .2f,  .58f, .26f, .74f, .8f,  .7f,   .5f,  .56f, 1.52f,
                                    .58f,  .42f, .8f,  .48f, .3f,  35,   .2f,  .3f,  .1f,   .24f, .33f, 22,
                                    .31f,  .9f,  .45f, .2f,  6,    .5f,  1,    .4f,  .5f,   .75f, .7f,  .3f,
                                    .2f,   .52f, .71f, .6f,  .27f, .53f, .49f, .75f, 1.45f, .2f,  .5f,  .21f,
                                    1.43f, .12f, .5f,  .55f, .4f,  .9f,  0,    0,    0,     1,    .28f, .32f,
                                    .91f,  1,    0,    0,    .45f, .55f, 0,    -1,   0,     0,    0,    0}};
    constexpr unsigned fields[] = {0,  1,  4,  5,  6,  7,  10, 11, 12, 13, 14, 17, 18, 21,
                                   22, 23, 24, 25, 28, 29, 32, 33, 34, 37, 38, 39, 42, 43,
                                   44, 45, 46, 47, 48, 49, 50, 53, 54, 55, 58, 62, 65};
    static_assert(std::size(fields) == 41);
    scene.materials.push_back(layered);
    for (auto offset : fields) {
        auto variant = layered;
        auto &field = variant.values[offset];
        if (offset == 54)
            field = 1.f;
        else if (offset == 11 || offset == 44 || offset == 48)
            field += .32f;
        else
            field = field == 0 ? .47f : field * .4f;
        scene.materials.push_back(variant);
    }
    // Eight opaque triangles followed by a two-triangle cutout. A ray
    // through the left half of the cutout reaches the opaque quad above it.
    auto &cutout = scene.materials.emplace_back().values;
    cutout[67] = .5f;
    cutout[69] = 2.f;
    cutout[70] = 1.f;
    auto quad = [&](float x, float y, uint32_t id) {
        uint32_t base = uint32_t(scene.vertices.size());
        for (auto i = 0u; i < 4; ++i) {
            auto vertex = scene.vertices[i];
            vertex.position[0] += x - 4.f;
            vertex.position[1] = y;
            vertex.material = id;
            scene.vertices.push_back(vertex);
        }
        for (auto i : {0u, 1u, 2u, 0u, 2u, 3u})
            scene.indices.push_back(base + i);
    };
    quad(18, 2, 0);
    quad(19, 2, 0);
    quad(20, 2, 0);
    quad(20, 1, 43);
    constexpr auto storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    constexpr auto input = storage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    Buffer verts, idx, materials, texels, read;
    verts.init(ctx, sizeof(assets::Vertex) * scene.vertices.size(), input | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
               true, scene.vertices.data());
    idx.init(ctx, sizeof(uint32_t) * scene.indices.size(), input | VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true,
             scene.indices.data());
    texels.init(ctx, sizeof(uint32_t) * scene.texels.size(), storage, true, scene.texels.data());
    materials.init(ctx, sizeof(assets::Material) * scene.materials.size(), storage, true,
                   scene.materials.data());
    constexpr unsigned words = (6 + 42 + 2) * 4;
    read.init(ctx, words * sizeof(float), storage);
    Rays rays(ctx.physical, d, verts.buffer, uint32_t(scene.vertices.size()), idx.buffer,
              uint32_t(scene.indices.size()), &scene);

    constexpr auto cf = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    constexpr auto ssbo = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr auto acc = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, ssbo, 1, cf, nullptr},
        {1, ssbo, 1, cf, nullptr},
        {2, ssbo, 1, cf, nullptr},
        {3, acc, 1, cf, nullptr},
        {4, ssbo, 1, cf, nullptr},
        {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, cf, nullptr},
        {11, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, cf, nullptr},
        {12, ssbo, 1, cf, nullptr}};
    SetLayout setLayout;
    VkDescriptorSetLayoutCreateInfo sl{};
    sl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    sl.bindingCount = std::size(bindings);
    sl.pBindings = bindings;
    VK(vkCreateDescriptorSetLayout(d, &sl, nullptr, setLayout.put(d)));
    Layout layout;
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    VkPipelineLayoutCreateInfo pl{};
    pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &setLayout.h;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &range;
    VK(vkCreatePipelineLayout(d, &pl, nullptr, layout.put(d)));
    Pool pool;
    const VkDescriptorPoolSize sizes[] = {{ssbo, 5},
                                          {acc, 1},
                                          {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1},
                                          {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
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
    bind(0, materials);
    bind(1, verts);
    bind(2, idx);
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
    Atlas atlas(ctx, layout);
    const AtlasClusters atlasData(scene);
    Handle<VkShaderModule, vkDestroyShaderModule> module;
    VkShaderModuleCreateInfo mc{};
    mc.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    mc.codeSize = sizeof(spv::checkLighting);
    mc.pCode = spv::checkLighting;
    VK(vkCreateShaderModule(d, &mc, nullptr, module.put(d)));
    Pipeline pipeline;
    VkComputePipelineCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module;
    ci.stage.pName = "checkLighting";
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
    for (uint32_t i = 0; i < 3; ++i) {
        VK(vkResetCommandPool(d, commands, 0));
        VkCommandBufferBeginInfo begin{};
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        VK(vkBeginCommandBuffer(cmd, &begin));
        if (i == 0) {
            rays.record(cmd);
            VkMemoryBarrier barrier{};
            barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            barrier.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
            barrier.dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0,
                                 nullptr);
        }
        atlas.record(cmd, i, set, verts.buffer, idx.buffer, scene, {0, 1, i == 2 ? 6.f : 0.f}, {0, 0, -1},
                     atlasData);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(cmd, 1, 1, 1);
        VkMemoryBarrier host{};
        host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1,
                             &host, 0, nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(cmd));
        VkSubmitInfo sub{};
        sub.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        sub.commandBufferCount = 1;
        sub.pCommandBuffers = &cmd;
        VK(vkQueueSubmit(ctx.queue, 1, &sub, VK_NULL_HANDLE));
        VK(vkQueueWaitIdle(ctx.queue));
        constexpr uint32_t expectedPages[] = {96, 0, 12};
        require(atlas.refreshedPages() == expectedPages[i], "unexpected dirty page count");
        auto x = static_cast<const float *>(read.mapped);
        for (unsigned j = 0; j < words; ++j)
            require(std::isfinite(x[j]), "nonfinite result");
        auto near = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
        require(x[0] == 0 && x[1] == 1, "atlas visibility");
        require(near(x[2], 1.5f) && x[3] < 0, "ray hit/miss");
        for (int j = 0; j < 3; ++j) {
            require(near(x[j + 4], mat[j + 14]), "absorption at one depth");
            require(near(x[j + 8], mat[j + 14] * mat[j + 14]), "absorption at two depths");
        }
        require(near(x[7], .5f) && x[11] == 1, "units/opacity");
        require(x[12] == 4 && x[13] == 4 && x[14] == 1 && x[15] == 1, "balanced sample schedule");
        require(x[16] > 0 && x[17] > 0 && x[18] > 0 && near(x[19], .04f), "surface response");
        require(near(x[21], -1.f) && near(x[23], 1.5f), "glass exit distance and normal");
        require(near(x[192], 2.f) && x[193] == 7 && near(x[194], 1.f) && x[195] == 8,
                "wrong cutout distances or original triangle IDs");
        require(x[196] < 0 && near(x[197], 1.f) && near(x[198], 1.f), "cutout shadow or threshold");
        require(near(x[199], 1.5f), "glass boundary blocked by unrelated opaque geometry");
        unsigned inactive = 0;
        for (unsigned j = 0; j < std::size(fields); j++) {
            float deviation = 0;
            for (unsigned k = 0; k < 4; k++)
                deviation += std::abs(x[24 + k] - x[28 + 4 * j + k]);
            if (deviation < 1e-6f) {
                ++inactive;
                std::cerr << "No change for material offset " << fields[j] << "\n";
            }
        }
        require(!inactive, "inactive OpenPBR inputs");
    }
    require(ctx.errors == 0, "validation failed");
    std::cout << "Lighting checks passed on " << ctx.props.deviceName << '\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    const std::string_view message = e.what();
    if (message == "ray queries/acceleration structures unsupported" ||
        message == "missing ray query features")
        return 77;
    return 1;
}
