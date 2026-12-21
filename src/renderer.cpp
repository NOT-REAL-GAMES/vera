#include "core.hpp"
#include "live_assets.hpp"
#include "calibration.hpp"
#include <limits>
#ifdef VERA_HAS_WORLD
#include "world.hpp"
#include "stage.hpp"
#endif
using namespace vera;
namespace {
thread_local std::string error;
struct Slot {
    Handle<VkCommandPool, vkDestroyCommandPool> pool;
    Handle<VkQueryPool, vkDestroyQueryPool> queries;
    VkCommandBuffer cmd{};
    Image color, depth, output;
    Buffer pixels, depthReadback;
    VeraMetrics metrics{};
    double sparseTraceMs{};
    bool measureSparse{};
    uint64_t value = 0;
    bool captured = false, collected = false, sampling = false;
    uint32_t work{};
    void init(Context &c, VkExtent2D input, VkExtent2D out, bool ids, bool temporal, bool storageColor) {
        VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                   VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, c.family};
        VK(vkCreateCommandPool(c.device, &ci, nullptr, pool.put(c.device)));
        VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VK(vkAllocateCommandBuffers(c.device, &ca, &cmd));
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        qi.queryType = VK_QUERY_TYPE_TIMESTAMP;
        qi.queryCount = 9; // Index 8 separates sparse ray traversal from full-resolution resolve.
        VK(vkCreateQueryPool(c.device, &qi, nullptr, queries.put(c.device)));
        auto flags =
            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        color.init(c, input,
                   ids        ? VK_FORMAT_R32_UINT
                   : temporal ? hdrFormat
                              : colorFormat,
                   flags | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                       (storageColor ? VK_IMAGE_USAGE_STORAGE_BIT : 0));
        depth.init(c, input, depthFormat, flags | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        if (temporal)
            output.init(c, out, colorFormat, flags | VK_IMAGE_USAGE_STORAGE_BIT);
    }
    void copy(Context &c, Image &image, Buffer &target) {
        if (!target.mapped)
            target.init(c, 4ull * image.extent.width * image.extent.height, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VkBufferImageCopy r{};
        r.imageSubresource = {image.aspect(), 0, 0, 1};
        r.imageExtent = {image.extent.width, image.extent.height, 1};
        vkCmdCopyImageToBuffer(cmd, image.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, target.buffer, 1, &r);
    }
};
} // namespace
#if VERA_OPT_TIMESTAMPS
constexpr bool passTimestamps = false;
#else
constexpr bool passTimestamps = true;
#endif

struct Vera {
    Context ctx;
    VeraConfig cfg{};
    VkExtent2D out{}, input{};
    std::unique_ptr<Grid> grid;
    Calibration calibration;
#ifdef VERA_HAS_WORLD
    std::unique_ptr<World> world;
    std::unique_ptr<Stage> stageScene;
    uint64_t releasedThrough{};
#endif
    Slot slots[VERA_IN_FLIGHT];
    Handle<VkSemaphore, vkDestroySemaphore> timeline;
    uint64_t serial{};
    uint32_t rtQuality[4] = {VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM};
    std::string scenePath_; // owns cfg.scene, so a reloaded cache path outlives the scene
    uint32_t baseFlags{};   // flags as configured, before per-scene adjustments
    // Destroy the current scene (grid/world/stage) and load `scene` on the same device.
    // `dest` is the optional converted-cache output directory for streamed scenes.
    // Keeps ctx, the slots and the timeline: used by vera_create_scene and vera_set_scene.
    void loadScene(const char *scene, const char *dest, const char *camera) {
        // Build the replacement before tearing the current scene down: a rejected
        // pack (corrupt file, truncated cache, bad sky) then leaves the old scene
        // intact instead of a renderer with nothing loaded. The two scenes briefly
        // coexist, which doubles scene memory until the commit below.
        const std::string previous = scenePath_;
        const uint32_t previousFlags = cfg.flags;
        scenePath_.assign(scene ? scene : "");
        // An empty path means "no scene": cfg.scene must be null, not a pointer to "".
        cfg.scene = scenePath_.empty() ? nullptr : scenePath_.c_str();
        // A reload sees the flags a fresh create with the same config would; the
        // streamed RESIDENT clear must not leak into a later pack scene.
        cfg.flags = baseFlags;
        const bool streamed = cfg.scene && stage::isStage(cfg.scene);
        if (streamed)
            cfg.flags &= ~VERA_RESIDENT;
        std::unique_ptr<Grid> freshGrid;
#ifdef VERA_HAS_WORLD
        std::unique_ptr<World> freshWorld;
        std::unique_ptr<Stage> freshStage;
#endif
        try {
            if (!cfg.scene) {
                freshGrid = std::make_unique<Grid>(ctx);
                freshGrid->init(cfg.flags & VERA_CHECK_IDS, cfg.flags & VERA_ENABLE_OBJECTS);
            } else {
#ifdef VERA_HAS_WORLD
                if (streamed)
                    freshStage = std::make_unique<Stage>(ctx, cfg, input, out, dest, camera);
                else
                    freshWorld = std::make_unique<World>(ctx, cfg, input, out);
#else
                throw std::runtime_error("scene support unavailable");
#endif
            }
        } catch (...) {
            scenePath_ = previous;
            cfg.scene = scenePath_.empty() ? nullptr : scenePath_.c_str();
            cfg.flags = previousFlags;
            throw;
        }
        // Commit: the old scene and its in-flight tickets die with the swap.
        grid.reset();
#ifdef VERA_HAS_WORLD
        world.reset();
        stageScene.reset();
        // Tickets up to serial died with the old scene, so their build inputs are
        // already gone. Counting from serial keeps collect() from replaying them
        // against the fresh world's slots.
        releasedThrough = serial;
#endif
        grid = std::move(freshGrid);
#ifdef VERA_HAS_WORLD
        world = std::move(freshWorld);
        stageScene = std::move(freshStage);
#endif
        if (grid)
            calibration.init(ctx, cfg);
    }
    void init(const VeraConfig &config, const char *cache, const char *camera) {
        cfg = config;
        bool streamed = cfg.scene && stage::isStage(cfg.scene);
        require(streamed || ((!camera || !*camera) && (!cache || !*cache)), "camera or scene cache requires USD or VERAAS03");
        if (streamed) cfg.flags &= ~VERA_RESIDENT;
        require(cfg.width && cfg.height && cfg.width <= 16384 && cfg.height <= 16384, "unsupported extent");
        require(cfg.scale_percent > 0 && cfg.scale_percent <= 100 && cfg.temporal <= 4,
                "invalid scale or preset");
        require(cfg.scale_percent == 100 || (cfg.temporal && cfg.temporal != 4),
                "reduced resolution requires upscaling");
        require(cfg.scene || (!cfg.temporal && cfg.scale_percent == 100),
                "grid tests require native resolution");
        require(!(cfg.flags & VERA_DENOISE_RT) || ((cfg.flags & VERA_ENABLE_RT) && cfg.temporal),
                "ray denoising requires RT and temporal reconstruction");
        require(!cfg.scene || !(cfg.flags & VERA_CHECK_IDS), "ID test supports grid only");
        auto variant =
            cfg.flags & (VERA_REFERENCE_RT | VERA_INDEPENDENT_AO | VERA_RESTIR_GI | VERA_RESTIR_FAST);
        require((variant & (variant - 1u)) == 0, "conflicting ray tracing variants");
        const auto sparseGrid = cfg.flags & (VERA_SPARSE_2X2 | VERA_SPARSE_2X4 | VERA_SPARSE_5X4);
        require(!sparseGrid || (cfg.flags & VERA_SPARSE_RT), "a sparse grid requires sparse RT");
        require((sparseGrid & (sparseGrid - 1u)) == 0, "sparse RT accepts at most one grid");
        if (cfg.flags & VERA_SPARSE_RT) {
            const auto required = VERA_ENABLE_RT | (streamed ? 0u : uint32_t(VERA_RESIDENT)) | VERA_DEFERRED | VERA_DAYLIGHT;
            // Point lights imply VERA_DAYLIGHT below, which disables the route lamps.
            if (cfg.flags & VERA_POINT_LIGHTS)
                cfg.flags |= VERA_DAYLIGHT;
            require(cfg.scene && cfg.temporal && (cfg.flags & required) == required,
                    "sparse RT needs resident deferred daylight RT and KRU");
            require(!variant && !(cfg.flags & VERA_DENOISE_RT),
                    "sparse RT is incompatible with ray overrides and the ray denoiser");
            // Sparse night keeps its own lamp reservoirs in the ray guide.
            require(!(cfg.flags & (VERA_RESTIR_DI | VERA_DI_REFERENCE | raygenFlags)),
                    "sparse RT point lights are incompatible with DI variants and raygen modes");
        }
        const auto di = cfg.flags & (VERA_RESTIR_DI | VERA_DI_REFERENCE);
        require(!di || (cfg.flags & VERA_POINT_LIGHTS), "DI variants require point lights");
        require((di & (di - 1u)) == 0, "conflicting direct lighting variants");
        if (auto mode = cfg.flags & raygenFlags) {
            constexpr auto required = VERA_POINT_LIGHTS | VERA_RESTIR_DI | VERA_RESTIR_FAST;
            require(!(mode & (mode - 1u)) && (cfg.flags & required) == required,
                    "choose one raygen mode with point lights, ReSTIR DI and Fast GI");
#ifndef VERA_BUILD_SER
            throw std::runtime_error("raygen experiments require configuring with -DVERA_SER=ON");
#endif
        }
        if (cfg.flags & VERA_POINT_LIGHTS) {
            constexpr auto required = VERA_RESIDENT | VERA_DEFERRED | VERA_ENABLE_RT;
            require(cfg.scene && (cfg.flags & required) == required && !(cfg.flags & VERA_REFERENCE_RT),
                    "point lights require resident deferred coherent RT");
            require(!variant || (variant == VERA_RESTIR_FAST && !(cfg.flags & VERA_DI_REFERENCE)),
                    "point lights support shared or Fast GI, reference requires shared GI");
            cfg.flags |= VERA_DAYLIGHT; // disable procedural route lamps
        }
        ctx.init(cfg);
        out = {cfg.width, cfg.height};
        auto scale = [&](uint32_t n) {
            // The 3x preset supports odd sizes. Round each dimension independently.
            if (cfg.temporal == 1 && cfg.scale_percent == 33)
                return std::max(1u, (n + 1) / 3);
            return std::max(1u, n * cfg.scale_percent / 100);
        };
        input = {scale(cfg.width), scale(cfg.height)};
        VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                       VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
        VK(vkCreateSemaphore(ctx.device, &si, nullptr, timeline.put(ctx.device)));
        for (auto &slot : slots)
            slot.init(ctx, input, out, cfg.flags & VERA_CHECK_IDS, cfg.temporal, wantsCoherentRT(ctx, cfg));
        baseFlags = cfg.flags;
        loadScene(cfg.scene, cache, camera);
    }
    VkResult sync(uint64_t v) const {
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &timeline.h, &v};
        return vkWaitSemaphores(ctx.device, &wi, UINT64_MAX);
    }
    ~Vera() {
        if (serial)
            sync(serial);
    }
    Slot &collect(uint64_t value) {
        require(value > 0 && value <= serial && serial - value < VERA_IN_FLIGHT,
                "expired or invalid frame ticket");
        auto &s = slots[(value - 1) % VERA_IN_FLIGHT];
        if (s.collected)
            return s;
        VK(sync(value));
#ifdef VERA_HAS_WORLD
        // Both submission paths signal this timeline in order at ALL_COMMANDS.
        // A later ticket covers earlier builds even if metrics are read out of
        // order. Each slot still pins its submitted batch until collect returns.
        if (world && (cfg.flags & VERA_ENABLE_RT)) {
            while (releasedThrough < value) {
                world->releaseBuildInputs(uint32_t(releasedThrough % VERA_IN_FLIGHT));
                ++releasedThrough;
            }
        }
#endif
        uint64_t q[9]{};
        VK(vkGetQueryPoolResults(ctx.device, s.queries, 0,
                                 grid || !passTimestamps ? 2u : 8u + s.measureSparse, sizeof(q), q, 8,
                                 VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
        uint64_t mask = ~uint64_t(0) >> (64 - ctx.timestampBits);
        auto span = [&](int a, int b) {
            return double((q[b] - q[a]) & mask) * ctx.props.limits.timestampPeriod * 1e-6;
        };
        unsigned end = grid || !passTimestamps ? 1 : 7;
        s.metrics.gpu_ms = span(0, end);
        s.sparseTraceMs = s.measureSparse ? span(3, 8) : 0;
        s.metrics.gpu_end_ticks = q[end];
        if (!grid && passTimestamps) {
            s.metrics.ray_build_ms = span(0, 1);
            s.metrics.setup_ms = span(1, 2);
            s.metrics.visibility_ms = span(2, 3);
            s.metrics.lighting_ms = span(3, 4);
            s.metrics.glass_ms = span(4, 5);
            s.metrics.reconstruction_ms = cfg.temporal ? span(5, 6) : 0;
            s.metrics.delivery_ms = span(cfg.temporal ? 6 : 5, 7);
        }
        if (s.sampling) {
            calibration.observe(s.work, s.metrics);
            s.metrics.calibration_samples = calibration.samples(s.work);
        }
        s.collected = true;
        return s;
    }
    VeraTicket render(const VeraFrame &f, VkImageView motion = VK_NULL_HANDLE) {
        require(f.work <= VERA_WORLD && ((f.work == VERA_WORLD) == bool(cfg.scene)),
                "workload does not match renderer");
        require(f.effects <= 15 && (!f.effects || (cfg.flags & VERA_ENABLE_RT)), "ray queries not enabled");
        if (cfg.flags & VERA_SPARSE_RT)
            require(f.effects == 15 && std::isfinite(f.budget_ms) && f.budget_ms >= 0,
                    "sparse RT requires mask 15 and a nonnegative budget");
        if ((cfg.flags & VERA_POINT_LIGHTS) && !(cfg.flags & VERA_SPARSE_RT))
            require(f.effects == 15 && f.budget_ms == 0 &&
                        std::all_of(f.maximum, f.maximum + 4, [](float r) { return r == 1.f; }),
                    "point lights require all four RT effects at fixed full rate");
        require(f.path <= VERA_INDIRECT && std::isfinite(f.seconds), "invalid frame parameters");
        uint32_t index = uint32_t(serial % VERA_IN_FLIGHT);
        auto &s = slots[index];
        double lastGpu = 0;
        if (s.value)
            lastGpu = collect(s.value).metrics.gpu_ms;
        auto start = Clock::now();
        s.metrics = {};
        s.measureSparse = passTimestamps && (cfg.flags & VERA_SPARSE_RT) && f.budget_ms > 0;
        auto c = s.cmd;
        VK(vkResetCommandPool(ctx.device, s.pool, 0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                       VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        VK(vkBeginCommandBuffer(c, &begin));
        vkCmdResetQueryPool(c, s.queries, 0, grid || !passTimestamps ? 2u : 8u + s.measureSparse);
        vkCmdWriteTimestamp2(c, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, s.queries, 0);
        Image &dst = cfg.temporal ? s.output : s.color;
        if (grid) {
            beginPass(c, &s.color, s.depth);
            auto selected = f;
            s.work = f.work;
            selected.path = calibration.select(f, s.sampling);
            s.metrics.selected_path = selected.path;
            s.metrics.calibration_samples = calibration.samples(f.work);
            grid->draw(c, out, selected);
            vkCmdEndRendering(c);
        }
#ifdef VERA_HAS_WORLD
        else if (stageScene)
            stageScene->record(c, s.queries, index, s.color, s.depth, s.output, f, s.metrics, lastGpu,
                          s.sparseTraceMs, motion);
        else
            world->record(c, s.queries, index, s.color, s.depth, s.output, f, s.metrics, lastGpu,
                          s.sparseTraceMs, motion);
#else
        (void)lastGpu;
#endif
#ifdef VERA_HAS_WORLD
        if (world || stageScene)
            (world ? world->live() : stageScene->live()).metrics(s.metrics);
#endif
        dst.barrier(c, cfg.temporal ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        s.captured = f.capture;
        if (f.capture) {
            s.copy(ctx, dst, s.pixels);
            s.depth.barrier(c,
                            cfg.temporal ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                         : VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            s.copy(ctx, s.depth, s.depthReadback);
        }
        if (f.destination) {
            require(!(cfg.flags & VERA_CHECK_IDS) && f.final_layout != VK_IMAGE_LAYOUT_UNDEFINED,
                    "invalid destination");
            transition(c, f.destination, VK_IMAGE_ASPECT_COLOR_BIT, f.initial_layout,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkImageBlit blit{};
            blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = blit.dstOffsets[1] = {int32_t(out.width), int32_t(out.height), 1};
            vkCmdBlitImage(c, dst.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f.destination,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_NEAREST);
            transition(c, f.destination, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       f.final_layout);
        }
        bool readback = f.capture;
#if VERA_OPT_COUNTERS
        readback |= (cfg.flags & VERA_POINT_LIGHTS) != 0;
#endif
        if (readback) {
            // Make capture copies and diagnostic atomics visible to the host
            // before a timeline wait releases this slot to the CPU.
            VkMemoryBarrier2 host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            host.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            host.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
            host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &host;
            vkCmdPipelineBarrier2(c, &dep);
        }
        vkCmdWriteTimestamp2(c, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, s.queries,
                             grid || !passTimestamps ? 1 : 7);
        VK(vkEndCommandBuffer(c));
        VkSemaphoreSubmitInfo sig[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, timeline,
                                         serial + 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT},
                                        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, f.signal_binary, 0,
                                         VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}};
        VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, f.wait_binary, 0,
                                   VK_PIPELINE_STAGE_2_TRANSFER_BIT |
                                       (motion ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0)};
        VkCommandBufferSubmitInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, c};
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos = &info;
        submit.signalSemaphoreInfoCount = f.signal_binary ? 2 : 1;
        submit.pSignalSemaphoreInfos = sig;
        if (f.wait_binary) {
            submit.waitSemaphoreInfoCount = 1;
            submit.pWaitSemaphoreInfos = &wait;
        }
        ctx.submitOne(submit);
        s.metrics.cpu_ms = ms(start);
        s.value = ++serial;
        s.collected = false;
        return {serial, timeline, dst.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    }
};
static LiveAssets &liveAssets(Vera *v) {
#ifdef VERA_HAS_WORLD
    if (v && v->world) return v->world->live();
    if (v && v->stageScene) return v->stageScene->live();
#endif
    throw std::runtime_error("Live assets require a world");
}
extern "C" {
VeraConfig vera_default_config() {
    VeraConfig c{};
    c.abi_version = VERA_ABI_VERSION;
    c.flags = VERA_PREPASS;
    c.width = 3440;
    c.height = 1440;
    c.scale_percent = 100;
    return c;
}
VeraFrame vera_default_frame() {
    VeraFrame f{};
    f.path = VERA_INDEXED;
    for (int i = 0; i < 4; i++) {
        f.minimum[i] = i < 2 ? .25f : .0625f;
        f.maximum[i] = 1;
        f.priority[i] = i < 2 ? 2 : 1;
    }
    return f;
}
#define CATCH(ret)                                                                                           \
    catch (const std::exception &ex) {                                                                       \
        error = ex.what();                                                                                   \
        return ret;                                                                                          \
    }                                                                                                        \
    catch (...) {                                                                                            \
        error = "unknown renderer exception";                                                                \
        return ret;                                                                                          \
    }
Vera *vera_create(const VeraConfig *config) {return vera_create_scene(config,nullptr,nullptr);}
Vera *vera_create_scene(const VeraConfig *config,const char*cache,const char*camera) try {
    require(config && config->abi_version == VERA_ABI_VERSION, "invalid Vera ABI");
    auto v = std::make_unique<Vera>();
    v->init(*config,cache,camera);
    return v.release();
}
CATCH(nullptr)
int vera_asset_submit(Vera *v, uint64_t id, uint64_t revision, const char *path, const float *matrix,
                      uint32_t alone) try {
    require(alone <= 1, "Invalid import mode");
    liveAssets(v).submit(id, revision, path, matrix, alone != 0);
    return 1;
} CATCH(0)
int vera_asset_status(Vera *v, uint64_t id, VeraAssetStatus *out) try {
    require(out, "Missing asset status output");
    *out = liveAssets(v).status(id);
    return 1;
} CATCH(0)
int vera_asset_commit(Vera *v, uint64_t id) try {
    liveAssets(v).commit(id);
    return 1;
} CATCH(0)
int vera_asset_cancel(Vera *v, uint64_t id) try {
    liveAssets(v).cancel(id);
    return 1;
} CATCH(0)
int vera_asset_clear(Vera *v) try {
    liveAssets(v).clear();
    return 1;
} CATCH(0)
int vera_asset_remove(Vera *v, uint64_t id) try {
    liveAssets(v).remove(id);
    return 1;
} CATCH(0)
int vera_asset_transform(Vera *v, uint64_t id, const float *m) try {
    liveAssets(v).transform(id, m);
    return 1;
} CATCH(0)
int vera_asset_actor_info(Vera *v, uint64_t id, uint32_t part, VeraActorInfo *out) try {
    require(out, "Missing actor information output");
    *out = liveAssets(v).actorInfo(id, part);
    return 1;
} CATCH(0)
int vera_asset_actor_play(Vera *v, uint64_t id, uint32_t part, uint32_t clip, uint32_t loop) try {
    require(loop <= 1, "Invalid playback mode");
    liveAssets(v).play(id, part, clip, loop != 0);
    return 1;
} CATCH(0)
int vera_asset_actor_transform(Vera *v, uint64_t id, uint32_t part, const float *m, uint32_t visible) try {
    require(visible <= 1, "Invalid visibility");
    liveAssets(v).pose(id, part, m, visible != 0);
    return 1;
} CATCH(0)
int vera_set_scene(Vera *v, const char *cache, const char *camera) try {
    require(v && cache && *cache, "scene reload requires a scene cache path");
    require(stage::isStage(cache) || (!camera || !*camera), "camera requires a USD or VERAAS03 scene");
    // Wait for every in-flight frame so no GPU work still references the old scene
    // before its acceleration structures and buffers are destroyed and rebuilt.
    v->sync(v->serial);
    v->loadScene(cache, nullptr, camera);
    return 1;
} CATCH(0)
int vera_scene_status(Vera *v,VeraSceneStatus *status) try {
    require(v && v->stageScene && status,"expected a v3 scene and status");
    *status=v->stageScene->status();
    return 1;
} CATCH(0)
int vera_camera(Vera *v,uint32_t index,VeraCamera *result) try {
    require(v && v->stageScene && result,"expected a v3 scene and camera");
    *result=v->stageScene->camera(index);
    return 1;
} CATCH(0)
int vera_select_camera(Vera *v,const char *name) try {
    require(v && v->stageScene,"expected a v3 scene");
    v->stageScene->select(name);
    return 1;
} CATCH(0)
const char *vera_error() { return error.c_str(); }
VeraBackend vera_backend(Vera *v) { return v ? static_cast<VeraBackend &>(v->ctx) : VeraBackend{}; }
VeraFullRateGI vera_full_rate_gi(Vera *v) {
#ifdef VERA_HAS_WORLD
    if (v && v->stageScene && (v->cfg.flags&VERA_ENABLE_RT) && !(v->cfg.flags&VERA_SPARSE_RT))return VERA_GI_SHARED;
    if (v && v->world)
        return v->world->fullRateGI();
#endif
    return VERA_GI_NONE;
}
uint32_t vera_validation_errors(Vera *v) { return v ? v->ctx.errors.load() : 0; }
int vera_set_daylight(Vera *v, uint32_t enabled) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world && (v->cfg.flags & VERA_POINT_LIGHTS), "point lights not enabled");
    v->world->setDaylight(enabled != 0);
    return 1;
#else
    (void)v;
    (void)enabled;
    throw std::runtime_error("scene required");
#endif
}
CATCH(0)
int vera_route_camera(Vera *v, float seconds, VeraCamera *result) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world && result, "expected a route or voxel scene and a camera");
    *result = v->world->routeCamera(seconds);
    return 1;
#else
    (void)v;
    (void)seconds;
    (void)result;
    throw std::runtime_error("scene required");
#endif
}
CATCH(0)
int vera_set_point_lights(Vera *v, const VeraPointLight *lights, uint32_t count) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world && (v->cfg.flags & VERA_POINT_LIGHTS), "point lights not enabled");
    require((!count || lights) && count <= 65535, "invalid point light list");
    v->world->setPointLights({lights, count});
    return 1;
