#include "voxel_world.hpp"
#include <vera/vera.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <vector>

namespace {

struct VerifyRay {
    float originTMin[4];
    float dirTMax[4];
    float params[4];
};
static_assert(sizeof(VerifyRay) == 48);

struct VerifyResult {
    float posDist[4];
    uint32_t meta[4];
};
static_assert(sizeof(VerifyResult) == 32);

std::vector<uint32_t> readSpv(const char *path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        throw std::runtime_error(std::string("cannot open SPIR-V: ") + path);
    auto len = in.tellg();
    in.seekg(0);
    std::vector<uint32_t> words(size_t(len) / 4);
    in.read(reinterpret_cast<char *>(words.data()), len);
    return words;
}

void runGpuVsCpuCheck(const char *spvPath) {
    vera::Context ctx;
    VeraConfig cfg = vera_default_config();
    cfg.width = 64;
    cfg.height = 64;
    ctx.init(cfg);

    auto worldData = vera::buildTestVoxelWorld();
    vera::VoxelWorldGPU gpuWorld;
    gpuWorld.init(ctx, std::move(worldData));
    gpuWorld.updateUniforms(0, 0.0015f, 1.0f, 1200.0f);

    // Build deterministic rays targeting every brick encoding & LOD level
    std::vector<VerifyRay> rays;
    auto addRay = [&](vera::vec3 origin, vera::vec3 dir, float tMin, float tMax, float cone, bool visOnly) {
        dir = glm::normalize(dir);
        VerifyRay r{};
        r.originTMin[0] = origin.x; r.originTMin[1] = origin.y; r.originTMin[2] = origin.z; r.originTMin[3] = tMin;
        r.dirTMax[0] = dir.x; r.dirTMax[1] = dir.y; r.dirTMax[2] = dir.z; r.dirTMax[3] = tMax;
        r.params[0] = cone; r.params[1] = visOnly ? 1.0f : 0.0f;
        rays.push_back(r);
    };

    // 1. Camera grid aimed at L0 bricks: (-2,0,0) 8-bit, (0,0,0) uniform, (2,0,0) 2-bit, (0,0,-3) solid
    vera::vec3 eye(0.5f, 2.2f, 5.5f);
    for (int py = 0; py < 16; ++py) {
        for (int px = 0; px < 24; ++px) {
            float u = (float(px) + 0.5f) / 24.0f * 2.0f - 1.0f;
            float v = (float(py) + 0.5f) / 16.0f * 2.0f - 1.0f;
            vera::vec3 target(0.5f + u * 3.8f, 0.6f + v * 1.8f, 0.0f);
            addRay(eye, target - eye, 0.06f, 600.0f, 0.0015f, false);
        }
    }

    // 2. Direct rays hitting L1 (40..42), L2 (80..84), and L4 (320..336) bricks
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dz = -2; dz <= 2; ++dz) {
            // L1 solid brick at x=40..42, y=0..2, z=0..2
            addRay({20.0f, 1.0f + dy * 0.35f, 1.0f + dz * 0.35f}, {1.0f, 0.001f * dy, 0.001f * dz},
                   0.06f, 600.0f, 0.0015f, false);
            // L2 sparse brick at x=80..84, y=0..4, z=0..4
            addRay({50.0f, 2.0f + dy * 0.6f, 2.0f + dz * 0.6f}, {1.0f, 0.002f * dy, 0.002f * dz},
                   0.06f, 600.0f, 0.0015f, false);
            // L4 solid brick at x=320..336, y=0..16, z=0..16
            addRay({200.0f, 8.0f + dy * 2.5f, 8.0f + dz * 2.5f}, {1.0f, 0.001f * dy, 0.001f * dz},
                   0.06f, 600.0f, 0.0015f, false);
        }
    }

    // 3. Shadow / visibility-only rays + sky misses
    for (int i = 0; i < 32; ++i) {
        float a = float(i) * 0.1963495f;
        addRay({0.5f, 0.25f, 0.5f}, {std::cos(a), 0.15f, std::sin(a)}, 0.01f, 500.0f, 0.004f, true);
        addRay({0.0f, 40.0f, 0.0f}, {std::cos(a), 0.6f, std::sin(a)}, 0.06f, 1200.0f, 0.0015f, false);
    }

    const uint32_t rayCount = uint32_t(rays.size());
    vera::Buffer rayBuf, resBuf;
    rayBuf.init(ctx, rayCount * sizeof(VerifyRay), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, rays.data());
    resBuf.init(ctx, rayCount * sizeof(VerifyResult), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);

    // Build compute pipeline for csVoxelVerify
    VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {39, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {40, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {41, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {42, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
        {43, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT},
    };
    vera::SetLayout dsLayout;
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                        uint32_t(std::size(bindings)), bindings};
    VK(vkCreateDescriptorSetLayout(ctx.device, &dli, nullptr, dsLayout.put(ctx.device)));

    VkPushConstantRange pcRange{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t)};
    vera::Layout pipeLayout;
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &dsLayout.h, 1,
                                   &pcRange};
    VK(vkCreatePipelineLayout(ctx.device, &pli, nullptr, pipeLayout.put(ctx.device)));

    auto spv = readSpv(spvPath);
    vera::Handle<VkShaderModule, vkDestroyShaderModule> mod;
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = spv.size() * sizeof(uint32_t);
    smi.pCode = spv.data();
    VK(vkCreateShaderModule(ctx.device, &smi, nullptr, mod.put(ctx.device)));

    vera::Pipeline pipe;
    VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.layout = pipeLayout;
    cpi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                 mod, "csVoxelVerify"};
    VK(vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &cpi, nullptr, pipe.put(ctx.device)));

    VkDescriptorPoolSize poolSizes[] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
    };
    vera::Pool pool;
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 2, poolSizes};
    VK(vkCreateDescriptorPool(ctx.device, &dpi, nullptr, pool.put(ctx.device)));

    VkDescriptorSet set{};
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1,
                                     &dsLayout.h};
    VK(vkAllocateDescriptorSets(ctx.device, &dsai, &set));

    VkDescriptorBufferInfo bi0{rayBuf.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo bi1{resBuf.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo bi39{gpuWorld.uniformBuf[0].buffer, 0, sizeof(vera::VoxelUniforms)};
    VkDescriptorBufferInfo bi40{gpuWorld.directoryBuf.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo bi41{gpuWorld.brickBuf.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo bi42{gpuWorld.matDataBuf.buffer, 0, VK_WHOLE_SIZE};
    VkDescriptorBufferInfo bi43{gpuWorld.paletteBuf.buffer, 0, VK_WHOLE_SIZE};
    auto wb = [&](uint32_t b, VkDescriptorType t, const VkDescriptorBufferInfo *info) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = b;
        w.descriptorCount = 1;
        w.descriptorType = t;
        w.pBufferInfo = info;
        return w;
    };
    VkWriteDescriptorSet writes[] = {
        wb(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi0),
        wb(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi1),
        wb(39, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &bi39),
        wb(40, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi40),
        wb(41, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi41),
        wb(42, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi42),
        wb(43, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi43),
    };
    vkUpdateDescriptorSets(ctx.device, uint32_t(std::size(writes)), writes, 0, nullptr);

    // Dispatch and wait
    vera::Handle<VkCommandPool, vkDestroyCommandPool> cmdPool;
    VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                 VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, ctx.family};
    VK(vkCreateCommandPool(ctx.device, &cpci, nullptr, cmdPool.put(ctx.device)));
    VkCommandBuffer cmd{};
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, cmdPool,
                                     VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VK(vkAllocateCommandBuffers(ctx.device, &cbai, &cmd));
    VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                 VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(vkBeginCommandBuffer(cmd, &cbi));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeLayout, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, pipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t), &rayCount);
    vkCmdDispatch(cmd, (rayCount + 63) / 64, 1, 1);
    VK(vkEndCommandBuffer(cmd));

    VkCommandBufferSubmitInfo csi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cmd, 0};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 0, nullptr, 1, &csi, 0, nullptr};
    vera::Handle<VkFence, vkDestroyFence> fence;
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(ctx.device, &fi, nullptr, fence.put(ctx.device)));
    VK(vkQueueSubmit2(ctx.queue, 1, &si, fence));
    VK(vkWaitForFences(ctx.device, 1, &fence.h, VK_TRUE, UINT64_MAX));

    const auto *gpuRes = static_cast<const VerifyResult *>(resBuf.mapped);
    uint32_t hits = 0, misses = 0, mismatches = 0;
    uint32_t lodHits[vera::VOXEL_LEVELS]{};
    for (uint32_t i = 0; i < rayCount; ++i) {
        const auto &r = rays[i];
        bool visOnly = r.params[1] > 0.5f;
        auto cpu = vera::voxelTraceCPU(gpuWorld.cpu,
                                       {r.originTMin[0], r.originTMin[1], r.originTMin[2]},
                                       {r.dirTMax[0], r.dirTMax[1], r.dirTMax[2]},
                                       r.originTMin[3], r.dirTMax[3], r.params[0], visOnly);
        const auto &g = gpuRes[i];
        bool gpuHit = g.meta[0] != 0u;
        if (cpu.hit != gpuHit) {
            if (mismatches < 10)
                std::fprintf(stderr, "Ray %u hit mismatch: cpu=%d (t=%.4f) gpu=%d (t=%.4f)\n",
                             i, int(cpu.hit), cpu.distance, int(gpuHit), g.posDist[3]);
            ++mismatches;
            continue;
        }
        if (!cpu.hit) {
            ++misses;
            continue;
        }
        ++hits;
        if (g.meta[3] < vera::VOXEL_LEVELS)
            ++lodHits[g.meta[3]];
        float distDiff = std::abs(cpu.distance - g.posDist[3]);
        bool matMatch = visOnly || (cpu.material == g.meta[2]);
        if (distDiff > 2e-3f || cpu.face != g.meta[1] || !matMatch || cpu.lod != g.meta[3]) {
            if (mismatches < 10)
                std::fprintf(stderr,
                             "Ray %u detail mismatch: dist=(%.5f vs %.5f) face=(%u vs %u) mat=(%u vs %u) lod=(%u vs %u)\n",
                             i, cpu.distance, g.posDist[3], cpu.face, g.meta[1], cpu.material, g.meta[2],
                             cpu.lod, g.meta[3]);
            ++mismatches;
        }
    }

    std::printf("voxel-trace GPU vs CPU: rays=%u hits=%u misses=%u mismatches=%u lodHits=[%u,%u,%u,%u,%u]\n",
                rayCount, hits, misses, mismatches,
                lodHits[0], lodHits[1], lodHits[2], lodHits[3], lodHits[4]);
    if (mismatches > 0)
        throw std::runtime_error("GPU vs CPU voxel DDA mismatch");
    if (hits < 80 || misses < 20 || lodHits[0] == 0 || lodHits[1] == 0 || lodHits[2] == 0 || lodHits[4] == 0)
        throw std::runtime_error("Test rays did not exercise expected LOD levels and misses");
}

