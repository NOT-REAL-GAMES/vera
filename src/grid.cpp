#include "core.hpp"
#include "gridVS.hpp"
#include "gridMS.hpp"
#include "gridFS.hpp"
#include "checkFS.hpp"
#include <cstdlib>
namespace vera {
namespace {
constexpr auto gridStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_MESH_BIT_EXT;
struct Push {
    float seconds;
    uint32_t split;
};
void buildGrid(Context &ctx, Grid::Data &g, bool split) {
    uint32_t w = split ? 25 : 1000, h = split ? 20 : 500, n = split ? 1000 : 1;
    std::vector<uint32_t> xy, indices;
    std::vector<std::array<float, 4>> transforms;
    std::vector<VkDrawIndexedIndirectCommand> args;
    for (uint32_t i = 0; i < n; i++) {
        transforms.push_back({float((i % 40) * w), float((i / 40) * h), 0.f, 1.f});
        args.push_back({6 * w * h, 1, 0, 0, i});
    }
    for (uint32_t j = 0; j <= h; j++)
        for (uint32_t i = 0; i <= w; i++)
            xy.push_back(i | (j << 16));
    // Match the meshlet traversal order, including primitive numbering.
    indices.reserve(w * h * 6);
    for (uint32_t y = 0; y < h; y += 10)
        for (uint32_t x = 0; x < w; x += 5)
            for (uint32_t j = y; j < y + 10; j++)
                for (uint32_t i = x; i < x + 5; i++) {
                    uint32_t a = j * (w + 1) + i, b = a + w + 1;
                    indices.insert(indices.end(), {a, a + 1, b, b, a + 1, b + 1});
                }
    g.coords.init(ctx, xy.size() * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, xy.data());
    g.transforms.init(ctx, transforms.size() * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true,
                      transforms.data());
    g.indices.init(ctx, indices.size() * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true, indices.data());
    g.indirect.init(ctx, args.size() * sizeof(args[0]), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, true,
                    args.data());
    VkDescriptorBufferInfo data[] = {{g.transforms.buffer, 0, VK_WHOLE_SIZE},
                                     {g.coords.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; i++)
        writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.set,   i, 0, 1,
                     VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,      nullptr, &data[i]};
    vkUpdateDescriptorSets(ctx.device, 2, writes, 0, nullptr);
}
} // namespace
void Grid::init(bool v, bool enableObjects) {
    verify = v;
    VkDescriptorSetLayoutBinding bs[] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gridStages},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gridStages}};
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2,
                                       bs};
    VK(vkCreateDescriptorSetLayout(ctx.device, &ci, nullptr, ds.put(ctx.device)));
    VkDescriptorPoolSize sz{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 2, 1, &sz};
    VK(vkCreateDescriptorPool(ctx.device, &pci, nullptr, pool.put(ctx.device)));
    for (int i = 0; i < 2; i++) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1,
                                       &ds.h};
        VK(vkAllocateDescriptorSets(ctx.device, &ai, &data[i].set));
        buildGrid(ctx, data[i], i);
    }
    VkPushConstantRange push{gridStages, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo li{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &ds.h, 1, &push};
    VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, layout.put(ctx.device)));
    Shader code[] = {{spv::gridVS, "gridVS"},
                     {spv::gridMS, "gridMS"},
                     verify ? Shader{spv::checkFS, "checkFS"} : Shader{spv::gridFS, "gridFS"}};
    for (int i = 0; i < 2; i++)
        graphics(ctx, pipelines[i], layout, verify ? VK_FORMAT_R32_UINT : colorFormat, code[i], code[2], i);
    drawMesh = ctx.fn<PFN_vkCmdDrawMeshTasksEXT>("vkCmdDrawMeshTasksEXT");
    if (!enableObjects)
        return;
    setVertexInput = ctx.fn<PFN_vkCmdSetVertexInputEXT>("vkCmdSetVertexInputEXT");
    setPolygonMode = ctx.fn<PFN_vkCmdSetPolygonModeEXT>("vkCmdSetPolygonModeEXT");
    setRasterizationSamples = ctx.fn<PFN_vkCmdSetRasterizationSamplesEXT>("vkCmdSetRasterizationSamplesEXT");
    setSampleMask = ctx.fn<PFN_vkCmdSetSampleMaskEXT>("vkCmdSetSampleMaskEXT");
    setAlphaToCoverageEnable =
        ctx.fn<PFN_vkCmdSetAlphaToCoverageEnableEXT>("vkCmdSetAlphaToCoverageEnableEXT");
    setColorBlendEnable = ctx.fn<PFN_vkCmdSetColorBlendEnableEXT>("vkCmdSetColorBlendEnableEXT");
    setColorWriteMask = ctx.fn<PFN_vkCmdSetColorWriteMaskEXT>("vkCmdSetColorWriteMaskEXT");
    auto create = ctx.fn<PFN_vkCreateShadersEXT>("vkCreateShadersEXT");
    bind = ctx.fn<PFN_vkCmdBindShadersEXT>("vkCmdBindShadersEXT");
    auto describe = [&](int i, VkShaderCreateFlagsEXT flags) {
        VkShaderCreateInfoEXT info{VK_STRUCTURE_TYPE_SHADER_CREATE_INFO_EXT};
        info.flags = flags;
        info.stage = i == 0   ? VK_SHADER_STAGE_VERTEX_BIT
                     : i == 1 ? VK_SHADER_STAGE_MESH_BIT_EXT
                              : VK_SHADER_STAGE_FRAGMENT_BIT;
        if (i == 1)
            info.flags |= VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT;
        info.nextStage = i == 2 ? 0 : VK_SHADER_STAGE_FRAGMENT_BIT;
        info.codeType = VK_SHADER_CODE_TYPE_SPIRV_EXT;
        info.codeSize = code[i].bytes.size_bytes();
        info.pCode = code[i].bytes.data();
        info.pName = code[i].name;
        info.setLayoutCount = 1;
        info.pSetLayouts = &ds.h;
        info.pushConstantRangeCount = 1;
        info.pPushConstantRanges = &push;
        return info;
    };
    // RADV on the Raphael iGPU (Mesa 26.0.3) hangs the GPU when an unlinked
    // mesh shader object writes a per-primitive output. The same shader runs
    // in a pipeline and as a linked object, so the mesh shader is linked to a
    // fragment shader of its own. VERA_LINK_MESH_OBJECTS=0 restores the
    // unlinked pair for comparisons and for retesting newer drivers.
    const char *link = std::getenv("VERA_LINK_MESH_OBJECTS");
    const bool linkMesh = !link || std::strcmp(link, "0") != 0;
    for (int i = 0; i < 3; i++) {
        if (i == 1 && linkMesh)
            continue;
        auto info = describe(i, 0);
        VK(create(ctx.device, 1, &info, nullptr, &objects[i]));
    }
    if (!linkMesh)
        return;
    VkShaderCreateInfoEXT linked[] = {describe(1, VK_SHADER_CREATE_LINK_STAGE_BIT_EXT),
                                      describe(2, VK_SHADER_CREATE_LINK_STAGE_BIT_EXT)};
    VkShaderEXT pair[2]{};
    VK(create(ctx.device, 2, linked, nullptr, pair));
    objects[1] = pair[0];
    objects[3] = pair[1];
}
Grid::~Grid() {
    for (auto object : objects)
        if (object)
            ctx.fn<PFN_vkDestroyShaderEXT>("vkDestroyShaderEXT")(ctx.device, object, nullptr);
}
void Grid::dynamic(VkCommandBuffer cmd, VkExtent2D e, bool mesh) {
    require(bind, "shader objects not initialized");
    VkShaderStageFlagBits stages[] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_MESH_BIT_EXT,
                                      VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_GEOMETRY_BIT};
    VkShaderEXT shaders[] = {mesh ? VK_NULL_HANDLE : objects[0], mesh ? objects[1] : VK_NULL_HANDLE,
                             objects[mesh && objects[3] ? 3 : 2], VK_NULL_HANDLE};
    bind(cmd, (ctx.enabled & VERA_CAP_GEOMETRY) ? 4 : 3, stages, shaders);
    viewport(cmd, e, true);
    vkCmdSetRasterizerDiscardEnable(cmd, VK_FALSE);
    vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
    vkCmdSetFrontFace(cmd, VK_FRONT_FACE_COUNTER_CLOCKWISE);
    vkCmdSetDepthBiasEnable(cmd, VK_FALSE);
    vkCmdSetDepthTestEnable(cmd, 1);
    vkCmdSetDepthWriteEnable(cmd, 1);
    vkCmdSetDepthCompareOp(cmd, VK_COMPARE_OP_LESS);
    vkCmdSetStencilTestEnable(cmd, 0);
    vkCmdSetDepthBoundsTestEnable(cmd, 0);

    if (!mesh) {
        setVertexInput(cmd, 0, nullptr, 0, nullptr);
        vkCmdSetPrimitiveTopology(cmd, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
        vkCmdSetPrimitiveRestartEnable(cmd, 0);
    }
    setPolygonMode(cmd, VK_POLYGON_MODE_FILL);
    setRasterizationSamples(cmd, VK_SAMPLE_COUNT_1_BIT);
    VkSampleMask sample = ~0u;
    setSampleMask(cmd, VK_SAMPLE_COUNT_1_BIT, &sample);
    setAlphaToCoverageEnable(cmd, 0);
    VkBool32 off = 0;
    VkColorComponentFlags mask = 15;
    setColorBlendEnable(cmd, 0, 1, &off);
    setColorWriteMask(cmd, 0, 1, &mask);
}
void Grid::draw(VkCommandBuffer cmd, VkExtent2D e, const VeraFrame &f) {
    bool split = f.work == VERA_PATCHES, mesh = f.path == VERA_MESH || f.path == VERA_MESH_OBJECTS;
    if (f.path == VERA_OBJECTS || f.path == VERA_MESH_OBJECTS)
        dynamic(cmd, e, mesh);
    else {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[mesh]);
        viewport(cmd, e);
    }
    auto &g = data[split];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &g.set, 0, nullptr);
    Push push{f.seconds, split};
    vkCmdPushConstants(cmd, layout, gridStages, 0, sizeof(push), &push);
    if (mesh) {
        drawMesh(cmd, 10000, 1, 1);
        return;
    }
    vkCmdBindIndexBuffer(cmd, g.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    uint32_t n = split ? 1000 : 1, count = split ? 3000 : 3000000;
    if (f.path == VERA_INDIVIDUAL)
        for (uint32_t i = 0; i < n; i++)
            vkCmdDrawIndexed(cmd, count, 1, 0, 0, i);
    else if (f.path == VERA_INDIRECT) {
        require(ctx.enabled & VERA_CAP_MULTIDRAW, "multiDrawIndirect + drawIndirectFirstInstance missing");
        vkCmdDrawIndexedIndirect(cmd, g.indirect.buffer, 0, n, sizeof(VkDrawIndexedIndirectCommand));
    } else
        vkCmdDrawIndexed(cmd, count, n, 0, 0, 0);
}
} // namespace vera