#else
    (void)v;
    (void)lights;
    (void)count;
    throw std::runtime_error("scene required");
#endif
}
CATCH(0)
int vera_set_restir_di(Vera *v, uint32_t enabled) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world && (v->cfg.flags & VERA_RESTIR_DI), "ReSTIR DI was not requested at creation");
    require(enabled <= 1, "expected a boolean DI mode");
    v->world->setRestirDI(enabled != 0);
    return 1;
#else
    (void)v;
    (void)enabled;
    throw std::runtime_error("scene required");
#endif
}
CATCH(0)
int vera_set_rt_quality(Vera *v, const uint32_t quality[4]) try {
    require(v && quality, "null argument");
    for (int i = 0; i < 4; ++i)
        require(quality[i] <= VERA_RT_HIGH, "RT quality tier must be 0..3");
    for (int i = 0; i < 4; ++i)
        v->rtQuality[i] = quality[i];
#ifdef VERA_HAS_WORLD
    if (v->world)
        v->world->setRTQuality(quality);
    else if (v->stageScene)
        v->stageScene->setRTQuality(quality);
#endif
    return 1;
}
CATCH(0)
void vera_rt_quality(const Vera *v, uint32_t quality[4]) {
    if (!quality)
        return;
    if (!v) {
        for (int i = 0; i < 4; ++i)
            quality[i] = VERA_RT_MEDIUM;
        return;
    }
    for (int i = 0; i < 4; ++i)
        quality[i] = v->rtQuality[i];
}
uint32_t vera_actor_count(Vera *v) {
#ifdef VERA_HAS_WORLD
    return v && v->world ? v->world->actorCount() : 0;
#else
    (void)v;
    return 0;
#endif
}
int vera_actor_info(Vera *v, uint32_t actor, VeraActorInfo *info) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world && info, "expected an actor scene and info output");
    *info = v->world->actorInfo(actor);
    return 1;