void runFullPipelineCheck() {
    VeraConfig cfg = vera_default_config();
    cfg.width = 320;
    cfg.height = 180;
    cfg.scene = "voxels:1337";
    cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT | VERA_ENABLE_RT;
    Vera *v = vera_create(&cfg);
    if (!v)
        throw std::runtime_error(std::string("vera_create voxels failed: ") + vera_error());

    VeraFrame f = vera_default_frame();
    f.work = VERA_WORLD;
    f.effects = 15;
    f.capture = 1;
    f.camera_cut = 1;
    VeraTicket ticket{};
    if (!vera_render(v, &f, &ticket)) {
        std::string err = vera_error();
        vera_destroy(v);
        throw std::runtime_error("vera_render voxels failed: " + err);
    }
    VeraMetrics m{};
    if (!vera_wait(v, ticket.value, &m)) {
        std::string err = vera_error();
        vera_destroy(v);
        throw std::runtime_error("vera_wait voxels failed: " + err);
    }

    const size_t count = size_t(cfg.width) * cfg.height;
    std::vector<uint32_t> pixels(count);
    std::vector<float> depth(count);
    if (!vera_read(v, ticket.value, pixels.data(), depth.data(), count)) {
        std::string err = vera_error();
        vera_destroy(v);
        throw std::runtime_error("vera_read voxels failed: " + err);
    }
    uint32_t valErr = vera_validation_errors(v);
    vera_destroy(v);

    uint32_t hitPixels = 0, skyPixels = 0, nanDepth = 0;
    double lumaSum = 0.0;
    uint32_t minR = 255, maxR = 0, minG = 255, maxG = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!std::isfinite(depth[i]))
            ++nanDepth;
        else if (depth[i] < 0.9999f)
            ++hitPixels;
        else
            ++skyPixels;
        uint32_t p = pixels[i];
        uint32_t r = p & 0xffu, g = (p >> 8) & 0xffu, b = (p >> 16) & 0xffu;
        minR = std::min(minR, r); maxR = std::max(maxR, r);
        minG = std::min(minG, g); maxG = std::max(maxG, g);
        lumaSum += (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
    }
    double meanLuma = lumaSum / double(count);
    std::printf("voxel-trace full pipeline: %ux%u hits=%u sky=%u nanDepth=%u meanLuma=%.3f R=[%u,%u] G=[%u,%u] gpu=%.3fms\n",
                cfg.width, cfg.height, hitPixels, skyPixels, nanDepth, meanLuma, minR, maxR, minG, maxG, m.gpu_ms);
    if (valErr != 0)
        throw std::runtime_error("Vulkan validation errors in voxel pipeline");
    if (nanDepth != 0 || hitPixels < count / 5 || meanLuma < 0.05 || (maxG - minG) < 30)
        throw std::runtime_error("Voxel pipeline rendered degenerate or empty frame");
}