#else
    (void)v; (void)actor; (void)info;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
int vera_actor_play(Vera *v, uint32_t actor, uint32_t clip, float start_seconds, uint32_t loop) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "expected an actor scene");
    v->world->playActor(actor, clip, start_seconds, loop);
    return 1;
#else
    (void)v; (void)actor; (void)clip; (void)start_seconds; (void)loop;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
int vera_actor_set_joints(Vera *v, uint32_t actor, const float *matrices4x4, uint32_t count) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "expected an actor scene");
    v->world->setActorJoints(actor, matrices4x4, count);
    return 1;
#else
    (void)v; (void)actor; (void)matrices4x4; (void)count;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
int vera_actor_set_weights(Vera *v, uint32_t actor, const float *weights, uint32_t count) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "expected an actor scene");
    v->world->setActorWeights(actor, weights, count);
    return 1;
#else
    (void)v; (void)actor; (void)weights; (void)count;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
int vera_actor_set_transform(Vera *v, uint32_t actor, const float *matrix4x4) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "expected an actor scene");
    v->world->setActorTransform(actor, matrix4x4);
    return 1;
#else
    (void)v; (void)actor; (void)matrix4x4;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
int vera_actor_set_visible(Vera *v, uint32_t actor, uint32_t visible) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "expected an actor scene");
    v->world->setActorVisible(actor, visible);
    return 1;