void runPrepassParityCheck() {
    struct ViewCase {
        const char *name;
        uint32_t width, height;
        bool manual;
        float eye[3];
        float target[3];
    };
    const ViewCase cases[] = {
        {"default_640x360", 640, 360, false, {0, 0, 0}, {0, 0, 0}},
        {"grazing_trees_640x360", 640, 360, true, {-18.f, 7.5f, -22.f}, {4.f, 6.0f, 8.f}},
        {"high_outside_L0_640x360", 640, 360, true, {0.f, 44.f, -52.f}, {0.f, 2.f, 0.f}},
        {"non_mult4_422x264", 422, 264, false, {0, 0, 0}, {0, 0, 0}},
        {"l4_horizon_boundary_640x360", 640, 360, true, {350.f, 95.f, 0.f}, {1200.f, 50.f, 0.f}},
    };

    auto renderOnce = [](uint32_t w, uint32_t h, bool manual, const float eye[3], const float target[3],
                         bool disablePrepass, std::vector<uint32_t> &pixels, std::vector<float> &depth) {
        if (disablePrepass)
            setenv("VERA_VOXEL_NO_PREPASS", "1", 1);
        else
            unsetenv("VERA_VOXEL_NO_PREPASS");

        VeraConfig cfg = vera_default_config();
        cfg.width = w;
        cfg.height = h;
        cfg.scene = "voxels:1337";
        cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
        Vera *v = vera_create(&cfg);
        if (!v)
            throw std::runtime_error(std::string("vera_create parity failed: ") + vera_error());

        VeraFrame f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = 0;
        f.capture = 1;
        f.camera_cut = 1;
        if (manual) {
            f.manual_camera = 1;
            for (int i = 0; i < 3; ++i) {
                f.eye[i] = eye[i];
                f.target[i] = target[i];
            }
        }
        VeraTicket ticket{};
        if (!vera_render(v, &f, &ticket)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_render parity failed: " + err);
        }
        VeraMetrics m{};
        if (!vera_wait(v, ticket.value, &m)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_wait parity failed: " + err);
        }
        const size_t count = size_t(w) * h;
        pixels.resize(count);
        depth.resize(count);
        if (!vera_read(v, ticket.value, pixels.data(), depth.data(), count)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_read parity failed: " + err);
        }
        uint32_t valErr = vera_validation_errors(v);
        vera_destroy(v);
        if (valErr != 0)
            throw std::runtime_error("Vulkan validation errors in voxel prepass parity check");
    };

    for (const auto &c : cases) {
        std::vector<uint32_t> pixRef, pixPre;
        std::vector<float> depRef, depPre;
        renderOnce(c.width, c.height, c.manual, c.eye, c.target, true, pixRef, depRef);
        renderOnce(c.width, c.height, c.manual, c.eye, c.target, false, pixPre, depPre);

        const size_t count = size_t(c.width) * c.height;
        uint32_t depthMismatches = 0, rgbMismatches = 0, silhouetteMismatches = 0;
        float maxDepthDiff = 0.0f;
        uint32_t maxRgbDiff = 0;
        for (size_t i = 0; i < count; ++i) {
            bool hitRef = depRef[i] < 0.9999f;
            bool hitPre = depPre[i] < 0.9999f;
            if (hitRef != hitPre) {
                ++silhouetteMismatches;
                if (silhouetteMismatches <= 5) {
                    size_t x = i % c.width, y = i / c.width;
                    std::fprintf(stderr, "  [%s] silhouette mismatch at (%zu,%zu): ref=%.6f pre=%.6f (above=%.6f/%.6f below=%.6f/%.6f)\n",
                                 c.name, x, y, depRef[i], depPre[i],
                                 y > 0 ? depRef[(y-1)*c.width+x] : -1.f, y > 0 ? depPre[(y-1)*c.width+x] : -1.f,
                                 y+1 < c.height ? depRef[(y+1)*c.width+x] : -1.f, y+1 < c.height ? depPre[(y+1)*c.width+x] : -1.f);
                }
            }
            float dd = std::abs(depRef[i] - depPre[i]);
            maxDepthDiff = std::max(maxDepthDiff, dd);
            if (dd > 1e-5f) {
                ++depthMismatches;
                if (depthMismatches <= 5)
                    std::fprintf(stderr, "  [%s] depth mismatch at (%zu,%zu): ref=%.6f pre=%.6f diff=%.6f\n",
                                 c.name, i % c.width, i / c.width, depRef[i], depPre[i], dd);
            }
            uint32_t p0 = pixRef[i], p1 = pixPre[i];
            uint32_t dr = std::abs(int(p0 & 0xffu) - int(p1 & 0xffu));
            uint32_t dg = std::abs(int((p0 >> 8) & 0xffu) - int((p1 >> 8) & 0xffu));
            uint32_t db = std::abs(int((p0 >> 16) & 0xffu) - int((p1 >> 16) & 0xffu));
            uint32_t dm = std::max({dr, dg, db});
            maxRgbDiff = std::max(maxRgbDiff, dm);
            if (dm > 0u)
                ++rgbMismatches;
        }
        std::printf("voxel-prepass parity [%s]: %ux%u silhouette_diff=%u depth_diff=%u (max=%.6g) rgb_diff=%u (max=%u)\n",
                    c.name, c.width, c.height, silhouetteMismatches, depthMismatches, maxDepthDiff,
                    rgbMismatches, maxRgbDiff);
        if (silhouetteMismatches > 0 || depthMismatches > 0 || rgbMismatches > 0)
            throw std::runtime_error(std::string("Prepass parity mismatch on ") + c.name);
    }
    unsetenv("VERA_VOXEL_NO_PREPASS");
}


void runHorizonCheck() {
    using namespace vera;
    // 1. CPU boundary continuity between L4 (voxelSize = 2m, boundary at +-512m) and Ring 0 heightfield
    VoxelWorldData w = generateProceduralVoxelWorld(1337);
    if (w.horizonBase.size() != VOXEL_HORIZON_RINGS * VOXEL_HORIZON_TEXELS)
        throw std::runtime_error("Unexpected horizonBase size");
    if (w.horizonMips.size() != VOXEL_HORIZON_RINGS * VOXEL_HORIZON_MIP_CELLS)
        throw std::runtime_error("Unexpected horizonMips size");
    if (w.uniforms.horizonMaxDist < 16000.0f)
        throw std::runtime_error("Horizon max distance too short");

    // Verify L4 <-> Ring 0 height continuity at the +-512m boundary
    float maxBoundaryDiff = 0.0f;
    uint32_t boundarySamples = 0;
    for (int zi = -320; zi <= 320; zi += 32) {
        float z = float(zi);
        // Trace downward just inside L4 at x = 509m (same grid column as x = 512m)
        VoxelHitCPU l4 = voxelTraceCPU(w, vec3(509.0f, 200.0f, z), vec3(0.0f, -1.0f, 0.0f), 0.1f, 400.0f, 0.0f);
        float hH = 0.0f;
        uint16_t matH = 0;
        if (!sampleVoxelHorizonCPU(w, 509.0f, z, hH, matH))
            throw std::runtime_error("sampleVoxelHorizonCPU failed at L4 boundary");
        if (l4.hit) {
            float diff = std::abs(l4.position.y - hH);
            maxBoundaryDiff = std::max(maxBoundaryDiff, diff);
            ++boundarySamples;
        }
    }
    std::printf("voxel-horizon continuity: samples=%u max_L4_diff=%.2fm maxDist=%.0fm vram=%.2fMiB gen=%.1fms\n",
                boundarySamples, maxBoundaryDiff, w.uniforms.horizonMaxDist,
                double(w.stats.horizonVramBytes) / (1024.0 * 1024.0), w.stats.horizonGenMs);
    if (boundarySamples == 0 || maxBoundaryDiff > 5.0f)
        throw std::runtime_error("L4 <-> horizon height discontinuity exceeded threshold");

    // 2. Verify max-height mip pyramid conservativeness across all valid Ring 0 cells (0..254)
    for (uint32_t mz = 0; mz < 127; ++mz) {
        for (uint32_t mx = 0; mx < 127; ++mx) {
            float mip1 = w.horizonMips[(mz << 7) + mx];
            for (uint32_t dz = 0; dz <= 1; ++dz) {
                for (uint32_t dx = 0; dx <= 1; ++dx) {
                    float wx = (float(w.uniforms.horizonRings[0].originCell[0] + int32_t(2 * mx + dx)) + 0.5f) *
                               w.uniforms.horizonRings[0].cellSize;
                    float wz = (float(w.uniforms.horizonRings[0].originCell[1] + int32_t(2 * mz + dz)) + 0.5f) *
                               w.uniforms.horizonRings[0].cellSize;
                    float h = 0.0f;
                    uint16_t m = 0;
                    if (sampleVoxelHorizonCPU(w, wx, wz, h, m) && h > mip1 + 1e-3f)
                        throw std::runtime_error("Horizon mip1 not conservative");
                }
            }
        }
    }

    // 3. Full GPU render check: Horizon ON vs VERA_VOXEL_NO_HORIZON=1 on elevated panoramic view
    auto renderPanoramic = [](bool disableHorizon, std::vector<uint32_t> &pixels, std::vector<float> &depth) {
        if (disableHorizon)
            setenv("VERA_VOXEL_NO_HORIZON", "1", 1);
        else
            unsetenv("VERA_VOXEL_NO_HORIZON");
        const uint32_t width = 320, height = 180;
        VeraConfig cfg = vera_default_config();
        cfg.scene = "voxels:1337";
        cfg.width = width;
        cfg.height = height;
        cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
        Vera *v = vera_create(&cfg);
        if (!v)
            throw std::runtime_error(std::string("vera_create horizon failed: ") + vera_error());
        VeraFrame frame = vera_default_frame();
        frame.work = VERA_WORLD;
        frame.effects = 0;
        frame.capture = 1;
        frame.camera_cut = 1;
        frame.manual_camera = 1;
        frame.eye[0] = 0.0f; frame.eye[1] = 120.0f; frame.eye[2] = 0.0f;
        frame.target[0] = 1000.0f; frame.target[1] = 60.0f; frame.target[2] = -1000.0f;
        VeraTicket ticket{};
        if (!vera_render(v, &frame, &ticket)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_render horizon failed: " + err);
        }
        VeraMetrics m{};
        if (!vera_wait(v, ticket.value, &m)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_wait horizon failed: " + err);
        }
        const size_t count = size_t(width) * height;
        pixels.resize(count);
        depth.resize(count);
        if (!vera_read(v, ticket.value, pixels.data(), depth.data(), count)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_read horizon failed: " + err);
        }
        uint32_t valErr = vera_validation_errors(v);
        vera_destroy(v);
        if (valErr != 0)
            throw std::runtime_error("Vulkan validation errors in horizon check");
    };

    std::vector<uint32_t> pixOff, pixOn;
    std::vector<float> depOff, depOn;
    renderPanoramic(true, pixOff, depOff);
    renderPanoramic(false, pixOn, depOn);
    unsetenv("VERA_VOXEL_NO_HORIZON");

    uint32_t skyOff = 0, skyOn = 0, horizonHits = 0, nanDepth = 0;
    for (size_t i = 0; i < depOn.size(); ++i) {
        if (!std::isfinite(depOn[i])) ++nanDepth;
        bool isSkyOff = depOff[i] >= 0.9999995f;
        bool isSkyOn = depOn[i] >= 0.9999995f;
        if (isSkyOff) ++skyOff;
        if (isSkyOn) ++skyOn;
        if (isSkyOff && !isSkyOn) ++horizonHits;
    }
    std::printf("voxel-horizon GPU panoramic: sky_off=%u sky_on=%u horizon_hits=%u nanDepth=%u\n",
                skyOff, skyOn, horizonHits, nanDepth);
    if (nanDepth != 0)
        throw std::runtime_error("NaN depth in horizon render");
    if (horizonHits < 5000)
        throw std::runtime_error("Expected significant distant horizon hits beyond L4");
    if (skyOn >= skyOff)
        throw std::runtime_error("VERA_VOXEL_NO_HORIZON toggle did not change horizon coverage");
}