#else
    (void)v; (void)actor; (void)visible;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
int vera_actor_reset_history(Vera *v, uint32_t actor) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "expected an actor scene");
    v->world->resetActorHistory(actor);
    return 1;
#else
    (void)v; (void)actor;
    throw std::runtime_error("scene required");
#endif
} CATCH(0)
void vera_destroy(Vera *v) { delete v; }
int vera_render(Vera *v, const VeraFrame *f, VeraTicket *t) try {
    require(v && f && t, "null argument");
    *t = v->render(*f);
    return 1;
}
CATCH(0)
int vera_render_with_motion(Vera *v, const VeraFrame *f, VkImageView motion, VeraTicket *t) try {
    require(v && f && t && motion && v->cfg.temporal, "motion vectors require temporal reconstruction");
    *t = v->render(*f, motion);
    return 1;
}
CATCH(0)
int vera_wait(Vera *v, uint64_t value, VeraMetrics *m) try {
    require(v, "null renderer");
    auto &s = v->collect(value);
    if (m)
        *m = s.metrics;
    return 1;
}
CATCH(0)
int vera_read(Vera *v, uint64_t value, uint32_t *pixels, float *depth, uint64_t count) try {
    require(v && count >= uint64_t(v->out.width) * v->out.height, "readback capacity is too small");
    auto &s = v->collect(value);
    require(s.captured, "capture was not requested");
    if (pixels)
        memcpy(pixels, s.pixels.mapped, s.pixels.size);
    if (depth)
        memcpy(depth, s.depthReadback.mapped, s.depthReadback.size);
    return 1;
}
CATCH(0)
int vera_set_voxel_generator(Vera *v, const VeraVoxelGenerator *gen) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "voxel scene required");
    v->world->setVoxelGenerator(gen);
    return 1;