void runRecenterCheck() {
    using namespace vera;
    Context ctx;
    VeraConfig ctxCfg = vera_default_config();
    ctxCfg.width = 64;
    ctxCfg.height = 64;
    ctx.init(ctxCfg);

    VoxelWorldGPU gpu;
    gpu.init(ctx, generateProceduralVoxelWorld(1337));

    Handle<VkCommandPool, vkDestroyCommandPool> pool;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, ctx.family};
    VK(vkCreateCommandPool(ctx.device, &pci, nullptr, pool.put(ctx.device)));
    VkCommandBuffer cmd{};
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VK(vkAllocateCommandBuffers(ctx.device, &ai, &cmd));
    Handle<VkFence, vkDestroyFence> fence;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(ctx.device, &fci, nullptr, fence.put(ctx.device)));

    auto stepStream = [&](uint32_t slot, vec3 eye, bool cut) {
        VK(vkResetCommandBuffer(cmd, 0));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        VK(vkBeginCommandBuffer(cmd, &bi));
        bool copied = gpu.updateStreaming(ctx, cmd, slot, eye, cut);
        gpu.updateUniforms(slot, 0.0015f, 1.0f, 1200.0f, glm::dvec3(eye), true, true);
        VK(vkEndCommandBuffer(cmd));
        if (copied) {
            VK(vkResetFences(ctx.device, 1, &fence.h));
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            VK(vkQueueSubmit(ctx.queue, 1, &si, fence));
            VK(vkWaitForFences(ctx.device, 1, &fence.h, VK_TRUE, UINT64_MAX));
        }
        return copied;
    };

    // 1. Teleport far outside initial L4 (+-512m) to (800, 120, -600)
    const vec3 farEye(800.0f, 120.0f, -600.0f);
    stepStream(0, farEye, true);

    // Verify all 5 levels and all 6 horizon rings recentered around farEye
    for (uint32_t lvl = 0; lvl < VOXEL_LEVELS; ++lvl) {
        const auto &lv = gpu.cpu.uniforms.levels[lvl];
        int32_t expX = (int32_t(std::floor(farEye.x * lv.invBrickSize)) - int32_t(VOXEL_GRID_X / 2)) & ~3;
        int32_t expY = (int32_t(std::floor(farEye.y * lv.invBrickSize)) - int32_t(VOXEL_GRID_Y / 2)) & ~3;
        int32_t expZ = (int32_t(std::floor(farEye.z * lv.invBrickSize)) - int32_t(VOXEL_GRID_Z / 2)) & ~3;
        if (lv.originBrick[0] != expX || lv.originBrick[1] != expY || lv.originBrick[2] != expZ)
            throw std::runtime_error("Level " + std::to_string(lvl) + " did not recenter around farEye");
    }
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        const auto &rg = gpu.cpu.uniforms.horizonRings[r];
        int32_t expX = int32_t(std::floor(farEye.x * rg.invCellSize)) - int32_t(VOXEL_HORIZON_SIZE / 2);
        int32_t expZ = int32_t(std::floor(farEye.z * rg.invCellSize)) - int32_t(VOXEL_HORIZON_SIZE / 2);
        if (std::abs(rg.originCell[0] - expX) >= 2 || std::abs(rg.originCell[1] - expZ) >= 2)
            throw std::runtime_error("Horizon ring " + std::to_string(r) + " did not recenter around farEye");
    }

    // Verify incremental macroOcc matches full rebuild bit-for-bit
    {
        VoxelWorldData copy = gpu.cpu;
        rebuildVoxelMacroOccupancy(copy);
        if (std::memcmp(copy.uniforms.macroOcc, gpu.cpu.uniforms.macroOcc, sizeof(copy.uniforms.macroOcc)) != 0)
            throw std::runtime_error("Incremental macroOcc mismatch after teleport recenter");
    }

    // Verify exact ray parity vs freshly generated world centered at farEye
    {
        VoxelWorldData ref = generateProceduralVoxelWorldAt(1337, farEye);
        uint32_t mismatches = 0;
        for (int gz = -3; gz <= 3; ++gz) {
            for (int gx = -3; gx <= 3; ++gx) {
                vec3 ro = farEye + vec3(float(gx) * 28.0f, 30.0f, float(gz) * 28.0f);
                vec3 rd = glm::normalize(vec3(0.15f * float(gx), -1.0f, -0.12f * float(gz)));
                VoxelHitCPU a = voxelTraceCPU(gpu.cpu, ro, rd, 0.1f, 600.0f, 0.0015f);
                VoxelHitCPU b = voxelTraceCPU(ref, ro, rd, 0.1f, 600.0f, 0.0015f);
                if (a.hit != b.hit || (a.hit && (std::abs(a.distance - b.distance) > 1e-3f ||
                                                 a.face != b.face || a.material != b.material || a.lod != b.lod)))
                    ++mismatches;
            }
        }
        if (mismatches != 0)
            throw std::runtime_error("Recentered ray parity mismatches: " + std::to_string(mismatches));
    }

    // 2. Smooth flight back and forth: verify async streaming, macroOcc exactness, and zero pool leaks
    vec3 cur = farEye;
    uint32_t slot = 1;
    for (int step = 0; step < 80; ++step) {
        float dirSign = (step < 40) ? 1.0f : -1.0f;
        cur += vec3(3.0f * dirSign, 0.0f, -2.5f * dirSign);
        stepStream(slot % VERA_IN_FLIGHT, cur, false);
        ++slot;
        std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }
    // Drain remaining async jobs & reclaim all VERA_IN_FLIGHT retire rings
    for (int settle = 0; settle < 20; ++settle) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        stepStream(slot % VERA_IN_FLIGHT, cur, false);
        ++slot;
    }

    VoxelStreamStats st = gpu.streamStats();
    std::printf("voxel-recenter: slabs=%llu horizon=%llu teleports=%llu active=%u free=%u retired=%u watermark=%u/%u mat=%u/%u overflows=%u\n",
                (unsigned long long)st.slabsCompleted, (unsigned long long)st.horizonStripsCompleted,
                (unsigned long long)st.teleports, st.activeBricks, st.freeBricks, st.retiredBricks,
                st.brickWatermark, st.brickCapacity, st.matWatermark, st.matCapacity, st.poolOverflows);

    if (st.poolOverflows != 0)
        throw std::runtime_error("Voxel brick/mat pool overflowed during recentering");
    if (st.activeBricks + st.freeBricks + st.retiredBricks != st.brickWatermark)
        throw std::runtime_error("Brick pool accounting leak detected");
    if (st.slabsCompleted < 6 || st.horizonStripsCompleted < 1)
        throw std::runtime_error("Expected incremental slab and horizon strip updates during smooth flight");
    {
        VoxelWorldData copy = gpu.cpu;
        rebuildVoxelMacroOccupancy(copy);
        if (std::memcmp(copy.uniforms.macroOcc, gpu.cpu.uniforms.macroOcc, sizeof(copy.uniforms.macroOcc)) != 0)
            throw std::runtime_error("Incremental macroOcc mismatch after smooth flight");
    }

    // 3. Full Vera GPU render at farEye (800, 120, -600) with horizon OFF vs ON:
    //    proves 3D voxels are rendered directly underfoot (not smooth 2D horizon) AND distant horizon extends beyond new L4!
    auto renderFar = [&](bool disableHorizon, std::vector<uint32_t> &pixels, std::vector<float> &depth) {
        if (disableHorizon)
            setenv("VERA_VOXEL_NO_HORIZON", "1", 1);
        else
            unsetenv("VERA_VOXEL_NO_HORIZON");
        const uint32_t width = 320, height = 180;
        VeraConfig cfg = vera_default_config();
        cfg.scene = "voxels:1337";
        cfg.width = width;
        cfg.height = height;
        cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
        Vera *v = vera_create(&cfg);
        if (!v)
            throw std::runtime_error(std::string("vera_create recenter failed: ") + vera_error());
        VeraFrame frame = vera_default_frame();
        frame.work = VERA_WORLD;
        frame.effects = 0;
        frame.capture = 1;
        frame.camera_cut = 1;
        frame.manual_camera = 1;
        frame.eye[0] = farEye.x; frame.eye[1] = farEye.y; frame.eye[2] = farEye.z;
        frame.target[0] = farEye.x + 120.0f; frame.target[1] = farEye.y - 45.0f; frame.target[2] = farEye.z - 120.0f;
        VeraTicket ticket{};
        if (!vera_render(v, &frame, &ticket)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_render recenter failed: " + err);
        }
        VeraMetrics m{};
        if (!vera_wait(v, ticket.value, &m)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_wait recenter failed: " + err);
        }
        const size_t count = size_t(width) * height;
        pixels.resize(count);
        depth.resize(count);
        if (!vera_read(v, ticket.value, pixels.data(), depth.data(), count)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_read recenter failed: " + err);
        }
        uint32_t valErr = vera_validation_errors(v);
        vera_destroy(v);
        if (valErr != 0)
            throw std::runtime_error("Vulkan validation errors in recenter render");
    };

    std::vector<uint32_t> pixOff, pixOn;
    std::vector<float> depOff, depOn;
    renderFar(true, pixOff, depOff);
    renderFar(false, pixOn, depOn);
    unsetenv("VERA_VOXEL_NO_HORIZON");

    uint32_t voxelHits = 0, horizonHits = 0, nanDepth = 0;
    for (size_t i = 0; i < depOn.size(); ++i) {
        if (!std::isfinite(depOn[i])) ++nanDepth;
        bool isSkyOff = depOff[i] >= 0.9999995f;
        bool isSkyOn = depOn[i] >= 0.9999995f;
        if (!isSkyOff) ++voxelHits;
        if (isSkyOff && !isSkyOn) ++horizonHits;
    }
    std::printf("voxel-recenter GPU farEye(800,120,-600): voxel_hits=%u horizon_hits=%u nanDepth=%u\n",
                voxelHits, horizonHits, nanDepth);
    if (nanDepth != 0)
        throw std::runtime_error("NaN depth in recentered farEye render");
    if (voxelHits < 15000)
        throw std::runtime_error("Expected dense 3D voxel terrain directly underfoot at farEye(800,120,-600)");
    if (horizonHits < 2000)
        throw std::runtime_error("Expected distant horizon hits beyond recentered L4 at farEye(800,120,-600)");
}

void runLodFadeCheck() {
    auto renderOnce = [](bool disableFade, std::vector<uint32_t> &pixels, std::vector<float> &depth) {
        if (disableFade)
            setenv("VERA_VOXEL_NO_LOD_FADE", "1", 1);
        else
            unsetenv("VERA_VOXEL_NO_LOD_FADE");

        VeraConfig cfg = vera_default_config();
        cfg.width = 640;
        cfg.height = 360;
        cfg.scene = "voxels:1337";
        cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
        Vera *v = vera_create(&cfg);
        if (!v)
            throw std::runtime_error(std::string("vera_create lod-fade failed: ") + vera_error());

        VeraFrame f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = 0;
        f.capture = 1;
        f.camera_cut = 1;
        f.manual_camera = 1;
        f.eye[0] = 350.f; f.eye[1] = 95.f; f.eye[2] = 0.f;
        f.target[0] = 1200.f; f.target[1] = 50.f; f.target[2] = 0.f;

        VeraTicket ticket{};
        if (!vera_render(v, &f, &ticket)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_render lod-fade failed: " + err);
        }
        VeraMetrics m{};
        if (!vera_wait(v, ticket.value, &m)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_wait lod-fade failed: " + err);
        }
        const size_t count = size_t(cfg.width) * cfg.height;
        pixels.resize(count);
        depth.resize(count);
        if (!vera_read(v, ticket.value, pixels.data(), depth.data(), count)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("vera_read lod-fade failed: " + err);
        }
        uint32_t valErr = vera_validation_errors(v);
        vera_destroy(v);
        if (valErr != 0)
            throw std::runtime_error("Vulkan validation errors in LOD fade check");
    };

    std::vector<uint32_t> pixOff, pixOn;
    std::vector<float> depOff, depOn;
    renderOnce(true, pixOff, depOff);
    renderOnce(false, pixOn, depOn);
    unsetenv("VERA_VOXEL_NO_LOD_FADE");

    uint32_t nanDepth = 0, rgbChanged = 0, skyOff = 0, skyOn = 0;
    for (size_t i = 0; i < depOn.size(); ++i) {
        if (!std::isfinite(depOn[i])) ++nanDepth;
        if (depOff[i] >= 0.9999995f) ++skyOff;
        if (depOn[i] >= 0.9999995f) ++skyOn;
        if (pixOff[i] != pixOn[i]) ++rgbChanged;
    }
    const int skyDelta = std::abs(int(skyOn) - int(skyOff));
    std::printf("voxel-lod-fade: 640x360 changed=%u sky_off=%u sky_on=%u sky_delta=%d nanDepth=%u\n",
                rgbChanged, skyOff, skyOn, skyDelta, nanDepth);
    if (nanDepth != 0)
        throw std::runtime_error("NaN depth in LOD fade render");
    if (rgbChanged < 5000)
        throw std::runtime_error("VERA_VOXEL_NO_LOD_FADE toggle did not affect LOD/horizon transition pixels");
    if (skyDelta > 500)
        throw std::runtime_error("Unexpected sky leak delta with LOD fade enabled");
}