#else
    (void)v;
    (void)gen;
    throw std::runtime_error("voxel scene required");
#endif
}
CATCH(0)
int vera_rebuild_voxel_world(Vera *v) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "voxel scene required");
    v->world->rebuildVoxelWorld();
    return 1;
#else
    (void)v;
    throw std::runtime_error("voxel scene required");
#endif
}
CATCH(0)
int vera_set_voxel_palette(Vera *v, const VeraVoxelMaterial *materials, uint32_t count) try {
#ifdef VERA_HAS_WORLD
    require(v && v->world, "voxel scene required");
    v->world->setVoxelPalette(materials, count);
    return 1;
#else
    (void)v;
    (void)materials;
    (void)count;
    throw std::runtime_error("voxel scene required");
#endif
}
CATCH(0)
uint32_t vera_get_voxel_palette(Vera *v, VeraVoxelMaterial *out_materials, uint32_t max_count) {
#ifdef VERA_HAS_WORLD
    if (v && v->world)
        return v->world->getVoxelPalette(out_materials, max_count);
    return World::defaultVoxelPalette(out_materials, max_count);
#else
    (void)v;
    (void)out_materials;
    (void)max_count;
    return 0;
#endif
}
int vera_stream_control(Vera *v, uint32_t paused, uint32_t evict) try {
#ifdef VERA_HAS_WORLD
    require(v && (v->world || v->stageScene), "scene required");
    liveAssets(v).control(paused, evict);
    if(v->stageScene)v->stageScene->control(paused,evict);
    else v->world->control(paused, evict);
    return 1;
#else
    (void)v;
    (void)paused;
    (void)evict;
    throw std::runtime_error("scene required");
#endif
}
CATCH(0)
}