void runCustomGeneratorCheck() {
    struct FlatMesaState {
        float baseHeight;
        uint16_t surfaceMat;
        bool addFloatingBar;
    };
    auto evalCol = [](void *user, float x, float z, VeraVoxelColumn *out) {
        const auto *st = static_cast<const FlatMesaState *>(user);
        float wave = std::sin(x * 0.04f) * std::cos(z * 0.04f) * 3.0f;
        out->height = st->baseHeight + wave;
        out->water_level = -10.0f;
        out->slope = 0.1f;
        out->tree_density = 0.0f;
        out->surface_mat = st->surfaceMat;
        out->sub_mat = 6;
        out->rock_mat = 5;
        out->water_mat = 20;
    };
    auto evalVox = [](void *user, float x, float y, float z,
                      const VeraVoxelColumn *col, float voxelSize, uint32_t) -> uint8_t {
        const auto *st = static_cast<const FlatMesaState *>(user);
        if (st->addFloatingBar && std::abs(x) < 10.0f && std::abs(z) < 6.0f &&
            y >= col->height + 4.0f && y <= col->height + 7.0f) {
            return 19u; // palette 18 (glowing amber crystal) + 1
        }
        float depth = col->height - y;
        if (depth >= 0.0f) {
            uint16_t m = (depth < std::max(0.5f, voxelSize)) ? col->surface_mat : col->rock_mat;
            return uint8_t(m + 1u);
        }
        return 0u;
    };

    VeraConfig cfg = vera_default_config();
    cfg.width = 320;
    cfg.height = 180;
    cfg.scene = "voxels:1337";
    cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
    Vera *v = vera_create(&cfg);
    if (!v)
        throw std::runtime_error(std::string("vera_create custom-gen failed: ") + vera_error());

    auto captureFrame = [&](std::vector<uint32_t> &pix, std::vector<float> &dep) {
        VeraFrame f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = 0;
        f.capture = 1;
        f.camera_cut = 1;
        f.manual_camera = 1;
        f.eye[0] = 0.f; f.eye[1] = 20.f; f.eye[2] = 28.f;
        f.target[0] = 0.f; f.target[1] = 6.f; f.target[2] = 0.f;
        VeraTicket t{};
        if (!vera_render(v, &f, &t))
            throw std::runtime_error(std::string("vera_render custom-gen failed: ") + vera_error());
        VeraMetrics m{};
        if (!vera_wait(v, t.value, &m))
            throw std::runtime_error(std::string("vera_wait custom-gen failed: ") + vera_error());
        size_t n = size_t(cfg.width) * cfg.height;
        pix.resize(n);
        dep.resize(n);
        if (!vera_read(v, t.value, pix.data(), dep.data(), n))
            throw std::runtime_error(std::string("vera_read custom-gen failed: ") + vera_error());
    };

    std::vector<uint32_t> pixDefault, pixCustom1, pixCustom2, pixReset;
    std::vector<float> depDefault, depCustom1, depCustom2, depReset;

    captureFrame(pixDefault, depDefault);

    FlatMesaState st1{2.0f, 6, false}; // warm sandstone
    VeraVoxelGenerator gen1{};
    gen1.user_data = &st1;
    gen1.eval_column = evalCol;
    gen1.eval_voxel = nullptr;
    gen1.default_water_level = -10.0f;
    gen1.generation = 1;
    if (!vera_set_voxel_generator(v, &gen1))
        throw std::runtime_error(std::string("vera_set_voxel_generator(1) failed: ") + vera_error());
    captureFrame(pixCustom1, depCustom1);

    FlatMesaState st2{2.0f, 9, true}; // alpine snow + 3D floating bar
    VeraVoxelGenerator gen2 = gen1;
    gen2.user_data = &st2;
    gen2.eval_voxel = evalVox;
    gen2.generation = 2;
    if (!vera_set_voxel_generator(v, &gen2))
        throw std::runtime_error(std::string("vera_set_voxel_generator(2) failed: ") + vera_error());
    if (!vera_rebuild_voxel_world(v))
        throw std::runtime_error(std::string("vera_rebuild_voxel_world failed: ") + vera_error());
    captureFrame(pixCustom2, depCustom2);

    // Reset back to default procedural world
    if (!vera_set_voxel_generator(v, nullptr))
        throw std::runtime_error(std::string("vera_set_voxel_generator(NULL) failed: ") + vera_error());
    captureFrame(pixReset, depReset);

    uint32_t valErr = vera_validation_errors(v);
    vera_destroy(v);

    auto countDiff = [](const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
        uint32_t d = 0;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i]) ++d;
        return d;
    };
    uint32_t nanD = 0;
    for (float d : depCustom1) if (!std::isfinite(d)) ++nanD;
    for (float d : depCustom2) if (!std::isfinite(d)) ++nanD;
    uint32_t diffDefC1 = countDiff(pixDefault, pixCustom1);
    uint32_t diffC1C2 = countDiff(pixCustom1, pixCustom2);
    uint32_t diffDefReset = countDiff(pixDefault, pixReset);
    std::printf("voxel-custom-gen: diff(def,c1)=%u diff(c1,c2)=%u diff(def,reset)=%u nanDepth=%u valErr=%u\n",
                diffDefC1, diffC1C2, diffDefReset, nanD, valErr);
    if (valErr != 0)
        throw std::runtime_error("Vulkan validation errors in custom generator check");
    if (nanD != 0)
        throw std::runtime_error("NaN depth in custom generator check");
    if (diffDefC1 < 5000)
        throw std::runtime_error("Custom generator 1 did not significantly change rendered frame");
    if (diffC1C2 < 3000)
        throw std::runtime_error("Custom generator 2 (3D eval_voxel) did not significantly change rendered frame");
    if (diffDefReset > 500)
        throw std::runtime_error("Resetting generator to NULL did not restore default procedural world");
}

void runCustomPaletteCheck() {
    VeraConfig cfg = vera_default_config();
    cfg.width = 256;
    cfg.height = 144;
    cfg.scene = "voxels:777";
    cfg.flags = VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT;
    Vera *v = vera_create(&cfg);
    if (!v)
        throw std::runtime_error(std::string("vera_create custom-palette failed: ") + vera_error());

    auto capture = [&](std::vector<uint32_t> &pix, std::vector<float> &dep) {
        VeraFrame f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = 0;
        f.capture = 1;
        f.camera_cut = 1;
        f.manual_camera = 1;
        f.eye[0] = 0.0f;
        f.eye[1] = 28.0f;
        f.eye[2] = 0.0f;
        f.target[0] = 40.0f;
        f.target[1] = 10.0f;
        f.target[2] = 40.0f;
        VeraTicket t{};
        if (!vera_render(v, &f, &t))
            throw std::runtime_error(std::string("vera_render custom-palette failed: ") + vera_error());
        VeraMetrics m{};
        if (!vera_wait(v, t.value, &m))
            throw std::runtime_error(std::string("vera_wait custom-palette failed: ") + vera_error());
        size_t n = size_t(cfg.width) * cfg.height;
        pix.resize(n);
        dep.resize(n);
        if (!vera_read(v, t.value, pix.data(), dep.data(), n))
            throw std::runtime_error(std::string("vera_read custom-palette failed: ") + vera_error());
    };

    VeraVoxelMaterial defPal[VERA_VOXEL_PALETTE_SIZE]{};
    const uint32_t palCount = vera_get_voxel_palette(v, defPal, VERA_VOXEL_PALETTE_SIZE);
    if (palCount != VERA_VOXEL_PALETTE_SIZE)
        throw std::runtime_error("vera_get_voxel_palette returned unexpected count");

    std::vector<uint32_t> pixDefault, pixCustom, pixReset;
    std::vector<float> depDefault, depCustom, depReset;
    capture(pixDefault, depDefault);

    // Tint all materials strongly magenta/purple without rebuilding any voxel bricks.
    VeraVoxelMaterial customPal[VERA_VOXEL_PALETTE_SIZE]{};
    for (uint32_t i = 0; i < VERA_VOXEL_PALETTE_SIZE; ++i) {
        customPal[i] = defPal[i];
        customPal[i].base_color[0] = 0.85f;
        customPal[i].base_color[1] = 0.08f;
        customPal[i].base_color[2] = 0.72f;
    }
    if (!vera_set_voxel_palette(v, customPal, VERA_VOXEL_PALETTE_SIZE))
        throw std::runtime_error(std::string("vera_set_voxel_palette(custom) failed: ") + vera_error());
    capture(pixCustom, depCustom);

    // Reset back to built-in default palette (NULL / 0).
    if (!vera_set_voxel_palette(v, nullptr, 0))
        throw std::runtime_error(std::string("vera_set_voxel_palette(NULL) failed: ") + vera_error());
    capture(pixReset, depReset);

    uint32_t valErr = vera_validation_errors(v);
    vera_destroy(v);

    auto countDiff = [](const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
        uint32_t d = 0;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i] != b[i]) ++d;
        return d;
    };
    uint32_t nanD = 0;
    for (float d : depCustom) if (!std::isfinite(d)) ++nanD;
    for (float d : depReset) if (!std::isfinite(d)) ++nanD;
    const uint32_t diffDefCustom = countDiff(pixDefault, pixCustom);
    const uint32_t diffDefReset = countDiff(pixDefault, pixReset);
    std::printf("voxel-custom-palette: count=%u diff(def,custom)=%u diff(def,reset)=%u nanDepth=%u valErr=%u\n",
                palCount, diffDefCustom, diffDefReset, nanD, valErr);
    if (valErr != 0)
        throw std::runtime_error("Vulkan validation errors in custom palette check");
    if (nanD != 0)
        throw std::runtime_error("NaN depth in custom palette check");
    if (diffDefCustom < 5000)
        throw std::runtime_error("Custom palette did not visibly change rendered frame");
    if (diffDefReset != 0)
        throw std::runtime_error("Resetting palette to default did not match original pixels exactly");
}

void runFloatingOriginCheck() {
    VeraConfig cfg = vera_default_config();
    cfg.width = 320;
    cfg.height = 180;
    cfg.scene = "voxels:1337";
    cfg.flags = VERA_PREPASS | VERA_DEFERRED | VERA_DAYLIGHT | VERA_RESIDENT | VERA_ENABLE_RT;
    cfg.temporal = 3;
    cfg.jitter = 1;
    Vera *v = vera_create(&cfg);
    if (!v)
        throw std::runtime_error(std::string("vera_create floating-origin failed: ") + vera_error());

    const size_t count = size_t(cfg.width) * cfg.height;
    std::vector<uint32_t> pixels(count), prevPixels(count);
    std::vector<float> depth(count);

    auto renderAt = [&](const double eye[3], const double target[3], bool cut, float secs) {
        VeraFrame f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = 15;
        f.capture = 1;
        f.camera_cut = cut ? 1u : 0u;
        f.manual_camera = 1;
        f.has_camera64 = 1;
        f.seconds = secs;
        for (int i = 0; i < 3; ++i) {
            f.eye64[i] = eye[i];
            f.target64[i] = target[i];
            f.eye[i] = float(eye[i]);
            f.target[i] = float(target[i]);
        }
        VeraTicket ticket{};
        if (!vera_render(v, &f, &ticket)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("floating-origin vera_render failed: " + err);
        }
        VeraMetrics m{};
        if (!vera_wait(v, ticket.value, &m)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("floating-origin vera_wait failed: " + err);
        }
        if (!vera_read(v, ticket.value, pixels.data(), depth.data(), count)) {
            std::string err = vera_error();
            vera_destroy(v);
            throw std::runtime_error("floating-origin vera_read failed: " + err);
        }
        return m;
    };

    auto meanRgbDiff = [&](const std::vector<uint32_t> &a, const std::vector<uint32_t> &b) {
        double sum = 0.0;
        for (size_t i = 0; i < count; ++i) {
            int ar = int(a[i] & 0xffu), ag = int((a[i] >> 8) & 0xffu), ab = int((a[i] >> 16) & 0xffu);
            int br = int(b[i] & 0xffu), bg = int((b[i] >> 8) & 0xffu), bb = int((b[i] >> 16) & 0xffu);
            sum += (std::abs(ar - br) + std::abs(ag - bg) + std::abs(ab - bb)) / (3.0 * 255.0);
        }
        return sum / double(count);
    };

    // 1. Teleport to 50 km on X and Z (~70.7 km from world origin) and settle TAA for 16 stationary frames
    double eye[3] = {50000.0, 52.0, 50000.0};
    double target[3] = {50000.0, 12.0, 49860.0};
    VeraMetrics lastM{};
    for (int i = 0; i < 16; ++i) {
        if (i == 15)
            prevPixels = pixels;
        lastM = renderAt(eye, target, i == 0, float(i) * (1.0f / 60.0f));
    }

    uint32_t hitPixels = 0, nanDepth = 0;
    double lumaSum = 0.0;
    uint32_t minG = 255, maxG = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!std::isfinite(depth[i]))
            ++nanDepth;
        else if (depth[i] < 0.9999f)
            ++hitPixels;
        uint32_t p = pixels[i];
        uint32_t r = p & 0xffu, g = (p >> 8) & 0xffu, b = (p >> 16) & 0xffu;
        minG = std::min(minG, g);
        maxG = std::max(maxG, g);
        lumaSum += (0.2126 * r + 0.7152 * g + 0.0722 * b) / 255.0;
    }
    const double stationaryDiff = meanRgbDiff(prevPixels, pixels);
    const double meanLuma = lumaSum / double(count);

    // 2. Smooth sub-meter steps (+0.05 m along X) at 50 km from origin
    double maxStepDiff = 0.0;
    uint32_t stepNanDepth = 0;
    uint32_t minStepHits = uint32_t(count);
    for (int s = 1; s <= 4; ++s) {
        prevPixels = pixels;
        eye[0] += 0.05;
        target[0] += 0.05;
        lastM = renderAt(eye, target, false, float(15 + s) * (1.0f / 60.0f));
        maxStepDiff = std::max(maxStepDiff, meanRgbDiff(prevPixels, pixels));
        uint32_t sh = 0;
        for (size_t i = 0; i < count; ++i) {
            if (!std::isfinite(depth[i]))
                ++stepNanDepth;
            else if (depth[i] < 0.9999f)
                ++sh;
        }
        minStepHits = std::min(minStepHits, sh);
    }

    const uint32_t valErr = vera_validation_errors(v);
    vera_destroy(v);

    std::printf("voxel-trace floating-origin @50km: hits=%u/%zu nan=%u meanLuma=%.3f G=[%u,%u] "
                "stationaryDiff=%.5f maxStepDiff=%.5f minStepHits=%u gpu=%.3fms\n",
                hitPixels, count, nanDepth + stepNanDepth, meanLuma, minG, maxG,
                stationaryDiff, maxStepDiff, minStepHits, lastM.gpu_ms);
    if (valErr != 0)
        throw std::runtime_error("Vulkan validation errors in floating-origin test");
    if (nanDepth != 0 || stepNanDepth != 0)
        throw std::runtime_error("NaN depth values at 50 km from origin");
    if (hitPixels < count / 5 || minStepHits < count / 5 || meanLuma < 0.05 || (maxG - minG) < 25)
        throw std::runtime_error("Degenerate or empty frame at 50 km from origin");
    if (stationaryDiff > 0.01)
        throw std::runtime_error("Stationary TAA jitter too high at 50 km: " + std::to_string(stationaryDiff));
    if (maxStepDiff > 0.08)
        throw std::runtime_error("Temporal reprojection unstable during sub-meter motion at 50 km: " + std::to_string(maxStepDiff));
}

} // namespace

int main(int argc, char **argv) {
    try {
        if (argc < 2)
            throw std::runtime_error("usage: voxel-trace-test <csVoxelVerify.spv>");
        runGpuVsCpuCheck(argv[1]);
        runFullPipelineCheck();
        runPrepassParityCheck();
        runHorizonCheck();
        runRecenterCheck();
        runLodFadeCheck();
        runCustomGeneratorCheck();
        runCustomPaletteCheck();
        runFloatingOriginCheck();
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "voxel-trace FAILED: %s\n", e.what());
        return 1;
    }
}
