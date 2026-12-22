#include "world.hpp"
#include "live_assets.hpp"
#include "csLiveTracePlain.hpp"
#include "csLiveTraceActors.hpp"
#include "csLiveTraceLights.hpp"
#include "csLiveTraceActorsLights.hpp"
#include "csLiveResolvePlain.hpp"
#include "csLiveResolveActors.hpp"
#include "csLiveResolveLights.hpp"
#include "csLiveResolveActorsLights.hpp"
#include "voxel_world.hpp"
#include "csVoxelPrepass.hpp"
#include "fsVoxelPrimary.hpp"
#include "fsDeferredVoxels.hpp"
#include "fsDeferredRTVoxels.hpp"
#include "csFullVoxels.hpp"
#include "csFullVoxelsHDR.hpp"
#include "csSparseTraceVoxels.hpp"
#include "csSparseResolveVoxels.hpp"
#include "csLightsVoxels.hpp"
#include "csLightsVoxelsHDR.hpp"
#include "csSparseLightsTraceVoxels.hpp"
#include "csSparseLightsResolveVoxels.hpp"
#include "vsMixedVisibility.hpp"
#include "fsMixed.hpp"
#include "fsMixedRT.hpp"
#include "fsMixedLights.hpp"
#include "csMixed.hpp"
#include "csMixedHDR.hpp"
#include "csMixedLights.hpp"
#include "csMixedLightsHDR.hpp"
#include "csMixedTrace.hpp"
#include "csMixedTraceLights.hpp"
#include "csMixedResolve.hpp"
#include "csMixedResolveLights.hpp"
#include <iostream>
#include "sparse_sampling.hpp"
#include "pose.hpp"
#include "cull.hpp"
#include "atlas.hpp"
#include "rays.hpp"
#include "ser.hpp"
#ifdef VERA_BUILD_SER
#include "csSerDI.hpp"
#include "rgNight0.hpp"
#include "rgNight0HDR.hpp"
#include "rgNight1.hpp"
#include "rgNight1HDR.hpp"
#include "rgNight2.hpp"
#include "rgNight2HDR.hpp"
#include "rgNight3.hpp"
#include "rgNight3HDR.hpp"
#include "rgNight4.hpp"
#include "rgNight4HDR.hpp"
#include "rgNight5.hpp"
#include "rgNight5HDR.hpp"
#include "rgNight6.hpp"
#include "rgNight6HDR.hpp"
#include "rgNight7.hpp"
#include "rgNight7HDR.hpp"
#endif
#include "reconstruct.hpp"
#include "vsMain.hpp"
#include "vsShadow.hpp"
#include "vsAtlas.hpp"
#include "fsProbe.hpp"
#include "fsIndirect.hpp"
#include "fsMain.hpp"
#include "fsDepth.hpp"
#include "vsFull.hpp"
#include "vsVisibility.hpp"
#include "fsVisibility.hpp"
#include "fsVisibilityActors.hpp"
#include "fsSolidVisibility.hpp"
#include "vsCutoutVisibility.hpp"
#include "fsCutoutVisibility.hpp"
#include "vsTileVisibility.hpp"
#include "fsTileVisibility.hpp"
#if VERA_OPT_ALPHA
#include "fsFilteredVisibility.hpp"
#endif
#include "fsDeferred.hpp"
#include "fsDeferredActors.hpp"
#include "fsDeferredRT.hpp"
#include "fsDeferredRTActors.hpp"
#include "fsDayRTActors.hpp"
#include "fsDayRT.hpp"
#include "fsArrayRT.hpp"
#include "fsArrayAdaptive.hpp"
#include "fsCompactAdaptive.hpp"
#include "csFull.hpp"
#include "csFullHDR.hpp"
#include "csFullActors.hpp"
#include "csFullActorsHDR.hpp"
#include "csNight0Actors.hpp"
#include "csNight0ActorsHDR.hpp"
#include "csNight1Actors.hpp"
#include "csNight1ActorsHDR.hpp"
#include "csNight2Actors.hpp"
#include "csNight2ActorsHDR.hpp"
#include "csNightFast0Actors.hpp"
#include "csNightFast0ActorsHDR.hpp"
#include "csNightFast1Actors.hpp"
#include "csNightFast1ActorsHDR.hpp"
#include "csIndependentActors.hpp"
#include "csIndependentActorsHDR.hpp"
#include "csRestirActors.hpp"
#include "csRestirActorsHDR.hpp"
#include "csRestirFastActors.hpp"
#include "csRestirFastActorsHDR.hpp"
#include "light_grid.hpp"
#include "csNight0.hpp"
#include "csNight0HDR.hpp"
#include "csNight1.hpp"
#include "csNight1HDR.hpp"
#include "csNight2.hpp"
#include "csNight2HDR.hpp"
#include "csNightFast0.hpp"
#include "csNightFast0HDR.hpp"
#include "csNightFast1.hpp"
#include "csNightFast1HDR.hpp"
#if VERA_OPT_SHUFFLE
#include "csNightShuffle.hpp"
#include "csNightShuffleHDR.hpp"
#if VERA_AUTO_NIGHT
#include "csNightShuffleHit.hpp"
#include "csNightShuffleHitHDR.hpp"
#endif
#endif
#include "csIndependent.hpp"
#include "csIndependentHDR.hpp"
#include "csRestir.hpp"
#include "csRestirHDR.hpp"
#include "csRestirFast.hpp"
#include "csRestirFastHDR.hpp"
#include "hit_cache.hpp"
#include "geometry_cache.hpp"
#include "alpha_tiles.hpp"
#include "texture_array.hpp"
#include "fsGlass.hpp"
#include "fsGlassActors.hpp"
#include "fsShadow.hpp"
#include "fsShadowActors.hpp"
#include "fsDepthActors.hpp"
#include "fsProbeActors.hpp"
#include "fsMainActors.hpp"
#include "fsMainRT.hpp"
#include "fsMainRTActors.hpp"
#include "fsGlassRT.hpp"
#include "fsGlassRTActors.hpp"
#include "fsDeferredRTLit.hpp"
#include "fsDeferredRTActorsLit.hpp"
#include "fsDayRTLit.hpp"
#include "fsDayRTActorsLit.hpp"
#include "fsArrayRTLit.hpp"
#include "fsArrayAdaptiveLit.hpp"
#include "fsGlassRTLit.hpp"
#include "fsGlassRTActorsLit.hpp"
#include "reconstructCS.hpp"
#include "motionCS.hpp"
#include "denoiseCS.hpp"
#include "deformCS.hpp"
#include "motion.hpp"
#include "csSparseTrace.hpp"
#include "csSparseTraceActors.hpp"
#if VERA_AUTO_MESHLETS
#include "csSparseMeshletTrace.hpp"
#endif
#include "csSparseResolve.hpp"
#include "csSparseResolveActors.hpp"
#include "csSparseNightTrace.hpp"
#include "csSparseSunlitTrace.hpp"
#include "csSparseSunlitTraceActors.hpp"
#include "csSparseSunlitResolve.hpp"
#include "csSparseSunlitResolveActors.hpp"
#include "csSparseNightTraceActors.hpp"
#if VERA_AUTO_MESHLETS
#include "csSparseNightMeshletTrace.hpp"
#include "csSparseSunlitMeshletTrace.hpp"
#endif
#include "csSparseNightResolve.hpp"
#include "csSparseNightResolveActors.hpp"
#include "cullCS.hpp"
#include <vera/assets.hpp>
#include <atomic>
#include <glm/glm.hpp>
#include <glm/ext.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <future>
#include <bit>
#include <cstdlib>
#include <limits>
#include <thread>
#include <vector>
namespace vera {
namespace {
using glm::mat4;
using glm::vec3;
using glm::vec4;
constexpr VkImageLayout sample = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr VkImageLayout colorAttachment = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr VkImageLayout depthAttachment = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
bool useSparseVisibility([[maybe_unused]] const Context &ctx, [[maybe_unused]] bool sparseRT) {
#if VERA_AUTO_AMD_VISIBILITY
    return sparseRT && ctx.props.vendorID == 0x1002 &&
           ctx.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
#else
    return false;
#endif
}
bool sphereVisible(const mat4 &vp, const float center[3], float radius) {
    const auto rows = glm::transpose(vp);
    const vec4 planes[] = {rows[3] + rows[0], rows[3] - rows[0], rows[3] + rows[1],
                           rows[3] - rows[1], rows[2],           rows[3] - rows[2]};
    for (const auto &plane : planes) {
        const float d = plane.x * center[0] + plane.y * center[1] + plane.z * center[2] + plane.w;
        if (d < -radius * glm::length(glm::vec3(plane)))
            return false;
    }
    return true;
}
bool enabledByDefault(const char *name) {
    const char *value = std::getenv(name);
    return !value || std::strcmp(value, "0") != 0;
}
constexpr auto stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr VkExtent2D probeSize{128, 128};
constexpr VkExtent2D shadowSize{2048, 2048};
struct Camera {
    mat4 vp;
    vec4 eye;
    glm::uvec4 settings;
    vec4 rates, extras;
};
static_assert(sizeof(Camera) == 128);
struct Uniform {
    mat4 shadow;
    vec4 probe;
    mat4 inverseVP;
    vec4 indirect;
    mat4 previousJitteredVP, previousScreenToWorld;
    glm::uvec4 reuse;
    glm::uvec4 sparseExtents, sparseOffsets;
    glm::uvec4 motion; // x enables internal actor motion, yz hold projection depth coefficients
    vec4 motionJitter; // xy current jitter UV offset, zw previous frame offset
};
static_assert(offsetof(Uniform, previousJitteredVP) == 160 && offsetof(Uniform, sparseExtents) == 304 &&
              offsetof(Uniform, motion) == 336 && sizeof(Uniform) == 368);
struct Reservoirs {
    Buffer buffers[2];
    mat4 previousVP{1}, screenToWorld{1};
    bool valid = false;
    uint64_t bytes() const { return buffers[0].size * 2; }
};
#if VERA_OPT_PREFIX || VERA_OPT_DICT
constexpr uint32_t coverageBuffers = 1;
#else
constexpr uint32_t coverageBuffers = 0;
#endif
// Optional cache for primary cutouts. The table and image are immutable after
// upload. Drop the transfer buffer once the first submission completes.
struct CutoutCache {
    Buffer table;
    std::unique_ptr<TextureArray> layers;
    std::unique_ptr<Buffer> upload;
    uint64_t bytes() const { return table.size + layers->bytes + (upload ? upload->size : 0); }

    static std::unique_ptr<CutoutCache> create(Context &ctx, const assets::Scene &scene, uint64_t budget) {
        static_assert(AlphaTiles::side == TextureArray::side);
        const auto &limits = ctx.props.limits;
        if (limits.maxPerStageDescriptorStorageBuffers < 6 || limits.maxDescriptorSetStorageBuffers < 6)
            return {};
        auto data = AlphaTiles::build(scene, budget);
        const auto tableBytes = data.table.size() * sizeof(uint32_t);
        if (data.alpha.empty() || tableBytes > limits.maxStorageBufferRange)
            return {};
        const uint32_t count = uint32_t(data.alpha.size() / (AlphaTiles::side * AlphaTiles::side));
        auto cache = std::make_unique<CutoutCache>();
        cache->layers = TextureArray::alpha(ctx, count, budget - tableBytes - data.alpha.size());
        if (!cache->layers)
            return {};
        cache->table.init(ctx, tableBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, data.table.data());
        cache->upload = std::make_unique<Buffer>();
        cache->upload->init(ctx, data.alpha.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true,
                            data.alpha.data());
        return cache;
    }
};

struct Batch : LivePayload {
    struct Charge {
        std::shared_ptr<std::atomic<uint64_t>> account;
        uint64_t bytes{};
        ~Charge() {
            if (account)
                account->fetch_sub(bytes);
        }
    } liveCharge;
    std::shared_ptr<const assets::Scene> scene;
    AtlasClusters atlasData;
    Buffer vb, ib, materials, glassIB;
#if VERA_OPT_PREFIX || VERA_OPT_DICT
    Buffer coverage;
#endif
#if VERA_OPT_VERTEX
    std::unique_ptr<Buffer> visibilityVB;
#endif
    std::unique_ptr<Buffer> hitRecords;
    std::unique_ptr<Buffer> texture;
    std::unique_ptr<Rays> rays;
    std::unique_ptr<Culler> cull;
    std::unique_ptr<CutoutCache> cutouts;
    bool pending = true, simple = false, compactHits = false, meshletHits = false;
    // Uploaded index range whose materials never reject a sample. It is set
    // only when it is a prefix or a suffix, so the rest is one range too.
    uint32_t solidBegin = 0, solidEnd = 0;
    size_t bytes() const {
        size_t result = vb.size + glassIB.size + ib.size + materials.size + texture->size +
                        (cull ? cull->allocatedBytes() : 0) + (cutouts ? cutouts->bytes() : 0);
#if VERA_OPT_PREFIX || VERA_OPT_DICT
        result += coverage.size;
#endif
#if VERA_OPT_VERTEX
        result += visibilityVB ? visibilityVB->size : 0;
#endif
        return result;
    }
    Batch(Context &c, std::shared_ptr<const assets::Scene> src, bool rt, bool skipCulling, bool compact,
          bool primitiveBase, std::unique_ptr<Buffer> reuse, uint64_t maxTexture,
          std::unique_ptr<TextureArray> *cache, uint64_t cacheBudget, bool coherent, bool geometricNormals,
          VkExtent2D depthExtent, bool sparseRT, bool actors = false)
        : scene(std::move(src)), texture(std::move(reuse)) {
        auto &s = *scene;
        const bool empty = s.vertices.empty() && s.indices.empty() && s.materials.empty();
        require(empty || (!s.vertices.empty() && !s.indices.empty() && !s.materials.empty()), "empty asset");
        const auto requested = [](const char *name, bool fallback) {
            const char *value = std::getenv(name);
            return value ? std::strcmp(value, "0") != 0 : fallback;
        };
        // Solid geometry can skip the coverage shader in a draw list of its
        // own. That measured faster on the RTX 4080 and slower on the Raphael
        // iGPU, whose near-first order relies on one list for both classes.
        // VERA_SOLID_DRAWS=0 or 1 overrides the choice for comparisons.
        const bool integratedAMD =
            c.props.vendorID == 0x1002 && c.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        const bool separate = requested("VERA_SOLID_DRAWS", !integratedAMD);
        // Ray tracing needs solid triangles grouped ahead of cutouts. Raster-only
        // scenes keep their source order, where compact draws measured faster,
        // unless VERA_ORDER_RASTER=1 asks for the same grouping.
        const bool group = rt || requested("VERA_ORDER_RASTER", false);
        auto ordered = group ? Rays::partition(s) : std::vector<uint32_t>{};
        const auto &indices = ordered.empty() ? s.indices : ordered;
        auto solid = separate ? Rays::solidMaterials(s) : std::vector<uint8_t>{};
        if (std::ranges::none_of(solid, [](auto flag) { return flag != 0; }))
            solid.clear();
        if (std::getenv("VERA_TRACE_PROFILE"))
            std::fprintf(stderr, "Vera solid draws materials=%zu of %zu ordered=%d\n",
                         size_t(std::ranges::count_if(solid, [](auto flag) { return flag != 0; })),
                         s.materials.size(), int(!ordered.empty()));
        if (!solid.empty()) {
            const auto isSolid = [&](size_t i) { return solid[s.vertices[indices[i]].material] != 0; };
            size_t runs = 1;
            for (size_t i = 3; i < indices.size() && runs < 3; i += 3)
                runs += isSolid(i) != isSolid(i - 3);
            if (runs < 3) {
                size_t change = 3;
                while (change < indices.size() && isSolid(change) == isSolid(0))
                    change += 3;
                solidBegin = isSolid(0) ? 0u : uint32_t(change);
                solidEnd = isSolid(0) ? uint32_t(change) : uint32_t(indices.size());
            }
        }
        atlasData = AtlasClusters(s, indices);
        // Specialize only when all optional lobes and live programs are absent.
        simple = std::all_of(s.materials.begin(), s.materials.end(), [](const auto &m) {
            using M = assets::Material;
            auto v = m.values;
            return v[M::graph_block] <= 0 && v[M::transmission_weight] == 0 && v[M::coat_weight] == 0 &&
                   v[M::fuzz_weight] == 0 && v[M::thin_film_weight] == 0 && v[M::subsurface_weight] == 0;
        });
        auto fill = [&](Buffer &dst, auto &values, VkBufferUsageFlags flags) {
            size_t bytes = sizeof(values[0]) * values.size();
            if (!bytes) {
                uint32_t zero[4]{};
                dst.init(c, 16, flags | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, zero);
                return;
            }
            require(bytes <= c.props.limits.maxStorageBufferRange,
                    "scene batch exceeds supported storage buffer range");
            dst.init(c, bytes, flags | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, values.data());
        };
        VkBufferUsageFlags build =
            rt ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                     VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
               : 0;
        // CPU metadata always uses the source indices. The uploaded vertex
        // permutation is paired with an inverse index remap for every draw.
        std::vector<uint32_t> mapping;
        // Improve vertex fetch locality on Raphael without allocating a second vertex buffer.
        bool remap = sparseRT && isRaphael(c.props);
#if VERA_OPT_REMAP
        remap = true;
#endif
        // An actor-only scene has no static geometry. A zero-sized buffer is
        // invalid in Vulkan and crashes RADV, so fill() supplies a placeholder.
        if (remap && cache && coherent && simple && !empty) {
            mapping = firstUseMap(s.vertices.size(), indices);
            auto vbBytes = s.vertices.size() * sizeof(assets::Vertex);
            auto ibBytes = indices.size() * sizeof(uint32_t);
            require(std::max(vbBytes, ibBytes) <= c.props.limits.maxStorageBufferRange,
                    "remapped batch exceeds storage buffer range");
            vb.init(c, vbBytes,
                    build | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            ib.init(c, ibBytes,
                    build | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
            for (size_t i = 0; i < s.vertices.size(); ++i)
                static_cast<assets::Vertex *>(vb.mapped)[mapping[i]] = s.vertices[i];
            std::transform(indices.begin(), indices.end(), static_cast<uint32_t *>(ib.mapped),
                           [&](uint32_t id) { return mapping[id]; });
        } else {
            fill(vb, s.vertices, build | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
            fill(ib, indices, build | VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
        }
        fill(materials, s.materials, 0);
        std::vector<uint32_t> panes;
        for (size_t i = 0; i < s.indices.size(); i += 3) {
            auto &m = s.materials[s.vertices[s.indices[i]].material].values;
            if (m[13] > 0 && m[5] < 1)
                panes.insert(panes.end(), s.indices.begin() + i, s.indices.begin() + i + 3);
        }
        if (!panes.empty())
            glassIB.init(c, panes.size() * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true, panes.data());
        // A batch keeps its texture storage until its last timeline ticket completes.
        // Recycle at most one mapped allocation. Allocating and mapping hundreds of
        // MiB for every new snapshot otherwise stalls concurrent queue submissions.
        uint64_t required = std::max<uint64_t>(sizeof(uint32_t), s.texels.size() * sizeof(uint32_t));
        uint64_t limit = std::min<uint64_t>(maxTexture, c.props.limits.maxStorageBufferRange);
        require(required <= limit, "texture cache exceeds storage or residency limit");
        if (!texture || texture->size < required || texture->size > limit) {
            texture = std::make_unique<Buffer>();
            uint64_t capacity = std::min(std::bit_ceil(required), limit);
            texture->init(c, capacity, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        if (s.texels.empty())
            *static_cast<uint32_t *>(texture->mapped) = ~0u;
        else
            std::memcpy(texture->mapped, s.texels.data(), required);
        const bool sparseAMD = useSparseVisibility(c, sparseRT);
        if (rt && !empty) {
            auto profile = Rays::MeshletProfile::none;
            if (cache && simple && coherent) {
                if (c.nightProfile)
                    profile = Rays::MeshletProfile::night;
                else if (sparseAMD && enabledByDefault("VERA_SPARSE_MESHLETS"))
                    profile = Rays::MeshletProfile::sparse;
            }
            rays = std::make_unique<Rays>(c.physical, c.device, vb.buffer, uint32_t(s.vertices.size()),
                                          ib.buffer, uint32_t(indices.size()), &s, indices,
                                          c.opacityMicromap && cache && simple && coherent, profile, mapping);
        }
        const bool culling = !skipCulling && (c.enabled & VERA_CAP_MULTIDRAW) && !empty;
        const bool indirectCount = compact && (c.enabled & VERA_CAP_INDIRECT_COUNT);
        // Compact culling appends clusters in arbitrary order, which lets
        // overlapping cutouts pass the depth test many times over. The
        // near-first order built for AMD sparse RT also measured faster for
        // other compact draws on the Raphael iGPU and the RTX 4080, so every
        // compact scene with cutouts uses it. VERA_NEAR_FIRST=0 restores the
        // arbitrary order outside the sparse profile. The hierarchical depth
        // experiment needs the unordered command stream.
#if VERA_OPT_HIZ
        const bool nearFirst = requested("VERA_NEAR_FIRST", false);
#else
        const bool nearFirst = requested("VERA_NEAR_FIRST", true);
#endif
        const bool orderCutouts = culling && indirectCount && (sparseAMD || nearFirst) &&
                                  std::ranges::any_of(s.materials, [](const auto &mat) {
                                      return mat.values[assets::Material::alpha_cutoff] != 0;
                                  });
        auto makeCuller = [&](std::span<const assets::Material> materials) {
            return std::make_unique<Culler>(
                c.physical, c.device, spv::cullCS, s.vertices, indices, indirectCount, primitiveBase,
                cache && coherent && simple ? depthExtent : VkExtent2D{}, materials, solid);
        };
        if (culling && !orderCutouts)
            cull = makeCuller({});
        if (cache && simple)
            createCache(c, indices, *cache, cacheBudget, coherent, geometricNormals, actors);
        if (orderCutouts && compactHits) {
            // Sparse RT requires the hit cache and ray guide. Keep those if
            // the extra per-cluster scratch would exceed the residency cap.
            cull = makeCuller(s.materials);
            if (bytes() + hitRecords->size + (*cache)->bytes > cacheBudget) {
                cull.reset();
                cull = makeCuller({});
            }
        } else if (orderCutouts && nearFirst)
            cull = makeCuller(s.materials);
        if (std::getenv("VERA_TRACE_PROFILE"))
            std::fprintf(stderr, "Vera near-first draws requested=%d active=%d\n", int(nearFirst),
                         int(cull && cull->nearFirst()));
        if (sparseAMD && compactHits && enabledByDefault("VERA_SPARSE_ALPHA_TILES")) {
            const auto used = bytes() + hitRecords->size + (*cache)->bytes;
            if (used < cacheBudget) {
                try {
                    cutouts = CutoutCache::create(c, s, cacheBudget - used);
                } catch (const std::bad_alloc &) {
                    // Existing base-color gathers remain available.
                } catch (const std::runtime_error &e) {
                    std::fprintf(stderr, "Vera alpha tile fallback (%s)\n", e.what());
                }
            }
        }
#if VERA_OPT_VERTEX
        if (compactHits) {
            VkFormatProperties props{};
            vkGetPhysicalDeviceFormatProperties(c.physical, VK_FORMAT_R16G16_SFLOAT, &props);
            const auto size = s.vertices.size() * sizeof(VisibilityVertex);
            if ((props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
                bytes() + size + hitRecords->size + (*cache)->bytes <= cacheBudget) {
                try {
                    visibilityVB = std::make_unique<Buffer>();
                    visibilityVB->init(c, size, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
                    auto *dst = static_cast<VisibilityVertex *>(visibilityVB->mapped);
                    for (size_t i = 0; i < s.vertices.size(); ++i)
                        dst[mapping.empty() ? i : mapping[i]] = VisibilityVertex::encode(s.vertices[i]);
                } catch (const std::runtime_error &) {
                    visibilityVB.reset();
                }
            }
        }
#endif
    }
    void createCache(Context &c, std::span<const uint32_t> indices, std::unique_ptr<TextureArray> &cache,
                     uint64_t budget, bool coherent, bool geometricNormals, bool actors) {
        struct Record {
            float uv[3][2], normal[3][3];
            uint32_t material;
        };
        static_assert(sizeof(Record) == 64);
        const auto tags = coherent ? CompactHit::tags(*scene) : std::vector<uint32_t>{};
        const bool staticEmpty = scene->vertices.empty() && scene->indices.empty() && scene->materials.empty();
        const bool actorCompact = actors && coherent && tags.empty() && staticEmpty;
        const uint64_t size =
            actorCompact ? 16 : indices.size() / 3 * (tags.empty() ? sizeof(Record) : sizeof(CompactHit));
        if (c.props.limits.maxPerStageDescriptorStorageBuffers < 5 + coverageBuffers ||
            c.props.limits.maxDescriptorSetStorageBuffers < 5 + coverageBuffers ||
            bytes() + size + 16 * coverageBuffers >= budget || size > c.props.limits.maxStorageBufferRange)
            return;
        cache = actorCompact ? TextureArray::dummy(c)
                             : TextureArray::create(c, *scene, budget - bytes() - size - 16 * coverageBuffers);
        if (!cache)
            return;
        // Each secondary hit can fetch one contiguous record instead of the
        // index triplet and three scattered vertices. Preserve full float UVs.
        try {
            hitRecords = std::make_unique<Buffer>();
            hitRecords->init(c, std::max<uint64_t>(size, 16), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        } catch (const std::runtime_error &) {
            // The packed mesh and texture buffers are always sufficient.
            hitRecords.reset();
            cache.reset();
            return;
        }
        if (actorCompact) {
            compactHits = true;
            std::memset(hitRecords->mapped, 0, 16);
            return;
        }
        if (!tags.empty()) {
            compactHits = true;
#if VERA_OPT_CLASLOCAL || VERA_OPT_HITORDER
            // Put secondary attributes directly in meshlet order. The rasterizer keeps
            // the source IB and primitive IDs, including its original draw order.
            auto order = rays->takeClusterOrder();
            meshletHits = !order.empty();
            require(!meshletHits || order.size() * 3 == indices.size(), "incomplete cluster hit order");
#if VERA_OPT_PREFIX || VERA_OPT_DICT
            // Coverage experiments also consume the remapped triangles.
            std::vector<uint32_t> reordered;
            if (meshletHits) {
                reordered.resize(indices.size());
                for (size_t i = 0; i < order.size(); ++i)
                    std::copy_n(indices.data() + 3ull * order[i], 3, reordered.data() + i * 3);
                indices = reordered;
                order.clear();
            }
#endif
#else
            std::span<const uint32_t> order;
#endif
            CompactHit::fill(static_cast<CompactHit *>(hitRecords->mapped), *scene, indices, tags,
                             geometricNormals, order);
#if VERA_OPT_PREFIX || VERA_OPT_DICT
#if VERA_OPT_DICT
            constexpr bool dictionary = true;
#else
            constexpr bool dictionary = false;
#endif
            const auto available = std::min<uint64_t>(c.props.limits.maxStorageBufferRange,
                                                      budget - bytes() - size - cache->bytes);
            auto table = CoverageCache::build(*scene, indices, tags, dictionary, available);
            if (table.empty())
                table.resize(4, 0); // select the original hit records
            coverage.init(c, table.size() * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, table.data());
#endif
            return;
        }
        auto *dst = static_cast<Record *>(hitRecords->mapped);
        for (size_t i = 0; i < indices.size(); i += 3) {
            Record value{};
            for (unsigned j = 0; j < 3; ++j) {
                const auto &v = scene->vertices[indices[i + j]];
                std::memcpy(value.uv[j], v.uv, sizeof(v.uv));
                std::memcpy(value.normal[j], v.normal, sizeof(v.normal));
                value.material = v.material;
            }
            *dst++ = value;
        }
    }
};
void copyAttachment(VkCommandBuffer cmd, Image &src, Image &dst, VkImageLayout attachment) {
    src.barrier(cmd, attachment, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    dst.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy cp{};
    cp.srcSubresource = cp.dstSubresource = {src.aspect(), 0, 0, 1};
    cp.extent = {src.extent.width, src.extent.height, 1};
    vkCmdCopyImage(cmd, src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.image,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    src.barrier(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, attachment);
    dst.barrier(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, sample);
}
void loadPass(VkCommandBuffer c, Image &color, Image &depth) {
    VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    a.imageView = color.view;
    a.imageLayout = colorAttachment;
    a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    auto z = a;
    z.imageView = depth.view;
    z.imageLayout = depthAttachment;
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.layerCount = 1;
    ri.renderArea.extent = color.extent;
    ri.pColorAttachments = &a;
    ri.colorAttachmentCount = 1;
    ri.pDepthAttachment = &z;
    vkCmdBeginRendering(c, &ri);
}
struct Cube {
    Handle<VkDeviceMemory, vkFreeMemory> memory;
    Handle<VkImage, vkDestroyImage> image;
    Handle<VkImageView, vkDestroyImageView> view;
    Image face, depth;
    vec3 center{};
    void init(Context &c) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = colorFormat;
        ci.extent = {probeSize.width, probeSize.height, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = 6;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VK(vkCreateImage(c.device, &ci, nullptr, image.put(c.device)));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(c.device, image, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex = c.type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK(vkAllocateMemory(c.device, &ai, nullptr, memory.put(c.device)));
        VK(vkBindImageMemory(c.device, image, memory, 0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        vi.format = colorFormat;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6};
        VK(vkCreateImageView(c.device, &vi, nullptr, view.put(c.device)));
        face.init(c, probeSize, colorFormat,
                  VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        depth.init(c, probeSize, depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    }
    void move(VkCommandBuffer c, VkImageLayout a, VkImageLayout b) {
        VkImageMemoryBarrier2 bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        bar.image = image;
        bar.srcStageMask = bar.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        bar.srcAccessMask = bar.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
        bar.oldLayout = a;
        bar.newLayout = b;
        bar.srcQueueFamilyIndex = bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 6};
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &bar;
        vkCmdPipelineBarrier2(c, &dep);
    }
};
} // namespace
struct World::Impl {
    struct ActorRange {
        uint32_t vertexBase{}, vertexCount{}, indexOffset{}, indexCount{};
        uint32_t glassOffset{}, glassCount{}, triangleBase{};
        uint32_t jointBase{}, targetBase{};
        float center[3]{}, radius{};
    };
    struct ActorVertexInput {
        float position[3], normal[3], uv[2];
        uint32_t material{};
        uint32_t joints[4]{};
        float weights[4]{};
        uint32_t morphStart{}, morphCount{}, jointBase{}, targetBase{};
    };
    struct ActorMorphEntry {
        uint32_t target{};
        float position[3]{}, normal[3]{};
    };
    static_assert(sizeof(ActorVertexInput) == 84);
    static_assert(sizeof(ActorMorphEntry) == 28);
    Context &ctx;
    VeraConfig config;
    VkExtent2D input;
    SetLayout ds;
    Layout layout;
    Pool pool;
    VkDescriptorSet sets[VERA_IN_FLIGHT]{};
    Buffer globals[VERA_IN_FLIGHT];
    Pipeline opaque, fullDay, glass, shadow, probe, pre, visibilityPipe, motionVisibilityPipe;
    // Same passes for geometry that needs no coverage test. Without a discard
    // the driver can resolve and write depth before any fragment work.
    Pipeline shadowSolid, preSolid, visibilitySolid;
    Handle<VkSampler, vkDestroySampler> linear, nearest;
    Image opaqueColor, opaqueDepth, sunMap, visibility, incident, motionImage;
    Layout computeLayout, rayLayout;
    SerPipeline raygen;
    Buffer resolvedDI;
    SparseSampling sampling;
    Pipeline coherentPass, freshPass, denoisePass, sparseResolve;
    // Sparse point lights in daylight: the same passes with a traced sun.
    Pipeline sunlitTrace, sunlitResolve;
    Image rayGuide;
    std::unique_ptr<VoxelWorldGPU> voxelWorld;
    Image voxelSurface, voxelPrepass;
    Pipeline voxelPrimaryPipe, voxelPrepassPipe;
    Pipeline mixedOpaque, mixedTrace, mixedResolve;
    VkDescriptorSet spareVoxelSets[VERA_IN_FLIGHT]{};
    std::weak_ptr<Batch> previousMesh;
    bool previousAlone = false;
    Buffer voxelDummyVB, voxelDummyIB, voxelDummyTexels, voxelDummyLightPages;
    bool voxelDummyReady = false;
    bool voxelPrepassEnabled = true;
    bool voxelHorizonEnabled = true;
    bool voxelLodFadeEnabled = true;
    bool voxelGeneratorDirty = false;
    bool guideReady = false;
    bool reuseDirect = false;
    uint32_t rtQuality[4] = {VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM};
    uint32_t packControls(uint32_t effects) const noexcept {
        uint32_t packed = (effects & 15u) | 0x1000u;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t q = (effects & (1u << i)) ? std::min<uint32_t>(rtQuality[i], VERA_RT_HIGH) : 0u;
            packed |= (q << (4u + i * 2u));
        }
        return packed;
    }
    std::unique_ptr<Reservoirs> reservoirs, directHistory;
    std::shared_ptr<Buffer> lightGrid, lightSlots[VERA_IN_FLIGHT];
    bool lightsChanged = false;
    // Environment of a point-light renderer. Mesh scenes start at night, as
    // before; voxel worlds have always been daylit.
    bool daylight = false;
    bool voxelLit = false;
    glm::dvec3 lightAnchor{0.0};
    vec4 lightExtras() const {
        return daylight ? vec4(1.8f, -2.f, 1.65f, 1.f) : vec4(1.8f, -1.f, .043f, .065f);
    }
    uint32_t extraBuffers = 0;
    uint64_t extraBytes = 0, guideBytes = 0;
#if VERA_OPT_MATERIALS
    Buffer secondaryMaterials;
#endif
#if VERA_OPT_COUNTERS
    // Each slot is inspected only after its timeline signal. Untimed builds
    // have no atomics, callback or readback in the rendering loop.
    Buffer rayTotals[VERA_IN_FLIGHT];
    uint32_t counted[VERA_IN_FLIGHT]{};
    void reportCounts(uint32_t slot) {
        if (!counted[slot])
            return;
        auto *data = static_cast<uint32_t *>(rayTotals[slot].mapped);
        std::fprintf(stderr, "vera-rays,%u", counted[slot] - 1);
        for (unsigned i = 0; i < 15; ++i)
            std::fprintf(stderr, ",%u", data[i]);
        std::fprintf(stderr, "\n");
        counted[slot] = 0;
    }
#endif
    uint64_t sceneBytes() const {
        return coarse->bytes() + (texArray ? texArray->bytes : 0) +
               (coarse->hitRecords ? coarse->hitRecords->size : 0) +
               (reservoirs ? reservoirs->bytes() : 0) + (directHistory ? directHistory->bytes() : 0) +
               resolvedDI.size + raygen.sbt.size + extraBytes + guideBytes;
    }
    uint64_t gridBytes() const {
        uint64_t bytes = lightGrid ? lightGrid->size : 0;
        for (unsigned i = 0; i < VERA_IN_FLIGHT; ++i) {
            auto &slot = lightSlots[i];
            if (slot && slot != lightGrid && std::find(lightSlots, lightSlots + i, slot) == lightSlots + i)
                bytes += slot->size;
        }
        return bytes;
    }
    void setLights(std::span<const VeraPointLight> lights) {
        if (voxelWorld) {
            require(voxelLit, "point lights on a voxel world need VERA_POINT_LIGHTS with ray tracing");
            // Voxel worlds shade relative to the camera. Anchor the grid at
            // its lamps so they stay precise far from the world origin.
            glm::dvec3 anchor(0.0);
            if (!lights.empty()) {
                anchor = glm::dvec3(std::numeric_limits<double>::max());
                for (const auto &l : lights)
                    anchor = glm::min(anchor, glm::dvec3(l.position[0], l.position[1], l.position[2]));
                anchor = glm::floor(anchor);
                require(std::isfinite(anchor.x + anchor.y + anchor.z), "invalid point light position or intensity");
            }
            const auto limit = std::min<uint64_t>(ctx.props.limits.maxStorageBufferRange, 64ull << 20);
            auto data = LightGrid::build(lights, limit, LightGrid::packAliases, anchor);
            auto next = std::make_shared<Buffer>();
            next->init(ctx, data.size() * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, data.data());
            lightGrid = std::move(next);
            lightAnchor = anchor;
            lightsChanged = true;
            return;
        }
        auto used = sceneBytes() + gridBytes();
        require(used < budget.vram, "light grid exceeds scene budget");
        auto data = LightGrid::build(
            lights, std::min<uint64_t>(ctx.props.limits.maxStorageBufferRange, budget.vram - used));
        auto next = std::make_shared<Buffer>();
        next->init(ctx, data.size() * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true, data.data());
        lightGrid = std::move(next);
        lightsChanged = true;
    }
    Pipeline indirectPass;
    bool incidentReady = false, probeDirty = true;
    Cube cube;
    std::unique_ptr<TextureArray> texArray;
    std::unique_ptr<Atlas> atlas;
    std::unique_ptr<Reconstruct> filter;
    std::unique_ptr<MotionVectors> motionVectors;
    bool motionReady = false;
    bool actorMotionReset = false;
    assets::Budgets budget;
    std::unique_ptr<assets::Stream> stream;
    std::shared_ptr<const assets::Actors> actorSet;
    std::unique_ptr<ActorRays> actorRays;
    std::vector<ActorRange> actorRanges;
    struct ActorHostPose {
        int clip = -1; // -1 selects the rest pose
        float start = 0;
        uint32_t loop = 0;
        float firstKey = 0, lastKey = 0; // key span of the selected clip
        bool hostJoints = false, hostWeights = false;
        bool visible = true, transformed = false;
        assets::Mat4 root{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; // row-major
        std::vector<assets::Mat4> joints;
        std::vector<float> weights;
        // Reused clip evaluation output and working storage, so steady-state
        // pose updates do not allocate.
        assets::Pose pose;
        assets::PoseScratch scratch;
    };
    std::vector<ActorHostPose> actorHost;
    std::vector<uint8_t> actorVisible; // per actor, mirrors ActorHostPose::visible for ray instances
    bool actorResetPending = false;
    uint32_t actorMaterialCount = 0;
    Buffer actorInput, actorMorph, actorIndices, actorMaterials, actorTexels, actorGlassIB;
    // Deformed vertices form a ring one longer than the frames in flight.
    // Frame k writes ring entry k and its motion pass reads entry k-1. Entry k
    // was last read (as "previous") by frame k-3, which the renderer has
    // already waited for before recording frame k, so a deform write never
    // races an older frame's motion read. The k-1 write is ordered before the
    // k read by the deform barrier, whose first scope covers earlier
    // submissions on the queue.
    static constexpr uint32_t actorOutputCount = VERA_IN_FLIGHT + 1;
    Buffer actorPose[VERA_IN_FLIGHT], actorOutput[actorOutputCount];
    uint64_t actorFrame = 0;
    uint32_t actorCurrent = 0, actorPrevious = 0;
    bool actorHasPrevious = false;
    Pipeline deformPass;
    Layout deformLayout;
    uint32_t actorVertices = 0, actorJoints = 0, actorWeights = 0, actorGlassIndices = 0;
    uint64_t actorGpuBytes = 0;
    bool hasActors() const { return actorSet && !actorSet->list.empty(); }
    using Ptr = std::shared_ptr<Batch>;
    Ptr coarse, active, slots[VERA_IN_FLIGHT];
    Ptr liveBatch;
    bool liveAlone = false;
    bool rawSparse() const {
        return (config.flags & VERA_LIVE_ASSETS) && (config.flags & VERA_SPARSE_RT);
    }
    bool computeLighting() const { return coarse->compactHits || rawSparse(); }
    std::future<Ptr> loading;
    std::future<void> retirement;
    std::unique_ptr<Buffer> spare;
    uint32_t failures = 0;
    uint64_t failedRevision = ~uint64_t{};
    void retire(Ptr &old) {
        if (old && old != coarse && old != active && old.use_count() == 1) {
            if (!spare && !old->liveCharge.account)
                spare = std::move(old->texture);
            retirement =
                std::async(std::launch::async, [batch = std::move(old)]() mutable { batch.reset(); });
        }
        old.reset();
    }
    mat4 previous{1}, shadowVP{1};
    glm::dmat4 previous64{1.0};
    vec3 lastPos{}, lightCenter{};
    glm::dvec3 lastPos64{0.0};
    uint32_t frame = 0, lastMask = 0, lastOverload = 0;
    uint64_t revision = 0;
    float lastTime = 0;
    vec4 current{1};
    bool rt, discardPending = false;
    std::shared_ptr<std::atomic<uint64_t>> liveBytes = std::make_shared<std::atomic<uint64_t>>(0);
    uint64_t baseBytes = 0;
    LiveAssets live; // Join all builders before releasing scene resources.
    Impl(Context &c, const VeraConfig &cfg, VkExtent2D in, VkExtent2D out)
        : ctx(c), config(cfg), input(in), sampling(in, cfg.flags),
          rt(cfg.flags & VERA_ENABLE_RT) {
        if (cfg.ram_bytes)
            budget.ram = cfg.ram_bytes;
        if (cfg.vram_bytes)
            budget.vram = cfg.vram_bytes;
        budget.max_buffer_bytes = c.props.limits.maxStorageBufferRange;
        budget.resident = cfg.flags & VERA_RESIDENT;
        // Reserve the guide before choosing how much scratch to spend on visibility.
        // All HDR variants need a valid descriptor, even when the shader skips writes.
        auto guideExtent = (cfg.flags & VERA_DENOISE_RT) ? input : VkExtent2D{1, 1};
        if (cfg.flags & VERA_SPARSE_RT) {
            const auto sparseExtent = sampling.densest().extent;
            // Alternate image halves so no trace reads its own dispatch.
            // Night appends a lamp reservoir and a lamp irradiance history
            // below each half's surface record.
            const uint32_t records = (cfg.flags & VERA_POINT_LIGHTS) ? 6 : 2;
            guideExtent = {sparseExtent.width, records * sparseExtent.height};
        }
        if (cfg.flags & (VERA_DENOISE_RT | VERA_SPARSE_RT))
            guideBytes = uint64_t(guideExtent.width) * guideExtent.height * 16;
        if (isVoxelScene(cfg.scene)) {
            initVoxels(out, guideExtent);
            return;
        }
        stream = std::make_unique<assets::Stream>(cfg.scene, budget);
        actorSet = stream->actors();
        if (hasActors()) {
            require(!(cfg.flags & VERA_RAYGEN), "skinned actors do not support ray generation modes yet");
            setupActors();
        }
        coarse = active =
            batch(stream->coarse(), {}, std::max<uint64_t>(4, stream->coarse()->texels.size() * 4));
        if (hasActors() && rt) {
            std::vector<ActorRays::Part> parts;
            parts.reserve(actorRanges.size());
            for (const auto &range : actorRanges)
                parts.push_back({range.indexOffset, range.indexCount, range.triangleBase});
            actorRays = std::make_unique<ActorRays>(ctx.physical, ctx.device, actorIndices.buffer,
                                                    actorOutput[0].buffer, actorVertices, parts,
                                                    VERA_IN_FLIGHT);
        }
#if VERA_CLUSTER_AUDIT
        require(!(cfg.flags & (VERA_DENOISE_RT | VERA_SPARSE_RT)),
                "ray filtering is incompatible with cluster ID diagnostics");
#endif
        if (cfg.flags & VERA_SPARSE_RT)
            require(computeLighting(), "sparse RT requires a scene compatible with compact ray hits");
        // Report the lighting mode before the filter that depends on it.
        // Scenes without compact ray hits shade point lights in the fragment
        // path: one lamp per pixel with a shadow ray, no resampling variants.
        if ((cfg.flags & VERA_POINT_LIGHTS) &&
            (cfg.flags & (VERA_RESTIR_FAST | VERA_RESTIR_DI | VERA_DI_REFERENCE | raygenFlags)))
            require(coarse->compactHits,
                    "point-light DI and GI variants need compact ray hits: a scene without transmission, "
                    "coat, fuzz, thin film, subsurface or material graphs that fits the VRAM budget");
        if (cfg.flags & VERA_DENOISE_RT)
            require(coarse->compactHits, "ray denoising needs the coherent full-rate RT path");
        if (computeLighting() && cfg.temporal) {
            if (guideBytes)
                require(sceneBytes() <= budget.vram, "ray guide exceeds the scene budget");
            rayGuide.init(c, guideExtent, VK_FORMAT_R32G32B32A32_UINT, VK_IMAGE_USAGE_STORAGE_BIT);
        }
        if (coarse->compactHits && (cfg.flags & (VERA_RESTIR_GI | VERA_RESTIR_FAST)))
            setupReservoirs();
        if (cfg.flags & VERA_POINT_LIGHTS) {
            require(!(cfg.flags & VERA_RESTIR_FAST) || reservoirs, "insufficient space for night GI history");
            const auto &limits = c.props.limits;
            const bool di = cfg.flags & VERA_RESTIR_DI;
            const bool split = cfg.flags & raygenFlags;
#if VERA_OPT_MATERIALS
            ++extraBuffers;
            std::vector<std::array<float, 8>> coefficients;
            for (const auto &material : coarse->scene->materials) {
                const auto &m = material.values;
                coefficients.push_back({m[1] * m[0], m[2] * m[0], m[3] * m[0], m[5], m[50] * m[49],
                                        m[51] * m[49], m[52] * m[49], 0.f});
            }
            extraBytes += coefficients.size() * sizeof(coefficients.front());
            require(extraBytes <= limits.maxStorageBufferRange && sceneBytes() <= budget.vram,
                    "secondary materials exceed the scene budget");
            secondaryMaterials.init(ctx, extraBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true,
                                    coefficients.data());
#endif
#if VERA_OPT_COUNTERS
            ++extraBuffers;
            extraBytes += sizeof(uint32_t) * 16 * VERA_IN_FLIGHT;
            require(sceneBytes() <= budget.vram, "instrumentation exceeds the scene budget");
            for (auto &b : rayTotals)
                b.init(ctx, 16 * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
#endif
#if VERA_OPT_CLAS && (!VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT)
            ++extraBuffers;
#endif
            const uint32_t count =
                6 + extraBuffers + coverageBuffers + (reservoirs ? 2 : 0) + (di ? 2 : 0) + split;
            require(limits.maxPerStageDescriptorStorageBuffers >= count &&
                        limits.maxDescriptorSetStorageBuffers >= count,
                    "insufficient night lighting descriptors");
            reuseDirect = di;
            if (di) {
                const uint64_t size = uint64_t(input.width) * input.height * 16;
                // DI history keys are 16 bits. Actor keys are 0x8000 | id, so
                // with actors both static and actor IDs must fit in 15 bits.
                const uint64_t staticLimit = hasActors() ? 32768 : 65536;
                require(!hasActors() || actorMaterialCount <= 32768,
                        "ReSTIR DI history supports at most 32768 actor materials");
                require(coarse->scene->materials.size() <= staticLimit && size <= limits.maxStorageBufferRange &&
                            sceneBytes() + 2 * size <= budget.vram,
                        "DI history exceeds material or storage limits");
                directHistory = std::make_unique<Reservoirs>();
                for (auto &b : directHistory->buffers)
                    b.init(c, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
            }
            if (split) {
                const uint64_t size = uint64_t(input.width) * input.height * (config.temporal ? 16 : 12);
                require(size <= limits.maxStorageBufferRange && sceneBytes() + size < budget.vram,
                        "raygen direct lighting exceeds storage limits");
                resolvedDI.init(c, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
            }
            setLights({});
        }
        const bool sparse = (cfg.flags & VERA_DAYLIGHT) && (cfg.flags & (VERA_DEFERRED | VERA_PREPASS));
        const VkExtent2D fieldSize =
            sparse ? VkExtent2D{(in.width + 3) / 4, (in.height + 3) / 4} : VkExtent2D{1, 1};
        incident.init(c, fieldSize, VK_FORMAT_R32G32_UINT,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        setupLayouts();
        setupPipelines();
        if (sparse)
            graphics(ctx, indirectPass, layout, incident.format, {spv::vsFull, "vsFull"},
                     {spv::fsIndirect, "fsIndirect"}, false, nullptr, false, true, true);
        for (auto &b : globals)
            b.init(c, sizeof(Uniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        auto usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        opaqueColor.init(c, in, cfg.temporal ? hdrFormat : colorFormat, usage);
        opaqueDepth.init(c, in, depthFormat, usage);
        if ((cfg.flags & VERA_DEFERRED) || (cfg.temporal && hasActors()))
            visibility.init(c, in, VK_FORMAT_R32_UINT,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        sunMap.init(c, shadowSize, depthFormat,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        cube.init(c);
        VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        ci.addressModeU = ci.addressModeV = ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK(vkCreateSampler(c.device, &ci, nullptr, nearest.put(c.device)));
        ci.minFilter = ci.magFilter = VK_FILTER_LINEAR;
        VK(vkCreateSampler(c.device, &ci, nullptr, linear.put(c.device)));
        atlas = std::make_unique<Atlas>(ctx, layout);
        if (cfg.temporal) {
            filter = std::make_unique<Reconstruct>(c.physical, c.device, in, out, spv::reconstructCS);
            if (hasActors()) {
                const char *reset = std::getenv("VERA_ACTOR_MOTION_RESET");
                actorMotionReset = reset && std::strcmp(reset, "0") != 0;
                motionImage.init(c, in, VK_FORMAT_R32G32B32A32_SFLOAT,
                                 VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
                motionVectors = std::make_unique<MotionVectors>(c, in, spv::motionCS);
            }
        } else if (hasActors()) {
            // Keep the actor motion binding valid when temporal reconstruction is off.
            motionImage.init(c, {1, 1}, VK_FORMAT_R32G32B32A32_SFLOAT,
                             VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
    }
    ~Impl() {
#if VERA_OPT_COUNTERS
        for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i)
            reportCounts(i);
#endif
        if (loading.valid())
            loading.wait();
    }
    Ptr batch(std::shared_ptr<const assets::Scene> s, std::unique_ptr<Buffer> storage, uint64_t limit) {
        const bool sparseRT = config.flags & VERA_SPARSE_RT;
        const auto reserved = useSparseVisibility(ctx, sparseRT) ? std::min(budget.vram, guideBytes) : 0;
        return std::make_shared<Batch>(
            ctx, std::move(s), rt, config.flags & VERA_NO_CULL, config.flags & VERA_COMPACT,
            config.flags & VERA_DEFERRED, std::move(storage), limit,
            rt && budget.resident && !(config.flags & VERA_LIVE_ASSETS) && (config.flags & VERA_DEFERRED) &&
                    ((config.flags & VERA_DAYLIGHT) || hasActors())
                ? &texArray
                : nullptr,
            budget.vram - reserved, wantsCoherentRT(ctx, config),
            config.flags & (VERA_RESTIR_GI | VERA_RESTIR_FAST | VERA_POINT_LIGHTS), input, sparseRT,
            hasActors());
    }
    void setupReservoirs() {
        // One 32-byte PackedGI record per pixel or 2x2 quad in each of two histories.
        const auto &limits = ctx.props.limits;
        const uint64_t side = (config.flags & VERA_RESTIR_FAST) ? 2u : 1u;
        const uint64_t size = ((input.width + side - 1) / side) * ((input.height + side - 1) / side) * 32;
        const uint64_t resident = sceneBytes();
        // The upper 12 metadata bits identify the primary material. With
        // actors, keys are 0x800 | actor ID, so both sets must fit in 11 bits.
        if (hasActors())
            require(coarse->scene->materials.size() <= 2048 && actorMaterialCount <= 2048,
                    "ReSTIR GI history supports at most 2048 static and 2048 actor materials with actors");
        if (coarse->scene->materials.size() > 4096 || resident + 2 * size > budget.vram ||
            size > limits.maxStorageBufferRange ||
            limits.maxPerStageDescriptorStorageBuffers < 7 + coverageBuffers ||
            limits.maxDescriptorSetStorageBuffers < 7 + coverageBuffers)
            return;
        auto pair = std::make_unique<Reservoirs>();
        try {
            for (auto &buffer : pair->buffers)
                buffer.init(ctx, size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
        } catch (const std::runtime_error &) {
            // A device without space for both histories still has the shared-ray kernel.
            return;
        }
        reservoirs = std::move(pair);
    }
    void setupLayouts() {
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (uint32_t i = 0; i < 12; i++) {
            if (i == 3 && !rt)
                continue;
            auto t = i == 3                ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                     : i < 5               ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                     : (i == 6 || i == 11) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                                           : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings.push_back({i, t, 1, stages});
        }
        if (config.flags & VERA_DEFERRED)
            bindings.push_back({12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT});
        for (auto i : {13u, 14u})
            bindings.push_back({i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT});
        if (texArray)
            bindings.push_back(
                {15, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT});
        if (texArray)
            bindings.push_back({16, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT});
        if (computeLighting()) {
            if (coverageBuffers)
                bindings.push_back({26, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT});
            // The compute pipeline uses this same set after visibility.
            for (auto &binding : bindings)
                binding.stageFlags |= VK_SHADER_STAGE_COMPUTE_BIT;
            bindings.push_back({17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT});
            if (rayGuide.view.h)
                bindings.push_back({28, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT});
            if (reservoirs)
                for (auto i : {18u, 19u})
                    bindings.push_back(
                        {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT});
        }
        if (coarse->cutouts) {
            bindings.push_back({29, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, stages});
            bindings.push_back(
                {30, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT});
        }
        if (lightGrid)
            bindings.push_back({20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                computeLighting() ? VK_SHADER_STAGE_COMPUTE_BIT
                                                    : VK_SHADER_STAGE_FRAGMENT_BIT});
        if (directHistory)
            for (auto i : {21u, 22u})
                bindings.push_back({i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT});
#if VERA_OPT_MATERIALS
        if (lightGrid)
            bindings.push_back({24, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT});
#endif
#if VERA_OPT_COUNTERS
        if (lightGrid)
            bindings.push_back({25, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT});
#endif
#if VERA_OPT_CLAS && (!VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT)
        bindings.push_back({27, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT});
#endif
        if (resolvedDI.size) {
            bindings.push_back({23, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT});
            for (auto &binding : bindings)
                binding.stageFlags |= VK_SHADER_STAGE_RAYGEN_BIT_KHR;
        }
        if (hasActors()) {
            for (uint32_t i = 31; i <= 37; ++i)
                bindings.push_back({i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
                                    VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT});
            bindings.push_back(
                {38, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT});
            const auto &limits = ctx.props.limits;
            uint32_t perStage[3]{}, total = 0;
            for (const auto &binding : bindings) {
                if (binding.descriptorType != VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                    continue;
                ++total;
                if (binding.stageFlags & VK_SHADER_STAGE_VERTEX_BIT)
                    ++perStage[0];
                if (binding.stageFlags & VK_SHADER_STAGE_FRAGMENT_BIT)
                    ++perStage[1];
                if (binding.stageFlags & VK_SHADER_STAGE_COMPUTE_BIT)
                    ++perStage[2];
            }
            require(limits.maxPerStageDescriptorStorageBuffers >=
                            std::max({perStage[0], perStage[1], perStage[2]}) &&
                        limits.maxDescriptorSetStorageBuffers >= total,
                    "insufficient storage descriptors for skinned actors");
        }
        VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                             uint32_t(bindings.size()), bindings.data()};
        VK(vkCreateDescriptorSetLayout(ctx.device, &info, nullptr, ds.put(ctx.device)));
        VkPushConstantRange range{stages, 0, 128};
        VkPipelineLayoutCreateInfo li{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &ds.h, 1, &range};
        VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, layout.put(ctx.device)));
        if (computeLighting()) {
            range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, computeLayout.put(ctx.device)));
        }
        if (resolvedDI.size) {
            range.stageFlags = VK_SHADER_STAGE_RAYGEN_BIT_KHR;
            VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, rayLayout.put(ctx.device)));
        }
        VkDescriptorPoolSize sizes[] = {
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
             (5u + extraBuffers + coverageBuffers + (coarse->cutouts ? 1u : 0u) + (reservoirs ? 2u : 0u) +
              (lightGrid ? 1u : 0u) + (directHistory ? 2u : 0u) + (resolvedDI.size ? 1u : 0u) +
              (hasActors() ? 7u : 0u)) *
                 VERA_IN_FLIGHT},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 6},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, (coarse->cutouts ? 7u : 6u) * VERA_IN_FLIGHT},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, (hasActors() ? 4u : 3u) * VERA_IN_FLIGHT},
            {VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 3},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VERA_IN_FLIGHT * (rayGuide.view.h ? 2u : 1u)}};
        VkDescriptorPoolCreateInfo pi{
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, VERA_IN_FLIGHT,
            computeLighting() ? 6u : rt ? 5u : 4u,       sizes};
        VK(vkCreateDescriptorPool(ctx.device, &pi, nullptr, pool.put(ctx.device)));
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1,
                                       &ds.h};
        for (auto &set : sets)
            VK(vkAllocateDescriptorSets(ctx.device, &ai, &set));
    }
    void setupCoherent() {
        if (config.flags & VERA_SPARSE_RT) {
            const bool night = bool(lightGrid);
            using Blob = std::span<const uint32_t>;
            if (rawSparse()) {
                const auto trace = hasActors()
                    ? (night ? Blob(spv::csLiveTraceActorsLights) : Blob(spv::csLiveTraceActors))
                    : (night ? Blob(spv::csLiveTraceLights) : Blob(spv::csLiveTracePlain));
                const auto resolve = hasActors()
                    ? (night ? Blob(spv::csLiveResolveActorsLights) : Blob(spv::csLiveResolveActors))
                    : (night ? Blob(spv::csLiveResolveLights) : Blob(spv::csLiveResolvePlain));
                createCompute(coherentPass, trace);
                createCompute(sparseResolve, resolve);
                return;
            }
            if (hasActors()) {
                Blob trace = night ? Blob(spv::csSparseNightTraceActors) : Blob(spv::csSparseTraceActors);
                createCompute(coherentPass, trace);
                createCompute(sparseResolve,
                              night ? Blob(spv::csSparseNightResolveActors) : Blob(spv::csSparseResolveActors));
                if (night) {
                    createCompute(sunlitTrace, spv::csSparseSunlitTraceActors);
                    createCompute(sunlitResolve, spv::csSparseSunlitResolveActors);
                }
                return;
            }
            Blob trace = night ? Blob(spv::csSparseNightTrace) : Blob(spv::csSparseTrace);
#if VERA_AUTO_MESHLETS
            if (coarse->meshletHits)
                trace = night ? Blob(spv::csSparseNightMeshletTrace) : Blob(spv::csSparseMeshletTrace);
#endif
            if (std::getenv("VERA_TRACE_PROFILE"))
                std::fprintf(stderr, "Vera sparse RT alpha_tiles=%d meshlet_hits=%d\n",
                             int(bool(coarse->cutouts)), int(coarse->meshletHits));
            createCompute(coherentPass, trace);
            createCompute(sparseResolve,
                          night ? Blob(spv::csSparseNightResolve) : Blob(spv::csSparseResolve));
            if (night) {
                Blob sunlit = spv::csSparseSunlitTrace;
#if VERA_AUTO_MESHLETS
                if (coarse->meshletHits)
                    sunlit = spv::csSparseSunlitMeshletTrace;
#endif
                createCompute(sunlitTrace, sunlit);
                createCompute(sunlitResolve, spv::csSparseSunlitResolve);
            }
            return;
        }
        if (config.flags & VERA_DENOISE_RT)
            createCompute(denoisePass, spv::denoiseCS);
        auto target = [this](std::span<const uint32_t> unfiltered, std::span<const uint32_t> hdr) {
            return config.temporal ? hdr : unfiltered;
        };
#ifdef VERA_BUILD_SER
        if (resolvedDI.size && hasActors())
            require(false, "skinned actors do not support replay-guidance RT yet");
        if (resolvedDI.size) {
            createCompute(freshPass, target(spv::csNightFast0, spv::csNightFast0HDR));
            createCompute(coherentPass, spv::csSerDI);
            const Shader variants[] = {{target(spv::rgNight0, spv::rgNight0HDR), "rgNight"},
                                       {target(spv::rgNight1, spv::rgNight1HDR), "rgNight"},
                                       {target(spv::rgNight2, spv::rgNight2HDR), "rgNight"},
                                       {target(spv::rgNight3, spv::rgNight3HDR), "rgNight"},
                                       {target(spv::rgNight4, spv::rgNight4HDR), "rgNight"},
                                       {target(spv::rgNight5, spv::rgNight5HDR), "rgNight"},
                                       {target(spv::rgNight6, spv::rgNight6HDR), "rgNight"},
                                       {target(spv::rgNight7, spv::rgNight7HDR), "rgNight"}};
            static_assert(std::size(variants) == size_t(std::popcount(raygenFlags)));
            const auto mode = std::countr_zero((config.flags & raygenFlags) / uint32_t(VERA_RAYGEN));
            raygen.init(ctx, rayLayout, variants[mode]);
            require(sceneBytes() + gridBytes() <= budget.vram, "raygen table exceeds scene budget");
            return;
        }
#endif
        if (hasActors()) {
            std::span<const uint32_t> blob = target(spv::csFullActors, spv::csFullActorsHDR);
            if (reservoirs && (config.flags & VERA_RESTIR_FAST))
                blob = target(spv::csRestirFastActors, spv::csRestirFastActorsHDR);
            else if (reservoirs)
                blob = target(spv::csRestirActors, spv::csRestirActorsHDR);
            else if (config.flags & VERA_INDEPENDENT_AO)
                blob = target(spv::csIndependentActors, spv::csIndependentActorsHDR);
            if (lightGrid) {
                if (config.flags & VERA_DI_REFERENCE)
                    blob = target(spv::csNight2Actors, spv::csNight2ActorsHDR);
                else {
                    blob = reservoirs ? target(spv::csNightFast0Actors, spv::csNightFast0ActorsHDR)
                                      : target(spv::csNight0Actors, spv::csNight0ActorsHDR);
                    if (directHistory) {
                        createCompute(freshPass, blob);
                        blob = reservoirs ? target(spv::csNightFast1Actors, spv::csNightFast1ActorsHDR)
                                          : target(spv::csNight1Actors, spv::csNight1ActorsHDR);
                    }
                }
            }
            createCompute(coherentPass, blob);
            return;
        }
        std::span<const uint32_t> blob = target(spv::csFull, spv::csFullHDR);
        if (reservoirs && (config.flags & VERA_RESTIR_FAST))
            blob = target(spv::csRestirFast, spv::csRestirFastHDR);
        else if (reservoirs)
            blob = target(spv::csRestir, spv::csRestirHDR);
        else if (config.flags & VERA_INDEPENDENT_AO)
            blob = target(spv::csIndependent, spv::csIndependentHDR);
        if (lightGrid) {
            if (config.flags & VERA_DI_REFERENCE)
                blob = target(spv::csNight2, spv::csNight2HDR);
            else {
                blob = reservoirs ? target(spv::csNightFast0, spv::csNightFast0HDR)
                                  : target(spv::csNight0, spv::csNight0HDR);
                if (directHistory) {
                    createCompute(freshPass, blob);
                    blob = reservoirs ? target(spv::csNightFast1, spv::csNightFast1HDR)
                                      : target(spv::csNight1, spv::csNight1HDR);
#if VERA_OPT_SHUFFLE
                    // SPIR-V 1.6, X dimension 32. Never assume a fixed wave
                    // width on devices exposing multiple subgroup sizes.
                    VkPhysicalDeviceSubgroupSizeControlProperties sizes{
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
                    VkPhysicalDeviceSubgroupProperties subgroup{
                        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, &sizes};
                    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                                           &subgroup};
                    vkGetPhysicalDeviceProperties2(ctx.physical, &properties);
                    if (ctx.nightProfile && reservoirs && sizes.minSubgroupSize == 32 &&
                        sizes.maxSubgroupSize == 32 &&
                        (subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) &&
                        (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT)) {
                        blob = target(spv::csNightShuffle, spv::csNightShuffleHDR);
#if VERA_AUTO_NIGHT
                        if (coarse->meshletHits) {
                            blob = target(spv::csNightShuffleHit, spv::csNightShuffleHitHDR);
                            if (std::getenv("VERA_TRACE_PROFILE"))
                                std::fprintf(stderr, "Vera night profile: shuffle + meshlet hits\n");
                        }
#endif
                    }
#endif
                }
            }
        }
        createCompute(coherentPass, blob);
    }
    void createCompute(Pipeline &dest, std::span<const uint32_t> blob) {
        Handle<VkShaderModule, vkDestroyShaderModule> module;
        VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mc.codeSize = blob.size_bytes();
        mc.pCode = blob.data();
        VK(vkCreateShaderModule(ctx.device, &mc, nullptr, module.put(ctx.device)));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.layout = computeLayout;
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                    nullptr,
                    0,
                    VK_SHADER_STAGE_COMPUTE_BIT,
                    module,
                    "csFull"};
        VK(vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, dest.put(ctx.device)));
    }
    void setupPipelines() {
        const auto targetFormat = config.temporal ? hdrFormat : colorFormat;
        using Blob = std::span<const uint32_t>;
        VkVertexInputBindingDescription binding{0, sizeof(assets::Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                     {2, 0, VK_FORMAT_R32G32_SFLOAT, 24},
                                                     {3, 0, VK_FORMAT_R32_UINT, 32},
                                                     {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12}};
        VkPipelineVertexInputStateCreateInfo vi{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 1, &binding, 4, attrs};
        if (config.flags & VERA_DEFERRED) {
            std::span<const uint32_t> opaqueFragment = spv::fsDeferred;
            if (hasActors()) {
                if (rt)
                    opaqueFragment = spv::fsDeferredRTActors;
                else
                    opaqueFragment = spv::fsDeferredActors;
            } else if (coarse->compactHits)
                opaqueFragment = spv::fsCompactAdaptive;
            else if (texArray)
                opaqueFragment = spv::fsArrayAdaptive;
            else if (rt)
                opaqueFragment = spv::fsDeferredRT;
            // Without compact hits the fragment shaders carry the point lights.
            const bool lit = lightGrid && !computeLighting();
            if (lit)
                opaqueFragment = hasActors() ? Blob(spv::fsDeferredRTActorsLit)
                                 : texArray  ? Blob(spv::fsArrayAdaptiveLit)
                                             : Blob(spv::fsDeferredRTLit);
            graphics(ctx, opaque, layout, targetFormat, {spv::vsFull, "vsFull"},
                     {opaqueFragment, "fsDeferred"}, false, nullptr, false, true);
            if (computeLighting())
                setupCoherent();
            else if (rt && (config.flags & VERA_DAYLIGHT)) {
                std::span<const uint32_t> dayFragment = spv::fsDayRT;
                if (hasActors())
                    dayFragment = spv::fsDayRTActors;
                else if (texArray)
                    dayFragment = spv::fsArrayRT;
                if (lit)
                    dayFragment = hasActors() ? Blob(spv::fsDayRTActorsLit)
                                  : texArray  ? Blob(spv::fsArrayRTLit)
                                              : Blob(spv::fsDayRTLit);
                graphics(ctx, fullDay, layout, targetFormat, {spv::vsFull, "vsFull"},
                         {dayFragment, "fsDeferred"}, false, nullptr, false, true);
            }
            auto vis = vi;
            vis.vertexAttributeDescriptionCount = 3;
#if VERA_OPT_VERTEX
            const VkVertexInputBindingDescription packedBinding{0, sizeof(VisibilityVertex),
                                                                VK_VERTEX_INPUT_RATE_VERTEX};
            const VkVertexInputAttributeDescription packedAttrs[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                                     {2, 0, VK_FORMAT_R16G16_SFLOAT, 12},
                                                                     {3, 0, VK_FORMAT_R32_UINT, 16}};
            if (coarse->visibilityVB) {
                vis.pVertexBindingDescriptions = &packedBinding;
                vis.pVertexAttributeDescriptions = packedAttrs;
            }
#endif
            std::span<const uint32_t> vertex = spv::vsVisibility, coverage = spv::fsVisibility;
            if (hasActors()) {
                coverage = spv::fsVisibilityActors;
            } else {
#if VERA_OPT_ALPHA
                if (ctx.nightProfile && coarse->compactHits && ctx.props.limits.subTexelPrecisionBits >= 8)
                    coverage = spv::fsFilteredVisibility;
#endif
                if (coarse->cutouts) {
                    vertex = spv::vsTileVisibility;
                    coverage = spv::fsTileVisibility;
                } else if (useSparseVisibility(ctx, config.flags & VERA_SPARSE_RT) && coarse->compactHits) {
                    vertex = spv::vsCutoutVisibility;
                    coverage = spv::fsCutoutVisibility;
                }
            }
            graphics(ctx, visibilityPipe, layout, VK_FORMAT_R32_UINT, {vertex, "vsVisibility"},
                     {coverage, "fsVisibility"}, false, &vis);
            graphics(ctx, visibilitySolid, layout, VK_FORMAT_R32_UINT, {vertex, "vsVisibility"},
                     {spv::fsSolidVisibility, "fsSolidVisibility"}, false, &vis);
        } else {
            std::span<const uint32_t> mainFragment = spv::fsMain;
            if (hasActors()) {
                if (rt)
                    mainFragment = spv::fsMainRTActors;
                else
                    mainFragment = spv::fsMainActors;
            } else if (rt)
                mainFragment = spv::fsMainRT;
            graphics(ctx, opaque, layout, targetFormat, {spv::vsMain, "vsMain"},
                     {mainFragment, "fsMain"}, false, &vi, config.flags & VERA_PREPASS);
        }
        std::span<const uint32_t> glassFragment = spv::fsGlass;
        if (hasActors()) {
            if (rt)
                glassFragment = spv::fsGlassRTActors;
            else
                glassFragment = spv::fsGlassActors;
        } else if (rt)
            glassFragment = spv::fsGlassRT;
        if (lightGrid && !computeLighting())
            glassFragment = hasActors() ? Blob(spv::fsGlassRTActorsLit) : Blob(spv::fsGlassRTLit);
        graphics(ctx, glass, layout, targetFormat, {spv::vsMain, "vsMain"}, {glassFragment, "fsGlass"}, false,
                 &vi);
        std::span<const uint32_t> probeFragment = spv::fsProbe;
        if (hasActors())
            probeFragment = spv::fsProbeActors;
        graphics(ctx, probe, layout, colorFormat, {spv::vsMain, "vsMain"}, {probeFragment, "fsProbe"}, false,
                 &vi);
        vi.vertexAttributeDescriptionCount = 3;
        if (config.temporal && hasActors() && !(config.flags & VERA_DEFERRED))
            graphics(ctx, motionVisibilityPipe, layout, VK_FORMAT_R32_UINT, {spv::vsVisibility, "vsVisibility"},
                     {spv::fsVisibilityActors, "fsVisibility"}, false, &vi, true);
        if (!visibilityPipe.h && (config.flags & VERA_PREPASS)) {
            std::span<const uint32_t> depthFragment = spv::fsDepth;
            if (hasActors())
                depthFragment = spv::fsDepthActors;
            graphics(ctx, pre, layout, VK_FORMAT_UNDEFINED, {spv::vsAtlas, "vsAtlas"},
                     {depthFragment, "fsDepth"}, false, &vi);
            graphics(ctx, preSolid, layout, VK_FORMAT_UNDEFINED, {spv::vsAtlas, "vsAtlas"}, {}, false, &vi);
        }
        std::span<const uint32_t> shadowFragment = spv::fsShadow;
        if (hasActors())
            shadowFragment = spv::fsShadowActors;
        graphics(ctx, shadow, layout, VK_FORMAT_UNDEFINED, {spv::vsShadow, "vsShadow"},
                 {shadowFragment, "fsShadow"}, false, &vi);
        graphics(ctx, shadowSolid, layout, VK_FORMAT_UNDEFINED, {spv::vsShadow, "vsShadow"}, {}, false, &vi);
        if (hasActors())
            createDeform();
    }
    struct DeformPush {
        uint32_t vertexCount{}, totalJoints{};
    };
    void setupActors() {
        const auto &list = actorSet->list;
        std::vector<ActorVertexInput> inputs;
        std::vector<ActorMorphEntry> morph;
        std::vector<uint32_t> indices, glass;
        std::vector<assets::Material> materials;
        std::vector<uint32_t> texels;
        for (const auto &a : list) {
            require(!a.vertices.empty() && !a.indices.empty() && !a.materials.empty(),
                    "empty actor");
            require(a.indices.size() % 3 == 0 && a.joints.size() == a.vertices.size() &&
                        a.weights.size() == a.vertices.size() && !a.joint_nodes.empty() &&
                        a.default_weights.size() == a.targets.size(),
                    "invalid actor geometry");
            require(uint64_t(actorVertices) + a.vertices.size() <= uint64_t(UINT32_MAX) &&
                        uint64_t(indices.size()) + a.indices.size() <= uint64_t(UINT32_MAX) &&
                        uint64_t(glass.size()) + a.indices.size() <= uint64_t(UINT32_MAX),
                    "actor geometry exceeds 32-bit indices");
            require(materials.size() <= 0x7fffffffu - a.materials.size(),
                    "too many actor materials");
            ActorRange range{};
            range.vertexBase = actorVertices;
            range.vertexCount = uint32_t(a.vertices.size());
            range.indexOffset = uint32_t(indices.size());
            range.indexCount = uint32_t(a.indices.size());
            range.triangleBase = range.indexOffset / 3;
            range.glassOffset = uint32_t(glass.size());
            range.jointBase = actorJoints;
            range.targetBase = actorWeights;
            for (int k = 0; k < 3; ++k)
                range.center[k] = a.animated_center[k];
            range.radius = a.animated_radius;
            const uint32_t materialBase = uint32_t(materials.size());
            const uint32_t texelBase = uint32_t(texels.size());
            require(uint64_t(texels.size()) + a.texels.size() <= uint64_t(UINT32_MAX),
                    "actor textures exceed 32-bit texel offsets");
            for (const auto &m : a.materials) {
                assets::Material copy = m;
                const float localFloat = copy.values[assets::Material::texel_offset];
                const uint32_t local = uint32_t(localFloat);
                require(localFloat >= 0 && localFloat == float(local) &&
                            uint64_t(texelBase) + local <= uint64_t(UINT32_MAX),
                        "invalid actor texel offset");
                // Actor material IDs carry bit 31, so slot 68 stores the full
                // combined texel offset as raw uint bits rather than a float.
                copy.values[assets::Material::texel_offset] =
                    std::bit_cast<float>(uint32_t(uint64_t(texelBase) + local));
                materials.push_back(copy);
            }
            texels.insert(texels.end(), a.texels.begin(), a.texels.end());
            const uint32_t targetBase = actorWeights;
            const uint32_t targetCount = uint32_t(a.targets.size());
            require(uint64_t(actorWeights) + targetCount <= uint64_t(UINT32_MAX) &&
                        uint64_t(actorJoints) + a.joint_nodes.size() <= uint64_t(UINT32_MAX),
                    "actor joint or morph count overflow");
            std::vector<std::vector<ActorMorphEntry>> perVertex(a.vertices.size());
            for (uint32_t t = 0; t < targetCount; ++t) {
                const auto &target = a.targets[t];
                require(target.position_delta.size() == target.vertices.size() * 3 &&
                            target.normal_delta.size() == target.vertices.size() * 3,
                        "invalid actor morph target");
                for (size_t k = 0; k < target.vertices.size(); ++k) {
                    const uint32_t vi = target.vertices[k];
                    require(vi < a.vertices.size(), "actor morph vertex out of range");
                    ActorMorphEntry entry{};
                    entry.target = t;
                    for (int c = 0; c < 3; ++c) {
                        entry.position[c] = target.position_delta[k * 3 + c];
                        entry.normal[c] = target.normal_delta[k * 3 + c];
                    }
                    perVertex[vi].push_back(entry);
                }
            }
            for (size_t i = 0; i < a.vertices.size(); ++i) {
                const auto &v = a.vertices[i];
                require(v.material < a.materials.size(), "actor vertex material out of range");
                ActorVertexInput input{};
                std::memcpy(input.position, v.position, sizeof(input.position));
                std::memcpy(input.normal, v.normal, sizeof(input.normal));
                std::memcpy(input.uv, v.uv, sizeof(input.uv));
                input.material = 0x80000000u | (materialBase + v.material);
                for (int k = 0; k < 4; ++k) {
                    input.joints[k] = a.joints[i][k];
                    input.weights[k] = a.weights[i][k];
                }
                input.morphStart = uint32_t(morph.size());
                input.morphCount = uint32_t(perVertex[i].size());
                morph.insert(morph.end(), perVertex[i].begin(), perVertex[i].end());
                input.jointBase = actorJoints;
                input.targetBase = targetBase;
                inputs.push_back(input);
            }
            for (size_t i = 0; i < a.indices.size(); i += 3) {
                const uint32_t x0 = a.indices[i], x1 = a.indices[i + 1], x2 = a.indices[i + 2];
                require(x0 < a.vertices.size() && x1 < a.vertices.size() && x2 < a.vertices.size(),
                        "actor index out of range");
                indices.push_back(actorVertices + x0);
                indices.push_back(actorVertices + x1);
                indices.push_back(actorVertices + x2);
                const auto &m = a.materials[a.vertices[x0].material].values;
                if (m[assets::Material::transmission_weight] > 0 &&
                    m[assets::Material::base_metalness] < 1) {
                    glass.push_back(actorVertices + x0);
                    glass.push_back(actorVertices + x1);
                    glass.push_back(actorVertices + x2);
                }
            }
            range.glassCount = uint32_t(glass.size()) - range.glassOffset;
            actorRanges.push_back(range);
            actorVertices += range.vertexCount;
            actorJoints += uint32_t(a.joint_nodes.size());
            actorWeights += targetCount;
        }
        auto upload = [&](Buffer &dst, const void *data, size_t bytes, VkBufferUsageFlags flags) {
            const uint32_t zero[4]{};
            require(bytes <= ctx.props.limits.maxStorageBufferRange,
                    "actor data exceeds storage buffer range");
            dst.init(ctx, std::max<size_t>(bytes, 16), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | flags, true,
                     bytes ? data : zero);
        };
        const VkBufferUsageFlags buildUsage =
            rt ? (VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR |
                  VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
               : 0;
        upload(actorInput, inputs.data(), inputs.size() * sizeof(ActorVertexInput), 0);
        upload(actorMorph, morph.data(), morph.size() * sizeof(ActorMorphEntry), 0);
        upload(actorIndices, indices.data(), indices.size() * 4,
               VK_BUFFER_USAGE_INDEX_BUFFER_BIT | buildUsage);
        upload(actorMaterials, materials.data(), materials.size() * sizeof(assets::Material), 0);
        upload(actorTexels, texels.data(), texels.size() * 4, 0);
        actorGlassIndices = uint32_t(glass.size());
        if (!glass.empty())
            actorGlassIB.init(ctx, glass.size() * 4, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, true, glass.data());
        const uint64_t poseBytes = uint64_t(actorJoints) * 64 + uint64_t(actorWeights) * 4;
        const uint64_t outputBytes = uint64_t(actorVertices) * sizeof(assets::Vertex);
        require(poseBytes && outputBytes && poseBytes <= ctx.props.limits.maxStorageBufferRange &&
                    outputBytes <= ctx.props.limits.maxStorageBufferRange,
                "actor pose or vertex buffer exceeds storage range");
        for (auto &b : actorPose)
            b.init(ctx, poseBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
        for (auto &b : actorOutput)
            b.init(ctx, outputBytes,
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | buildUsage, false);
        actorGpuBytes = uint64_t(actorInput.size) + actorMorph.size + actorIndices.size +
                        actorMaterials.size + actorTexels.size + actorGlassIB.size +
                        VERA_IN_FLIGHT * (poseBytes + outputBytes);
        require(actorGpuBytes <= budget.vram, "actors exceed the scene budget");
        actorMaterialCount = uint32_t(materials.size());
        actorHost.assign(list.size(), ActorHostPose{});
        actorVisible.assign(list.size(), 1);
        for (size_t i = 0; i < list.size(); ++i) {
            actorHost[i].clip = list[i].clips.empty() ? -1 : 0;
            clipSpan(list[i], actorHost[i]);
        }
    }
    static void clipSpan(const assets::Actor &actor, ActorHostPose &host) {
        host.firstKey = host.lastKey = 0;
        if (host.clip < 0)
            return;
        bool any = false;
        for (const auto &sampler : actor.clips[size_t(host.clip)].samplers) {
            if (sampler.times.empty())
                continue;
            const float first = sampler.times.front(), last = sampler.times.back();
            host.firstKey = any ? std::min(host.firstKey, first) : first;
            host.lastKey = any ? std::max(host.lastKey, last) : last;
            any = true;
        }
    }
    static assets::Mat4 multiplyRowMajor(const assets::Mat4 &a, const assets::Mat4 &b) {
        assets::Mat4 out{};
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 4; ++c) {
                float sum = 0;
                for (int k = 0; k < 4; ++k)
                    sum += a[r * 4 + k] * b[k * 4 + c];
                out[r * 4 + c] = sum;
            }
        return out;
    }
    // Bounding sphere of an actor after its host root transform.
    void actorSphere(size_t i, float center[3], float &radius) const {
        const auto &range = actorRanges[i];
        const auto &host = actorHost[i];
        if (!host.transformed) {
            std::memcpy(center, range.center, sizeof(range.center));
            radius = range.radius;
            return;
        }
        const auto &m = host.root;
        float stretch = 0;
        for (int r = 0; r < 3; ++r) {
            center[r] = m[r * 4] * range.center[0] + m[r * 4 + 1] * range.center[1] +
                        m[r * 4 + 2] * range.center[2] + m[r * 4 + 3];
            const float column = std::sqrt(m[r] * m[r] + m[4 + r] * m[4 + r] + m[8 + r] * m[8 + r]);
            stretch = std::max(stretch, column);
        }
        radius = range.radius * stretch;
    }
    void updateActorPose(uint32_t slot, float seconds) {
        if (!hasActors())
            return;
        char *base = static_cast<char *>(actorPose[slot].mapped);
        char *weightsBase = base + size_t(actorJoints) * 64;
        for (size_t i = 0; i < actorSet->list.size(); ++i) {
            const auto &actor = actorSet->list[i];
            const auto &range = actorRanges[i];
            auto &host = actorHost[i];
            if (!host.hostJoints || (!host.hostWeights && !actor.targets.empty())) {
                double when = double(seconds) + double(host.start);
                if (host.loop && host.clip >= 0) {
                    // Wrap within [firstKey, lastKey]; a clip whose keys do not
                    // start at zero keeps its offset instead of drifting.
                    const double first = host.firstKey;
                    const double span = double(host.lastKey) - first;
                    if (span > 0) {
                        when = std::fmod(when - first, span);
                        if (when < 0)
                            when += span;
                        when += first;
                    } else {
                        when = first;
                    }
                }
                assets::evaluate(actor, host.clip, float(when), host.pose, host.scratch);
            }
            const auto &joints = host.hostJoints ? host.joints : host.pose.joints;
            const auto &weights = host.hostWeights ? host.weights : host.pose.weights;
            require(joints.size() == actor.joint_nodes.size() && weights.size() == actor.targets.size(),
                    "invalid actor pose size");
            for (size_t j = 0; j < joints.size(); ++j) {
                char *dst = base + (size_t(range.jointBase) + j) * 64;
                if (host.transformed) {
                    const assets::Mat4 m = multiplyRowMajor(host.root, joints[j]);
                    std::memcpy(dst, m.data(), 64);
                } else {
                    std::memcpy(dst, joints[j].data(), 64);
                }
            }
            if (!weights.empty())
                std::memcpy(weightsBase + size_t(range.targetBase) * 4, weights.data(), weights.size() * 4);
        }
    }
    void createDeform() {
        VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(DeformPush)};
        VkPipelineLayoutCreateInfo li{
            VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &ds.h, 1, &range};
        VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, deformLayout.put(ctx.device)));
        Handle<VkShaderModule, vkDestroyShaderModule> module;
        VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mc.codeSize = sizeof(spv::deformCS);
        mc.pCode = spv::deformCS;
        VK(vkCreateShaderModule(ctx.device, &mc, nullptr, module.put(ctx.device)));
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.layout = deformLayout;
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                    VK_SHADER_STAGE_COMPUTE_BIT, module, "csDeform"};
        VK(vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr,
                                    deformPass.put(ctx.device)));
    }
    void deformActors(VkCommandBuffer cmd, uint32_t slot) {
        if (!hasActors())
            return;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deformPass.h);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, deformLayout, 0, 1, &sets[slot], 0,
                                nullptr);
        const DeformPush push{actorVertices, actorJoints};
        vkCmdPushConstants(cmd, deformLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, (actorVertices + 63) / 64, 1, 1);
        VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
                               VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;
        barrier.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                                VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_SHADER_READ_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.memoryBarrierCount = 1;
        dep.pMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
    }
    void drawActors(VkCommandBuffer cmd, Pipeline &p, const Camera &cam, bool visibility,
                    bool glass) {
        if (!hasActors() || liveAlone)
            return;
        Buffer &indexBuffer = glass ? actorGlassIB : actorIndices;
        if (!indexBuffer.buffer)
            return;
        VkDeviceSize offset = 0;
        VkBuffer vertexBuffer = actorOutput[actorCurrent].buffer;
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &offset);
        vkCmdBindIndexBuffer(cmd, indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.h);
        const mat4 &vp = &p == &shadow ? shadowVP : cam.vp;
        const bool cull = !(config.flags & VERA_NO_CULL);
        for (size_t i = 0; i < actorRanges.size(); ++i) {
            const auto &range = actorRanges[i];
            const uint32_t first = glass ? range.glassOffset : range.indexOffset;
            const uint32_t count = glass ? range.glassCount : range.indexCount;
            if (!count || !actorHost[i].visible)
                continue;
            float center[3];
            float radius = 0;
            actorSphere(i, center, radius);
            if (cull && !sphereVisible(vp, center, radius))
                continue;
            const uint32_t instance = visibility ? (0x80000000u | range.triangleBase) : 0u;
            vkCmdDrawIndexed(cmd, count, 1, first, 0, instance);
        }
    }
    void updateSet(uint32_t slot, const Image &depth, const Image &color) {
        VkWriteDescriptorSet w[64]{};
        VkDescriptorImageInfo images[64]{};
        VkDescriptorBufferInfo buffers[64]{};
        unsigned n = 0;
        auto add = [&](uint32_t i, VkDescriptorType type) -> VkWriteDescriptorSet & {
            auto &a = w[n++];
            a.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            a.dstSet = sets[slot];
            a.dstBinding = i;
            a.descriptorType = type;
            a.descriptorCount = 1;
            return a;
        };
        auto buf = [&](unsigned i, Buffer &b) {
            buffers[i] = {b.buffer, 0, b.size};
            add(i, i == 6 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                .pBufferInfo = &buffers[i];
        };
        buf(0, active->materials);
        buf(1, active->vb);
        buf(2, active->ib);
        buf(4, *active->texture);
        buf(6, globals[slot]);
        if (hasActors()) {
            buf(31, actorInput);
            buf(32, actorMorph);
            buf(33, actorPose[slot]);
            buf(34, actorOutput[actorCurrent]);
            buf(35, actorIndices);
            buf(36, actorMaterials);
            buf(37, actorTexels);
        }
        if (texArray)
            buf(16, *active->hitRecords);
#if VERA_OPT_PREFIX || VERA_OPT_DICT
        if (active->compactHits)
            buf(26, active->coverage);
#endif
        if (reservoirs) {
            buf(18, reservoirs->buffers[(frame & 1u) ^ 1u]);
            buf(19, reservoirs->buffers[frame & 1u]);
        }
        if (lightGrid) {
            lightSlots[slot] = lightGrid;
            buf(20, *lightGrid);
#if VERA_OPT_CLAS && (!VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT)
            buffers[27] = active->rays->sourceMap();
            add(27, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &buffers[27];
#endif
#if VERA_OPT_MATERIALS
            buf(24, secondaryMaterials);
#endif
#if VERA_OPT_COUNTERS
            reportCounts(slot);
            std::memset(rayTotals[slot].mapped, 0, rayTotals[slot].size);
            // Other kernels only implement a subset of the counters.
            counted[slot] = reservoirs && directHistory && reuseDirect && !resolvedDI.size ? frame + 1 : 0;
            buf(25, rayTotals[slot]);
#endif
        }
        if (directHistory) {
            buf(21, directHistory->buffers[(frame & 1u) ^ 1u]);
            buf(22, directHistory->buffers[frame & 1u]);
        }
        if (resolvedDI.size)
            buf(23, resolvedDI);
        auto img = [&](unsigned i, VkSampler s, VkImageView v) {
            images[i] = {s, v, sample};
            add(i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER).pImageInfo = &images[i];
        };
        img(5, nearest, sunMap.view);
        img(7, linear, opaqueColor.view);
        img(8, nearest, opaqueDepth.view);
        img(9, linear, cube.view);
        if (texArray)
            img(15, texArray->sampler, texArray->view);
        if (active->cutouts) {
            buf(29, active->cutouts->table);
            img(30, active->cutouts->layers->sampler, active->cutouts->layers->view);
        }
        if (visibilityPipe.h) {
            images[12] = {VK_NULL_HANDLE, visibility.view, sample};
            add(12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo = &images[12];
        }
        if (motionImage.view.h) {
            images[38] = {VK_NULL_HANDLE, motionImage.view, sample};
            add(38, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo = &images[38];
        }
        images[13] = {VK_NULL_HANDLE, depth.view, sample};
        images[14] = {VK_NULL_HANDLE, incident.view, sample};
        for (auto i : {13u, 14u})
            add(i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo = &images[i];
        if (coherentPass.h) {
            images[17] = {VK_NULL_HANDLE, color.view, VK_IMAGE_LAYOUT_GENERAL};
            add(17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE).pImageInfo = &images[17];
        }
        if (rayGuide.view.h) {
            images[28] = {VK_NULL_HANDLE, rayGuide.view, VK_IMAGE_LAYOUT_GENERAL};
            add(28, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE).pImageInfo = &images[28];
        }
        VkAccelerationStructureKHR tlas{};
        VkWriteDescriptorSetAccelerationStructureKHR wAs{
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, nullptr, 1, &tlas};
        if (rt) {
            tlas = hasActors() && actorRays ? actorRays->tlas(slot)
                   : active->rays           ? active->rays->tlas()
                                            : VK_NULL_HANDLE;
            if (tlas)
                add(3, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR).pNext = &wAs;
        }
        vkUpdateDescriptorSets(ctx.device, n, w, 0, nullptr);
    }
    void updateLive(VeraFrame view, double gpu, vec3 eye) {
        if (!(config.flags & VERA_LIVE_ASSETS))
            return;
        std::copy_n(&eye.x, 3, view.eye);
        live.update(view, gpu);
        liveBatch = std::static_pointer_cast<Batch>(live.payload());
        liveAlone = live.alone();
    }

    Ptr buildLive(const std::vector<LiveMesh> &meshes, bool alone, uint64_t ticket) {
        require(config.flags & VERA_LIVE_ASSETS, "Enable VERA_LIVE_ASSETS when creating this world");
        auto scene = std::make_shared<assets::Scene>();
        auto base = !alone && stream ? stream->snapshot() : nullptr;
        uint64_t vertices = 0, indices = 0, materials = 0, texels = 0;
        auto count = [&](const assets::Scene &s) {
            vertices += s.vertices.size();
            indices += s.indices.size();
            materials += s.materials.size();
            texels = ((texels + 255) & ~uint64_t(255)) + s.texels.size();
        };
        if (base) count(*base);
        for (auto &mesh : meshes) count(*mesh.scene);
        const uint64_t bytes = vertices * sizeof(assets::Vertex) + indices * 4 +
                               materials * sizeof(assets::Material) + texels * 4;
        require(bytes <= budget.ram && bytes + baseBytes + liveBytes->load() <= budget.vram,
                "Live mesh exceeds the available scene budget");
        scene->vertices.reserve(vertices);
        scene->indices.reserve(indices);
        scene->materials.reserve(materials);
        scene->texels.reserve(texels);
        if (base)
            assets::appendScene(scene, *base);
        for (auto &mesh : meshes) {
            const size_t v0 = scene->vertices.size(), i0 = scene->indices.size();
            assets::appendScene(scene, *mesh.scene);
            const glm::mat3 linear(mesh.transform);
            const float det = glm::determinant(linear);
            const auto normals = std::abs(det) > 1e-20f ? glm::transpose(glm::inverse(linear)) : linear;
            for (size_t i = v0; i < scene->vertices.size(); ++i) {
                auto &v = scene->vertices[i];
                vec3 pos = mesh.transform * vec4(glm::make_vec3(v.position), 1);
                vec3 normal = normals * glm::make_vec3(v.normal);
                normal = glm::dot(normal, normal) > 0 ? glm::normalize(normal) : vec3(0, 1, 0);
                std::copy_n(&pos.x, 3, v.position);
                std::copy_n(&normal.x, 3, v.normal);
            }
            if (det < 0)
                for (size_t i = i0; i < scene->indices.size(); i += 3)
                    std::swap(scene->indices[i + 1], scene->indices[i + 2]);
        }
        // Keep a valid empty TLAS binding when the last standalone placement
        // is deleted. This degenerate primitive has no coverage or ray hits.
        if (scene->indices.empty() && !voxelWorld && rt && !actorRays) {
            scene->vertices.resize(3, {{}, {0, 1, 0}, {}, 0});
            scene->materials.emplace_back();
            scene->indices = {0, 1, 2};
        }
        scene->revision = (uint64_t(1) << 63) | ticket;
        auto result = std::make_shared<Batch>(
            ctx, scene, rt, true, false, true, nullptr, std::max<uint64_t>(4, texels * 4),
            nullptr, budget.vram, false, false, input, false);
        auto &charge = result->liveCharge;
        charge.account = liveBytes;
        charge.bytes = result->bytes() + (result->rays ? result->rays->allocatedBytes() : 0);
        const auto total = liveBytes->fetch_add(charge.bytes) + charge.bytes;
        require(total + baseBytes <= budget.vram, "Live mesh and ray structures exceed the scene budget");
        return result;
    }

    void updateResident(uint32_t slot) {
        if (liveBatch) {
            slots[slot] = active = liveBatch;
            return;
        }
        if (active && active->liveCharge.account)
            active = coarse;
        retire(slots[slot]);
        if (retirement.valid() && retirement.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            retirement.get();
        if (loading.valid() && loading.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto candidate = loading.get();
            if (!candidate) {
                ++failures;
            } else if (!discardPending) {
                active = std::move(candidate);
                failedRevision = ~uint64_t{};
            } else
                retire(candidate);
            discardPending = false;
        }
        auto source = stream->snapshot();
        if (source == coarse->scene)
            active = coarse;
        // Keep displaying the current snapshot during preparation. A retired slot
        // retains every GPU object read by the submitted command buffer.
        if (!loading.valid() && !retirement.valid() && source != active->scene && source != coarse->scene &&
            failedRevision != source->revision) {
            bool retired = false;
            for (auto &old : slots)
                if (old && old != active && old != coarse)
                    retired = true;
            auto bytes = source->indices.size() * 4 + source->vertices.size() * sizeof(assets::Vertex) +
                         source->texels.size() * 4 + source->materials.size() * sizeof(assets::Material);
            if (!retired) {
                if (coarse->bytes() + (active == coarse ? 0 : active->bytes()) + bytes > budget.vram)
                    active = coarse;
                else {
                    failedRevision = source->revision;
                    auto remaining = budget.vram - coarse->bytes() - (active == coarse ? 0 : active->bytes());
                    auto limit = remaining - (bytes - source->texels.size() * 4);
                    // Reserve sufficient space for the next replacement as well.
                    limit = std::min<uint64_t>(
                        limit, std::max<uint64_t>(4, (budget.vram - coarse->bytes()) / 2 -
                                                         (bytes - source->texels.size() * 4)));
                    loading = std::async(std::launch::async,
                                         [this, source, storage = std::move(spare), limit]() mutable -> Ptr {
                                             try {
                                                 return batch(source, std::move(storage), limit);
                                             } catch (const std::exception &) {
                                                 return {};
                                             }
                                         });
                }
            }
        }
        slots[slot] = active;
    }
    void draw(VkCommandBuffer cmd, uint32_t slot, Pipeline &p, VkExtent2D size, const Camera &cam,
              bool main = false) {
        VkDeviceSize offset = 0;
        VkBuffer vertexBuffer = active->vb.buffer;
#if VERA_OPT_VERTEX
        if (&p == &visibilityPipe && active->visibilityVB)
            vertexBuffer = active->visibilityVB->buffer;
#endif
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer, &offset);
        vkCmdBindIndexBuffer(cmd, active->ib.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[slot], 0, nullptr);
        vkCmdPushConstants(cmd, layout, stages, 0, sizeof(cam), &cam);
        viewport(cmd, size);
        if ((&p == &opaque || &p == &fullDay) && visibilityPipe.h)
            vkCmdDraw(cmd, 3, 1, 0, 0);
        else if (&p == &glass) {
            if (active->glassIB.size) {
                vkCmdBindIndexBuffer(cmd, active->glassIB.buffer, 0, VK_INDEX_TYPE_UINT32);
                vkCmdDrawIndexed(cmd, uint32_t(active->glassIB.size / 4), 1, 0, 0, 0);
            }
        } else {
            // Coverage-only passes have a variant without a fragment discard.
            // Solid geometry goes first so it can also hide cutouts early.
            const Pipeline *solid = &p == &visibilityPipe ? &visibilitySolid
                                    : &p == &pre          ? &preSolid
                                    : &p == &shadow       ? &shadowSolid
                                                          : nullptr;
            if (solid && !solid->h)
                solid = nullptr;
            const auto bind = [&](const Pipeline &next) {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, next.h);
            };
            const uint32_t total = uint32_t(active->scene->indices.size());
            const uint32_t begin = active->solidBegin, end = active->solidEnd;
            // The other class is the rest of the buffer on one side.
            const uint32_t restBegin = begin ? 0 : end, restEnd = begin ? begin : total;
            const bool ranges = solid && end > begin;
            if (main && active->cull) {
                using Part = Culler::Part;
                if (solid && active->cull->split()) {
                    if (active->cull->solidClusters()) {
                        bind(*solid);
                        active->cull->draw(cmd, slot, Part::solid);
                        bind(p);
                    }
                    active->cull->draw(cmd, slot, Part::masked);
                } else
                    active->cull->draw(cmd, slot);
            } else if (!(config.flags & VERA_NO_CULL) && (&p == &probe || &p == &shadow)) {
                const auto &matrix = &p == &probe ? cam.vp : shadowVP;
                if (ranges) {
                    bind(*solid);
                    active->atlasData.drawFrustum(cmd, matrix, begin, end);
                    bind(p);
                    active->atlasData.drawFrustum(cmd, matrix, restBegin, restEnd);
                } else
                    active->atlasData.drawFrustum(cmd, matrix);
            } else if (ranges) {
                // The visibility pass rebuilds triangle IDs from the first instance.
                bind(*solid);
                vkCmdDrawIndexed(cmd, end - begin, 1, begin, 0, begin / 3);
                bind(p);
                if (restEnd > restBegin)
                    vkCmdDrawIndexed(cmd, restEnd - restBegin, 1, restBegin, 0, restBegin / 3);
            } else if (total)
                vkCmdDrawIndexed(cmd, total, 1, 0, 0, 0);
        }
        if (hasActors()) {
            if (&p == &glass)
                drawActors(cmd, p, cam, false, true);
            else if (&p == &visibilityPipe || &p == &pre || &p == &shadow || &p == &probe ||
                     (&p == &opaque && !visibilityPipe.h))
                drawActors(cmd, p, cam, &p == &visibilityPipe, false);
        }
        vkCmdEndRendering(cmd);
    }
    void shadeCoherent(VkCommandBuffer cmd, uint32_t slot, const Camera &cam, Image &color,
                       VkQueryPool traceQueries, bool mixed = false) {
        if (reservoirs || directHistory || (sparseResolve.h && guideReady)) {
            // Same queue, alternating histories. Order both write→read and read→write
            // across submissions, even after skipped frames or an invalidation.
            VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            barrier.srcStageMask = barrier.dstStageMask =
                VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                (resolvedDI.size ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : 0);
            barrier.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            barrier.dstAccessMask =
                VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &barrier;
            vkCmdPipelineBarrier2(cmd, &dep);
        }
        if (rayGuide.view.h && (!guideReady || denoisePass.h)) {
            // Discard the previous contents but wait for the previous dispatch
            // to finish reading this shared image before overwriting it.
            rayGuide.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            guideReady = true;
        }
        color.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                          mixed                         ? mixedTrace.h
                          : directHistory && !reuseDirect ? freshPass.h
                          : sunlitTrace.h && daylight   ? sunlitTrace.h
                                                        : coherentPass.h);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout, 0, 1, &sets[slot], 0,
                                nullptr);
        vkCmdPushConstants(cmd, computeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cam), &cam);
        auto trace = sparseResolve.h ? sampling.active().extent : input;
        vkCmdDispatch(cmd, (trace.width + 7) / 8, (trace.height + 3) / 4, 1);
#if !VERA_OPT_TIMESTAMPS
        if (traceQueries)
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, traceQueries, 8);
#endif
        if (resolvedDI.size && reuseDirect) {
            // Keep the 8x4 DI filter in compute. Raygen has no workgroup synchronization.
            VkMemoryBarrier2 ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            ready.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            ready.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            ready.dstStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
            ready.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &ready;
            vkCmdPipelineBarrier2(cmd, &dep);
            vkCmdPushConstants(cmd, rayLayout, VK_SHADER_STAGE_RAYGEN_BIT_KHR, 0, sizeof(cam), &cam);
            raygen.trace(cmd, rayLayout, sets[slot], input);
        }
        if (denoisePass.h || sparseResolve.h) {
            // Make the immutable surface guide and each pixel's HDR value
            // visible to compute. Raygen can also be the last writer.
            VkMemoryBarrier2 ready{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            ready.srcStageMask = resolvedDI.size && reuseDirect
                                     ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR
                                     : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            ready.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            ready.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            ready.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            dep.memoryBarrierCount = 1;
            dep.pMemoryBarriers = &ready;
            vkCmdPipelineBarrier2(cmd, &dep);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE,
                              mixed && mixedResolve.h     ? mixedResolve.h
                              : sunlitResolve.h && daylight ? sunlitResolve.h
                              : sparseResolve.h           ? sparseResolve.h
                                                          : denoisePass.h);
            vkCmdDispatch(cmd, (input.width + 7) / 8, (input.height + 7) / 8, 1);
        }
        // Unfiltered readback expects the same final layout as raster.
        if (!filter)
            color.barrier(cmd, VK_IMAGE_LAYOUT_GENERAL, colorAttachment);
    }
    void gather(VkCommandBuffer cmd, uint32_t slot, const Camera &cam, Image &depth) {
        depth.barrier(cmd, depthAttachment, sample);
        incident.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, colorAttachment);
        VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        a.imageView = incident.view;
        a.imageLayout = colorAttachment;
        a.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.layerCount = 1;
        ri.renderArea.extent = incident.extent;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &a;
        vkCmdBeginRendering(cmd, &ri);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, indirectPass);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[slot], 0, nullptr);
        vkCmdPushConstants(cmd, layout, stages, 0, sizeof(cam), &cam);
        viewport(cmd, incident.extent);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        incident.barrier(cmd, colorAttachment, sample);
        depth.barrier(cmd, sample, depthAttachment);
        incidentReady = true;
    }
    void updateCube(VkCommandBuffer cmd, uint32_t slot, Camera cam) {
        constexpr vec3 axes[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        constexpr vec3 ups[] = {{0, -1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, -1, 0}};
        auto pos = cube.center;
        cam.eye = vec4(pos, cam.eye.w);
        cam.settings.y = 0; // keep probe noise independent of asynchronous load completion
        cube.move(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        for (unsigned i = 0; i < 6; i++) {
            cam.vp = glm::perspectiveRH_ZO(glm::half_pi<float>(), 1.f, .05f, 500.f) *
                     glm::lookAtRH(pos, pos + axes[i], ups[i]);
            beginPass(cmd, &cube.face, cube.depth, false, config.flags & VERA_DAYLIGHT);
            draw(cmd, slot, probe, probeSize, cam);
            cube.face.barrier(cmd, colorAttachment, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            VkImageCopy cp{};
            cp.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            cp.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, i, 1};
            cp.extent = {probeSize.width, probeSize.height, 1};
            vkCmdCopyImage(cmd, cube.face.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, cube.image,
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
        }
        cube.move(cmd, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, sample);
    }
    vec4 quality(const VeraFrame &f, double gpu) {
        if (sparseResolve.h)
            return vec4(float(sampling.active().sites()) / float(input.width * input.height));
        require(std::isfinite(f.budget_ms) && f.budget_ms >= 0, "invalid frame budget");
        const bool adaptive = f.budget_ms > 0;
        for (int i = 0; i < 4; ++i) {
            float lo = f.minimum[i], hi = f.maximum[i];
            require(lo > 0 && lo <= hi && hi <= 1 && std::isfinite(f.priority[i]),
                    "invalid ray quality limits");
            if (!(f.effects & (1u << i))) {
                current[i] = 0;
                continue;
            }
            if (!frame || !adaptive || f.camera_cut || !(lastMask & (1u << i)))
                current[i] = hi;
            current[i] = std::clamp(current[i], lo, hi);
        }
        if (!adaptive || gpu <= 0 || f.camera_cut || lastMask != f.effects)
            return current;
        // Completed GPU timings lag by up to three frames. Leave room for page
        // updates. On a large overshoot, lower multiple effects in priority order
        // at once instead of spending many frames with stale sampling rates.
        bool slow = gpu > f.budget_ms * .84;
        if (slow)
            lastOverload = frame;
        bool restore = gpu < f.budget_ms * .66 && frame - lastOverload >= 24 && frame % 12 == 0;
        if ((!slow || frame % VERA_IN_FLIGHT != 0) && !restore)
            return current;
        float weight = 0;
        for (int i = 0; i < 4; ++i)
            weight += current[i];
        float reduction = weight * float(1. - .74 * f.budget_ms / gpu);
        for (int iter = 0; iter < 4; ++iter) {
            int next = -1;
            for (int i = 0; i < 4; ++i) {
                if (!(f.effects & (1u << i)))
                    continue;
                if (slow ? current[i] <= f.minimum[i] : current[i] >= f.maximum[i])
                    continue;
                if (next < 0 || (slow ? f.priority[i] < f.priority[next] : f.priority[i] > f.priority[next]))
                    next = i;
            }
            if (next < 0)
                break;
            float step = next < 2 ? .25f : .0625f;
            if (restore) {
                current[next] = std::min(f.maximum[next], current[next] + step);
                break;
            }
            float was = current[next];
            current[next] =
                std::max(f.minimum[next], was - std::max(1.f, std::ceil(reduction / step)) * step);
            reduction -= was - current[next];
            if (reduction <= 0)
                break;
        }
        return current;
    }
    void recordActorMotion(VkCommandBuffer cmd, uint32_t slot, const Camera &cam, const mat4 &vp) {
        motionImage.barrier(cmd, motionReady ? sample : VK_IMAGE_LAYOUT_UNDEFINED,
                            VK_IMAGE_LAYOUT_GENERAL);
        motionVectors->record(cmd, slot, visibility.view, motionImage.view, actorOutput[actorCurrent].buffer,
                              actorOutput[actorPrevious].buffer, actorIndices.buffer, cam.vp, vp,
                              previous, actorHasPrevious);
        motionImage.barrier(cmd, VK_IMAGE_LAYOUT_GENERAL, sample);
        motionReady = true;
    }
    void createVoxelPrimaryPipeline() {
        Handle<VkShaderModule, vkDestroyShaderModule> mods[2];
        const Shader sh[2] = {{spv::vsFull, "vsFull"}, {spv::fsVoxelPrimary, "fsVoxelPrimary"}};
        VkPipelineShaderStageCreateInfo st[2]{};
        for (int i = 0; i < 2; ++i) {
            VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mc.codeSize = sh[i].bytes.size_bytes();
            mc.pCode = sh[i].bytes.data();
            VK(vkCreateShaderModule(ctx.device, &mc, nullptr, mods[i].put(ctx.device)));
            st[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0,
                     i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, mods[i], sh[i].name};
        }
        VkFormat colorFormats[2] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32B32A32_UINT};
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = 2;
        ri.pColorAttachmentFormats = colorFormats;
        ri.depthAttachmentFormat = depthFormat;
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vs.viewportCount = vs.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo msaa{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        msaa.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo z{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        z.depthTestEnable = VK_TRUE;
        z.depthWriteEnable = VK_TRUE;
        z.depthCompareOp = VK_COMPARE_OP_ALWAYS;
        VkPipelineColorBlendAttachmentState ba[2]{};
        ba[0].colorWriteMask = 15;
        ba[1].colorWriteMask = 15;
        VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        blend.attachmentCount = 2;
        blend.pAttachments = ba;
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dynamic.dynamicStateCount = 2;
        dynamic.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        ci.stageCount = 2;
        ci.pStages = st;
        ci.layout = layout;
        ci.pVertexInputState = &vi;
        ci.pInputAssemblyState = &ia;
        ci.pViewportState = &vs;
        ci.pRasterizationState = &rs;
        ci.pMultisampleState = &msaa;
        ci.pDepthStencilState = &z;
        ci.pColorBlendState = &blend;
        ci.pDynamicState = &dynamic;
        VK(vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr,
                                     voxelPrimaryPipe.put(ctx.device)));
    }
    void setupMixedPipelines(VkFormat targetFormat) {
        using Blob = std::span<const uint32_t>;
        VkVertexInputBindingDescription binding{0, sizeof(assets::Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
        VkVertexInputAttributeDescription attrs[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0},
                                                     {2, 0, VK_FORMAT_R32G32_SFLOAT, 24},
                                                     {3, 0, VK_FORMAT_R32_UINT, 32}};
        VkPipelineVertexInputStateCreateInfo vi{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 1, &binding, 3, attrs};
        graphics(ctx, visibilityPipe, layout, VK_FORMAT_R32_UINT, {spv::vsMixedVisibility, "vsVisibility"},
                 {spv::fsVisibility, "fsVisibility"}, false, &vi);
        const auto frag = voxelLit ? Blob(spv::fsMixedLights) : rt ? Blob(spv::fsMixedRT) : Blob(spv::fsMixed);
        graphics(ctx, mixedOpaque, layout, targetFormat, {spv::vsFull, "vsFull"}, {frag, "fsDeferred"}, false,
                 nullptr, false, true);
        if (sparseResolve.h) {
            createCompute(mixedTrace, voxelLit ? Blob(spv::csMixedTraceLights) : Blob(spv::csMixedTrace));
            createCompute(mixedResolve, voxelLit ? Blob(spv::csMixedResolveLights) : Blob(spv::csMixedResolve));
        } else if (coherentPass.h) {
            Blob full = config.temporal ? Blob(spv::csMixedHDR) : Blob(spv::csMixed);
            if (voxelLit)
                full = config.temporal ? Blob(spv::csMixedLightsHDR) : Blob(spv::csMixedLights);
            createCompute(mixedTrace, full);
        }
    }
    void initVoxels(VkExtent2D out, VkExtent2D guideExtent) {
        const uint64_t seed = parseVoxelSeed(config.scene);
        auto data = generateProceduralVoxelWorld(seed);
        voxelWorld = std::make_unique<VoxelWorldGPU>();
        voxelWorld->init(ctx, std::move(data));
        const auto &st = voxelWorld->cpu.stats;
        std::fprintf(stderr,
                     "voxel-world seed=%llu bricks=%u solid=%u (uniform=%u pal2=%u pal8=%u) "
                     "levels=[%u,%u,%u,%u,%u] vram=%.2f MiB (horizon=%.2f MiB, %.1f ms) gen_ms=%.1f\n",
                     (unsigned long long)st.seed, st.totalBricks, st.solidBricks, st.uniformBricks,
                     st.palette2Bricks, st.palette8Bricks, st.levelBricks[0], st.levelBricks[1],
                     st.levelBricks[2], st.levelBricks[3], st.levelBricks[4],
                     double(voxelWorld->vramBytes) / (1024.0 * 1024.0),
                     double(st.horizonVramBytes) / (1024.0 * 1024.0), st.horizonGenMs, st.generateMs);

        const bool wantCoherent = wantsCoherentRT(ctx, config);
        daylight = true;
        voxelLit = rt && (config.flags & VERA_POINT_LIGHTS);
        if (voxelLit)
            require(!(config.flags & (VERA_RESTIR_DI | VERA_DI_REFERENCE | VERA_RESTIR_FAST | raygenFlags)),
                    "voxel worlds support point lights without DI or GI resampling variants");
        visibility.init(ctx, input, VK_FORMAT_R32_UINT,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        {
            const char *noPre = std::getenv("VERA_VOXEL_NO_PREPASS");
            voxelPrepassEnabled = !(noPre && noPre[0] && noPre[0] != '0');
            const char *noHor = std::getenv("VERA_VOXEL_NO_HORIZON");
            voxelHorizonEnabled = !(noHor && noHor[0] && noHor[0] != '0');
            const char *noFade = std::getenv("VERA_VOXEL_NO_LOD_FADE");
            voxelLodFadeEnabled = !(noFade && noFade[0] && noFade[0] != '0');
        }
        voxelSurface.init(ctx, input, VK_FORMAT_R32G32B32A32_UINT,
                          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        const VkExtent2D prepassExtent{(input.width + 3u) / 4u, (input.height + 3u) / 4u};
        voxelPrepass.init(ctx, prepassExtent, VK_FORMAT_R32_SFLOAT,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        sunMap.init(ctx, {1, 1}, depthFormat,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        opaqueColor.init(ctx, {1, 1}, config.temporal ? hdrFormat : colorFormat,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        opaqueDepth.init(ctx, {1, 1}, depthFormat,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        incident.init(ctx, {1, 1}, VK_FORMAT_R32G32_UINT,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        cube.init(ctx);
        for (auto &b : globals)
            b.init(ctx, sizeof(Uniform), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        voxelDummyVB.init(ctx, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        voxelDummyIB.init(ctx, 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        voxelDummyTexels.init(ctx, 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        voxelDummyLightPages.init(ctx, 4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK(vkCreateSampler(ctx.device, &sci, nullptr, nearest.put(ctx.device)));
        sci.minFilter = sci.magFilter = VK_FILTER_LINEAR;
        VK(vkCreateSampler(ctx.device, &sci, nullptr, linear.put(ctx.device)));
        if (config.temporal)
            filter = std::make_unique<Reconstruct>(ctx.physical, ctx.device, input, out, spv::reconstructCS);
        if (wantCoherent)
            rayGuide.init(ctx, guideExtent, VK_FORMAT_R32G32B32A32_UINT,
                          VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);

        const VkShaderStageFlags allStages =
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
        std::vector<VkDescriptorSetLayoutBinding> bindings = {
            {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, allStages},
            {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, allStages},
            {7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
            {8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
            {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, allStages},
            {10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, allStages},
            {11, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, allStages},
            {12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, allStages},
            {14, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, allStages},
            {39, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, allStages},
            {40, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {41, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {42, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {43, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {44, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, allStages},
            {45, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT},
            {46, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT},
            {47, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {48, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
            {49, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages},
        };
        if (rt)
            bindings.push_back({3, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1,
                                VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT});
        if (wantCoherent) {
            bindings.push_back({17, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT});
            bindings.push_back({28, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT});
        }
        if (voxelLit)
            bindings.push_back({20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, allStages});
        {
            const auto &limits = ctx.props.limits;
            uint32_t ssbo = 0;
            for (const auto &b : bindings)
                if (b.descriptorType == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)
                    ++ssbo;
            require(limits.maxPerStageDescriptorStorageBuffers >= ssbo &&
                        limits.maxDescriptorSetStorageBuffers >= ssbo,
                    "insufficient storage descriptors for voxel traversal");
        }
        VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0,
                                            uint32_t(bindings.size()), bindings.data()};
        VK(vkCreateDescriptorSetLayout(ctx.device, &dli, nullptr, ds.put(ctx.device)));
        VkPushConstantRange pr{stages, 0, 128};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &ds.h, 1, &pr};
        VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, layout.put(ctx.device)));
        {
            pr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
            VK(vkCreatePipelineLayout(ctx.device, &li, nullptr, computeLayout.put(ctx.device)));
        }
        // Keep terrain-only sets free of mesh references. A TLAS descriptor cannot
        // be cleared on devices without nullDescriptor support.
        constexpr uint32_t setCount = 2 * VERA_IN_FLIGHT;
        std::vector<VkDescriptorPoolSize> sizes = {
            {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 12 * setCount},
            {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 4 * setCount},
            {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8 * setCount},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 6 * setCount},
            {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6 * setCount},
        };
        if (rt)
            sizes.push_back({VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, setCount});
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0,
                                      setCount, uint32_t(sizes.size()), sizes.data()};
        VK(vkCreateDescriptorPool(ctx.device, &pi, nullptr, pool.put(ctx.device)));
        VkDescriptorSetLayout layouts[VERA_IN_FLIGHT] = {ds, ds, ds};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool,
                                       VERA_IN_FLIGHT, layouts};
        VK(vkAllocateDescriptorSets(ctx.device, &ai, sets));
        VK(vkAllocateDescriptorSets(ctx.device, &ai, spareVoxelSets));

        // Write all static voxel descriptors for each in-flight slot
        for (uint32_t s = 0; s < VERA_IN_FLIGHT; ++s) {
            VkDescriptorBufferInfo bi0{voxelWorld->openpbrBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi1{voxelDummyVB.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi2{voxelDummyIB.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi4{voxelDummyTexels.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi6{globals[s].buffer, 0, sizeof(Uniform)};
            VkDescriptorBufferInfo bi11{voxelDummyLightPages.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi39{voxelWorld->uniformBuf[s].buffer, 0, sizeof(VoxelUniforms)};
            VkDescriptorBufferInfo bi40{voxelWorld->directoryBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi41{voxelWorld->brickBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi42{voxelWorld->matDataBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi43{voxelWorld->paletteBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi47{voxelWorld->horizonBaseBuf.buffer, 0, VK_WHOLE_SIZE};
            VkDescriptorBufferInfo bi48{voxelWorld->horizonMipBuf.buffer, 0, VK_WHOLE_SIZE};

            VkDescriptorImageInfo ii5{nearest, sunMap.view, sample};
            VkDescriptorImageInfo ii7{linear, opaqueColor.view, sample};
            VkDescriptorImageInfo ii8{nearest, opaqueDepth.view, sample};
            VkDescriptorImageInfo ii9{linear, cube.view, sample};
            VkDescriptorImageInfo ii10{linear, opaqueColor.view, sample};
            VkDescriptorImageInfo ii12{VK_NULL_HANDLE, visibility.view, sample};
            VkDescriptorImageInfo ii14{VK_NULL_HANDLE, incident.view, sample};
            VkDescriptorImageInfo ii44{VK_NULL_HANDLE, voxelSurface.view, sample};
            VkDescriptorImageInfo ii45{VK_NULL_HANDLE, voxelPrepass.view, VK_IMAGE_LAYOUT_GENERAL};
            VkDescriptorImageInfo ii46{VK_NULL_HANDLE, voxelPrepass.view, sample};
            VkDescriptorImageInfo ii28{VK_NULL_HANDLE, rayGuide.view, VK_IMAGE_LAYOUT_GENERAL};

            auto wb = [&](uint32_t bind, VkDescriptorType type, const VkDescriptorBufferInfo *info) {
                VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w.dstSet = sets[s];
                w.dstBinding = bind;
                w.descriptorCount = 1;
                w.descriptorType = type;
                w.pBufferInfo = info;
                return w;
            };
            auto wi = [&](uint32_t bind, VkDescriptorType type, const VkDescriptorImageInfo *info) {
                VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
                w.dstSet = sets[s];
                w.dstBinding = bind;
                w.descriptorCount = 1;
                w.descriptorType = type;
                w.pImageInfo = info;
                return w;
            };
            std::vector<VkWriteDescriptorSet> writes = {
                wb(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi0),
                wb(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi1),
                wb(2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi2),
                wb(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi4),
                wi(5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii5),
                wb(6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &bi6),
                wi(7, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii7),
                wi(8, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii8),
                wi(9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii9),
                wi(10, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii10),
                wb(11, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &bi11),
                wi(12, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii12),
                wi(14, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii14),
                wb(39, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &bi39),
                wb(40, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi40),
                wb(41, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi41),
                wb(42, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi42),
                wb(43, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi43),
                wi(44, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii44),
                wi(45, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii45),
                wi(46, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii46),
                wb(47, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi47),
                wb(48, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi48),
                wb(49, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, &bi0),
            };
            if (wantCoherent)
                writes.push_back(wi(28, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii28));
            vkUpdateDescriptorSets(ctx.device, uint32_t(writes.size()), writes.data(), 0, nullptr);
            for (auto &w : writes)
                w.dstSet = spareVoxelSets[s];
            vkUpdateDescriptorSets(ctx.device, uint32_t(writes.size()), writes.data(), 0, nullptr);
        }

        // Pipelines
        createCompute(voxelPrepassPipe, spv::csVoxelPrepass);
        createVoxelPrimaryPipeline();
        const auto targetFormat = config.temporal ? hdrFormat : colorFormat;
        std::span<const uint32_t> defFrag =
            rt ? std::span<const uint32_t>(spv::fsDeferredRTVoxels)
               : std::span<const uint32_t>(spv::fsDeferredVoxels);
        graphics(ctx, opaque, layout, targetFormat, {spv::vsFull, "vsFull"}, {defFrag, "fsDeferred"}, false,
                 nullptr, false, true);
        if (wantCoherent) {
            using Blob = std::span<const uint32_t>;
            if (config.flags & VERA_SPARSE_RT) {
                createCompute(coherentPass,
                              voxelLit ? Blob(spv::csSparseLightsTraceVoxels) : Blob(spv::csSparseTraceVoxels));
                createCompute(sparseResolve, voxelLit ? Blob(spv::csSparseLightsResolveVoxels)
                                                      : Blob(spv::csSparseResolveVoxels));
            } else {
                Blob full = config.temporal ? Blob(spv::csFullVoxelsHDR) : Blob(spv::csFullVoxels);
                if (voxelLit)
                    full = config.temporal ? Blob(spv::csLightsVoxelsHDR) : Blob(spv::csLightsVoxels);
                createCompute(coherentPass, full);
                if (config.flags & VERA_DENOISE_RT)
                    createCompute(denoisePass, spv::denoiseCS);
            }
        }
        if (config.flags & VERA_LIVE_ASSETS)
            setupMixedPipelines(targetFormat);
        if (voxelLit)
            setLights({});
    }
    // Scenic flyover orbit around the central valley and arch.
    void voxelRoute(float seconds, glm::dvec3 &eye, glm::dvec3 &target) const {
        const glm::dvec3 baseEye(voxelWorld->cpu.defaultEye);
        const glm::dvec3 baseTarget(voxelWorld->cpu.defaultTarget);
        const double angle = double(seconds) * 0.14;
        const double ca = std::cos(angle), sa = std::sin(angle);
        const glm::dvec3 rel = baseEye - baseTarget;
        eye = baseTarget + glm::dvec3(rel.x * ca - rel.z * sa, rel.y + std::sin(double(seconds) * 0.25) * 2.5,
                                      rel.x * sa + rel.z * ca);
        target = baseTarget;
    }
    // Called only for a free frame slot. Switch to the terrain-only descriptors
    // before retiring the last mesh so future submissions never retain its TLAS.
    void bindVoxelMesh(VkCommandBuffer cmd, uint32_t slot, const Ptr &mesh) {
        if (slots[slot] == mesh)
            return;
        if (bool(mesh) != bool(slots[slot]))
            std::swap(sets[slot], spareVoxelSets[slot]);
        if (!mesh) {
            slots[slot].reset();
            return;
        }
        VkDescriptorBufferInfo buffers[] = {
            {mesh->materials.buffer, 0, VK_WHOLE_SIZE},
            {mesh->vb.buffer, 0, VK_WHOLE_SIZE},
            {mesh->ib.buffer, 0, VK_WHOLE_SIZE},
            {mesh->texture->buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet writes[5]{};
        constexpr uint32_t bindings[] = {0, 1, 2, 4};
        uint32_t count = 0;
        for (auto binding : bindings) {
            auto &w = writes[count];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = sets[slot];
            w.dstBinding = binding;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.descriptorCount = 1;
            w.pBufferInfo = &buffers[count++];
        }
        VkAccelerationStructureKHR tlas{};
        VkWriteDescriptorSetAccelerationStructureKHR as{
            VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, nullptr, 1, &tlas};
        if (rt) {
            if (mesh->pending) {
                mesh->rays->record(cmd, false);
                mesh->pending = false;
            }
            tlas = mesh->rays->tlas();
            auto &w = writes[count++];
            w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            w.dstSet = sets[slot];
            w.dstBinding = 3;
            w.descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
            w.descriptorCount = 1;
            w.pNext = &as;
        }
        vkUpdateDescriptorSets(ctx.device, count, writes, 0, nullptr);
        slots[slot] = mesh;
    }
    void renderVoxels(VkCommandBuffer cmd, VkQueryPool queries, uint32_t slot, Image &color, Image &depth,
                      Image &output, const VeraFrame &f, VeraMetrics &metrics, double gpu, double traceMs,
                      VkImageView motion) {
        auto stamp = [&](uint32_t id) {
#if VERA_OPT_TIMESTAMPS
            (void)queries;
            (void)id;
#else
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, queries, id);
#endif
        };
        if (!voxelDummyReady) {
            sunMap.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            opaqueColor.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            opaqueDepth.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            incident.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            cube.move(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            if (!voxelPrepassEnabled)
                voxelPrepass.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            voxelDummyReady = true;
        }
        glm::dvec3 pos64, target64;
        if (f.manual_camera) {
            if (f.has_camera64) {
                pos64 = glm::dvec3(f.eye64[0], f.eye64[1], f.eye64[2]);
                target64 = glm::dvec3(f.target64[0], f.target64[1], f.target64[2]);
            } else {
                pos64 = glm::dvec3(f.eye[0], f.eye[1], f.eye[2]);
                target64 = glm::dvec3(f.target[0], f.target[1], f.target[2]);
            }
        } else {
            voxelRoute(f.seconds, pos64, target64);
        }
        const glm::dvec3 dir64 = glm::normalize(target64 - pos64);
        require(std::isfinite(dir64.x + dir64.y + dir64.z), "invalid camera");
        updateLive(f, gpu, vec3(pos64));
        const bool mixed = liveBatch && !liveBatch->scene->indices.empty();
        const bool alone = liveAlone;
        const bool changed = previousMesh.lock() != liveBatch;
        const bool switched = alone != previousAlone;
        bindVoxelMesh(cmd, slot, mixed ? liveBatch : nullptr);
        previousMesh = liveBatch;
        previousAlone = alone;
        // A pose edit invalidates image history, but leaves frame-budget
        // estimates and the terrain streaming window intact.
        const bool cut = !frame || f.camera_cut || voxelGeneratorDirty || lightsChanged || switched ||
                         glm::distance(pos64, lastPos64) > 25.0;
        voxelGeneratorDirty = false;
        lightsChanged = false;

        // Camera-relative floating-origin projection: camera sits at (0,0,0) in render space,
        // eliminating float32 translation precision loss at arbitrarily large world coordinates.
        constexpr float fovDeg = 68.f;
        constexpr float voxelFarPlane = 1200.f;
        const float projectionFar = voxelHorizonEnabled ? 35000.f : voxelFarPlane;
        auto proj64 = glm::perspectiveRH_ZO(glm::radians(double(fovDeg)),
                                            double(config.width) / double(config.height), 0.06, double(projectionFar));
        proj64[1][1] *= -1.0;
        const glm::dvec3 up64 = std::abs(dir64.y) > 0.999 ? glm::dvec3(0.0, 0.0, 1.0) : glm::dvec3(0.0, 1.0, 0.0);
        const glm::dmat4 vp64 = proj64 * glm::lookAtRH(glm::dvec3(0.0), dir64, up64);
        const mat4 vp = mat4(vp64);
        const glm::dvec3 deltaPos64 = cut ? glm::dvec3(0.0) : (pos64 - lastPos64);
        const mat4 prevVPInCur =
            cut ? vp : mat4(previous64 * glm::translate(glm::dmat4(1.0), deltaPos64));
        const auto priorGrid = sampling.active();
        if (sparseResolve.h)
            sampling.update(f.budget_ms, gpu, traceMs, cut);
        const bool jittered = filter && config.jitter;
        Camera cam{jittered ? Reconstruct::jitteredProjection(vp, input, frame) : vp,
                   vec4(0.f, 0.f, 0.f, f.seconds),
                   {packControls(f.effects), frame, input.width, input.height},
                   quality(f, gpu),
                   voxelLit ? lightExtras() : vec4(1.8f, -1.f, 1.65f, 1.f)};
        std::memcpy(metrics.rates, &cam.rates, 16);

        const bool allRays = f.effects == 15 && cam.rates == vec4(1);
        const bool coherent = coherentPass.h && (allRays || sparseResolve.h);
        Uniform u{mat4(1), vec4(0.f, 0.f, 0.f, 32.f), mat4(glm::inverse(glm::dmat4(cam.vp))),
                  vec4(0.f, 1.f, 1.f,
                       coherent && denoisePass.h ? 2.f
                       : filter                  ? 1.f
                                                 : 0.f)};
        if (mixed)
            u.probe = vec4(vec3(pos64), alone ? 0.f : 1.f);
        const glm::vec2 jitterSize{float(input.width), float(input.height)};
        const glm::vec2 curJitter = jittered ? Reconstruct::jitter(frame) / jitterSize : glm::vec2(0);
        const glm::vec2 prevJitter =
            jittered && frame ? Reconstruct::jitter(frame - 1) / jitterSize : glm::vec2(0);
        u.motionJitter = {curJitter.x, curJitter.y, prevJitter.x, prevJitter.y};
        if (sparseResolve.h) {
            const auto grid = sampling.active();
            const auto phase = grid.offset(frame);
            const auto priorPhase = priorGrid.offset(frame - 1);
            u.indirect.y = float(grid.step.width);
            u.indirect.z = float(grid.step.height);
            u.reuse = {uint32_t(!cut && !changed && !motion), rayGuide.extent.height / (voxelLit ? 6 : 2),
                       priorGrid.step.width, priorGrid.step.height};
            u.sparseExtents = {grid.extent.width, grid.extent.height, priorGrid.extent.width,
                               priorGrid.extent.height};
            u.sparseOffsets = {phase.x, phase.y, priorPhase.x, priorPhase.y};
            if (u.reuse.x)
                u.previousJitteredVP =
                    config.jitter ? Reconstruct::jitteredProjection(prevVPInCur, input, frame - 1) : prevVPInCur;
        }
        std::memcpy(globals[slot].mapped, &u, sizeof(u));
        const float pixelAngle = 2.0f * std::tan(glm::radians(fovDeg * 0.5f)) / float(input.height);
        if (!alone)
            voxelWorld->updateStreaming(ctx, cmd, slot, pos64, cut);
        voxelWorld->uploadPaletteIfDirty(cmd, slot);
        const uint32_t lodFadeFlags = voxelLodFadeEnabled ? (1u | (config.temporal ? 2u : 0u)) : 0u;
        if (voxelLit) {
            const vec3 shift(pos64 - lightAnchor);
            std::memcpy(voxelWorld->cpu.uniforms.lightShift, &shift, sizeof(shift));
            // Each slot keeps the grid it was recorded with until it is reused.
            lightSlots[slot] = lightGrid;
            VkDescriptorBufferInfo grid{lightGrid->buffer, 0, lightGrid->size};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = sets[slot];
            w.dstBinding = 20;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            w.pBufferInfo = &grid;
            vkUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
        }
        voxelWorld->updateUniforms(slot, pixelAngle, 1.0f, voxelFarPlane, pos64, voxelPrepassEnabled,
                                   voxelHorizonEnabled, lodFadeFlags);

        if (coherent) {
            VkDescriptorImageInfo ii17{VK_NULL_HANDLE, color.view, VK_IMAGE_LAYOUT_GENERAL};
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = sets[slot];
            w.dstBinding = 17;
            w.descriptorCount = 1;
            w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
            w.pImageInfo = &ii17;
            vkUpdateDescriptorSets(ctx.device, 1, &w, 0, nullptr);
        }

        stamp(1);
        // 1/4-res conservative depth (beam) prepass
        if (voxelPrepassEnabled && !alone) {
            voxelPrepass.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, voxelPrepassPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computeLayout, 0, 1, &sets[slot], 0,
                                    nullptr);
            vkCmdPushConstants(cmd, computeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cam), &cam);
            vkCmdDispatch(cmd, (voxelPrepass.extent.width + 7u) / 8u, (voxelPrepass.extent.height + 7u) / 8u, 1);
            voxelPrepass.barrier(cmd, VK_IMAGE_LAYOUT_GENERAL, sample);
        }
        stamp(2);

        // Primary voxel raycast pass -> visibility (R32_UINT) + voxelSurface (RGBA32UI) + depth (D32F)
        visibility.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, colorAttachment);
        voxelSurface.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, colorAttachment);
        depth.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, depthAttachment);
        VkRenderingAttachmentInfo ca[2]{};
        ca[0].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        ca[0].imageView = visibility.view;
        ca[0].imageLayout = colorAttachment;
        ca[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        ca[0].clearValue.color.uint32[0] = ~0u;
        ca[1].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        ca[1].imageView = voxelSurface.view;
        ca[1].imageLayout = colorAttachment;
        ca[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        ca[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingAttachmentInfo da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        da.imageView = depth.view;
        da.imageLayout = depthAttachment;
        da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        da.clearValue.depthStencil = {1.0f, 0};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea.extent = input;
        ri.layerCount = 1;
        ri.colorAttachmentCount = 2;
        ri.pColorAttachments = ca;
        ri.pDepthAttachment = &da;
        vkCmdBeginRendering(cmd, &ri);
        if (!alone) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, voxelPrimaryPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[slot], 0, nullptr);
            vkCmdPushConstants(cmd, layout, stages, 0, sizeof(cam), &cam);
            viewport(cmd, input);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
        vkCmdEndRendering(cmd);
        if (mixed) {
            // Preserve the terrain hit. Only a nearer, covered triangle can
            // replace it, and its primitive ID addresses the same IB as RT.
            visibility.barrier(cmd, colorAttachment, colorAttachment);
            depth.barrier(cmd, depthAttachment, depthAttachment);
            loadPass(cmd, visibility, depth);
            VkDeviceSize offset = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &liveBatch->vb.buffer.h, &offset);
            vkCmdBindIndexBuffer(cmd, liveBatch->ib.buffer, 0, VK_INDEX_TYPE_UINT32);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, visibilityPipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[slot], 0, nullptr);
            vkCmdPushConstants(cmd, layout, stages, 0, sizeof(cam), &cam);
            viewport(cmd, input);
            vkCmdDrawIndexed(cmd, uint32_t(liveBatch->scene->indices.size()), 1, 0, 0, 0);
            vkCmdEndRendering(cmd);
        }
        visibility.barrier(cmd, colorAttachment, sample);
        voxelSurface.barrier(cmd, colorAttachment, sample);
        stamp(3);

        if (coherent) {
            shadeCoherent(cmd, slot, cam, color,
                          sparseResolve.h && f.budget_ms > 0 ? queries : VK_NULL_HANDLE, mixed);
        } else {
            depth.barrier(cmd, depthAttachment, depthAttachment);
            color.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, colorAttachment);
            VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            a.imageView = color.view;
            a.imageLayout = colorAttachment;
            a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            a.clearValue.color = skyClear(true, bool(filter));
            VkRenderingAttachmentInfo z{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            z.imageView = depth.view;
            z.imageLayout = depthAttachment;
            z.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            z.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            VkRenderingInfo dri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            dri.layerCount = 1;
            dri.renderArea.extent = input;
            dri.colorAttachmentCount = 1;
            dri.pColorAttachments = &a;
            dri.pDepthAttachment = &z;
            vkCmdBeginRendering(cmd, &dri);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, mixed ? mixedOpaque.h : opaque.h);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[slot], 0,
                                    nullptr);
            vkCmdPushConstants(cmd, layout, stages, 0, sizeof(cam), &cam);
            viewport(cmd, input);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            vkCmdEndRendering(cmd);
        }
        stamp(4);
        stamp(5);
        auto colorLayout = coherent && filter ? VK_IMAGE_LAYOUT_GENERAL : colorAttachment;
        if (filter) {
            color.barrier(cmd, colorLayout, sample);
            depth.barrier(cmd, depthAttachment, sample);
            output.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            filter->record(cmd, slot, color.view, depth.view, output.view, prevVPInCur, vp, frame,
                           config.temporal - 1, cut || changed || lastMask != f.effects, config.jitter, motion,
                           coherent && (denoisePass.h || sparseResolve.h));
        }
        stamp(6);

        metrics.revision = mixed ? liveBatch->scene->revision : 1;
        metrics.missing_pages = 0;
        metrics.vram_bytes = voxelWorld->vramBytes +
                             uint64_t(input.width) * input.height * (4 + 16) +
                             uint64_t(voxelPrepass.extent.width) * voxelPrepass.extent.height * 4 + guideBytes +
                             gridBytes();
        metrics.ray_bytes = 0;
        for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i) {
            const auto &mesh = slots[i];
            if (!mesh || std::find(slots, slots + i, mesh) != slots + i)
                continue;
            metrics.vram_bytes += mesh->bytes();
            if (mesh->rays)
                metrics.ray_bytes += mesh->rays->allocatedBytes();
        }
        lastTime = f.seconds;
        lastPos64 = pos64;
        lastPos = vec3(pos64);
        previous64 = vp64;
        previous = vp;
        lastMask = f.effects;
        frame++;
    }
    void render(VkCommandBuffer cmd, VkQueryPool queries, uint32_t slot, Image &color, Image &depth,
                Image &output, const VeraFrame &f, VeraMetrics &metrics, double gpu, double traceMs,
                VkImageView motion) {
        if (voxelWorld) {
            renderVoxels(cmd, queries, slot, color, depth, output, f, metrics, gpu, traceMs, motion);
            return;
        }
        require(!hasActors() || f.path == VERA_INDEXED,
                "skinned actors are currently supported only by the indexed raster path");
        auto stamp = [&](uint32_t id) {
#if VERA_OPT_TIMESTAMPS
            (void)queries;
            (void)id;
#else
            vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, queries, id);
#endif
        };
        auto route = stream->camera(f.seconds);
        auto pos = glm::make_vec3(f.manual_camera ? f.eye : route.eye);
        auto target = glm::make_vec3(f.manual_camera ? f.target : route.target);
        auto dir = glm::normalize(target - pos);
        require(std::isfinite(dir.x + dir.y + dir.z), "invalid camera");
        bool cut = !frame || f.camera_cut || glm::distance(pos, lastPos) > 25.f;
        auto velocity = (!cut && f.seconds > lastTime) ? (pos - lastPos) / (f.seconds - lastTime) : vec3(0);
        stream->update(pos.x, pos.y, pos.z, velocity.x, velocity.y, velocity.z);
        updateLive(f, gpu, pos);
        updateResident(slot);
        bool changed = revision != active->scene->revision || lightsChanged;
        lightsChanged = false;
        auto stats = stream->stats();
        metrics.upload_failures = failures + uint32_t(stats.errors);
        metrics.revision = active->scene->revision;
        metrics.environment = route.environment;
        metrics.ram_bytes = stats.ram_bytes;
        metrics.bytes_read = stats.bytes_read;
        metrics.missing_pages =
            active->scene->revision == stats.revision ? stats.fallback_pages : stats.desired_pages;
        metrics.vram_bytes = coarse->bytes() + (spare ? spare->size : 0);
        if (reservoirs)
            metrics.vram_bytes += reservoirs->bytes();
        if (directHistory)
            metrics.vram_bytes += directHistory->bytes();
        metrics.vram_bytes += resolvedDI.size + raygen.sbt.size + extraBytes + guideBytes;
        if (hasActors())
            metrics.vram_bytes += actorGpuBytes;
        if (actorRays)
            metrics.vram_bytes += actorRays->allocatedBytes();
        if (motionVectors)
            metrics.vram_bytes += uint64_t(input.width) * input.height * 16;
        if (lightGrid) {
            lightSlots[slot].reset();
            metrics.vram_bytes += gridBytes();
        }
        if (texArray) {
            metrics.vram_bytes += texArray->bytes + active->hitRecords->size;
            texArray->record(cmd, active->texture->buffer, resolvedDI.size != 0);
            if (active->cutouts && active->pending)
                active->cutouts->layers->record(cmd, active->cutouts->upload->buffer);
        }
#if VERA_HAS_HITCOMPACT
        if (rt && active->rays && !active->pending)
            active->rays->tryCompact(cmd, slot);
#endif
        metrics.ray_bytes = rt ? ((coarse->rays ? coarse->rays->allocatedBytes() : 0) +
                                  (actorRays ? actorRays->allocatedBytes() : 0))
                               : 0;
        for (unsigned i = 0; i < VERA_IN_FLIGHT; i++) {
            auto &ptr = slots[i];
            if (!ptr || ptr == coarse || std::find(slots, slots + i, ptr) != slots + i)
                continue;
            metrics.vram_bytes += ptr->bytes();
            if (rt && ptr->rays)
                metrics.ray_bytes += ptr->rays->allocatedBytes();
        }
        if (rt && active->pending) {
            if (active->rays)
                active->rays->record(cmd, resolvedDI.size != 0);
            active->pending = false;
        }
        auto projection =
            glm::perspectiveRH_ZO(glm::radians(68.f), float(config.width) / config.height, .06f, 1000.f);
        projection[1][1] *= -1;
        mat4 vp =
            projection * glm::lookAtRH(pos, target, std::abs(dir.y) > .999 ? vec3(0, 0, 1) : vec3(0, 1, 0));
        const auto priorGrid = sampling.active();
        if (sparseResolve.h)
            sampling.update(f.budget_ms, gpu, traceMs, cut || (changed && !liveBatch));
        Camera cam{filter && config.jitter ? Reconstruct::jitteredProjection(vp, input, frame) : vp,
                   vec4(pos, f.seconds),
                   {packControls(f.effects), frame, input.width, input.height},
                   quality(f, gpu),
                   {}};
        const bool lamps = !(config.flags & VERA_DAYLIGHT);
        if (lightGrid)
            cam.extras = lightExtras();
        else if (!lamps)
            cam.extras = vec4(1.8f, -1.f, 1.65f, 1.f);
        std::memcpy(metrics.rates, &cam.rates, 16);
        // vera_actor_reset_history requests a one-frame history drop.
        const bool actorReset = (actorMotionReset || actorResetPending) && hasActors() && config.temporal;
        actorResetPending = false;
        const bool internalMotionActive = filter && motionVectors && !motion && !actorReset;
        const bool reuseOk = hasActors() ? internalMotionActive : (!sparseResolve.h || !motion);
        VkImageView internalMotion = VK_NULL_HANDLE;
        bool motionComputed = false;
        if (hasActors() && !internalMotionActive && !motionReady) {
            motionImage.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            motionReady = true;
        }
        // The sparse resolve supplies all four terms without the probe/gather passes.
        const bool allRays = f.effects == 15 && cam.rates == vec4(1);
        const bool coherent = coherentPass.h && (allRays || sparseResolve.h);
#if !VERA_AUTO_MESHLETS && (VERA_OPT_CLAS || VERA_OPT_HITORDER || VERA_SHORT_CANDIDATE)
        require(coherent && lightGrid, "Meshlet trial requires the full-rate night compute kernel");
#endif
        const bool full = coherent || (fullDay.h && active->simple && allRays);
        // Full-rate daylight has no probe consumers. Remember invalidations
        // across a switch back to raster or partial rays. Prewarm for adaptive.
        probeDirty |= changed || cut || glm::distance(pos, cube.center) > 10.f;
        const bool doProbe = probeDirty && !sparseResolve.h && (!full || f.budget_ms > 0);
        if (doProbe)
            probeDirty = false;
        bool doShadow = changed || cut || glm::distance(pos, lightCenter) > 15.f;
        if (doProbe)
            cube.center = pos;
        if (doShadow) {
            lightCenter = pos;
            auto center = pos + dir * 22.f;
            auto light = glm::orthoRH_ZO(-85.f, 85.f, -85.f, 85.f, .1f, 380.f);
            light[1][1] *= -1;
            shadowVP =
                light * glm::lookAtRH(center + glm::normalize(vec3(lamps ? .48f : -.48f, .83f, .29f)) * 175.f,
                                      center, vec3(0, 1, 0));
        }
        const bool gatherNeeded = indirectPass.h && !coherent && !allRays;
        Uniform u{shadowVP, vec4(cube.center, 32), glm::inverse(cam.vp),
                  vec4(gatherNeeded ? 1.f : 0.f, incident.extent.width, incident.extent.height,
                       coherent && denoisePass.h ? 2.f
                       : filter                  ? 1.f
                                                 : 0.f)};
        u.motion = {uint32_t(internalMotionActive), std::bit_cast<uint32_t>(projection[2][2]),
                    std::bit_cast<uint32_t>(projection[3][2]), 0u};
        const bool jittered = filter && config.jitter;
        const glm::vec2 jitterSize{float(input.width), float(input.height)};
        const glm::vec2 curJitter = jittered ? Reconstruct::jitter(frame) / jitterSize : glm::vec2(0);
        const glm::vec2 prevJitter =
            jittered && frame ? Reconstruct::jitter(frame - 1) / jitterSize : glm::vec2(0);
        u.motionJitter = {curJitter.x, curJitter.y, prevJitter.x, prevJitter.y};
        if (sparseResolve.h) {
            const auto grid = sampling.active();
            const auto phase = grid.offset(frame);
            const auto priorPhase = priorGrid.offset(frame - 1);
            u.indirect.y = float(grid.step.width);
            u.indirect.z = float(grid.step.height);
            u.reuse = {uint32_t(!cut && !changed && !doShadow && reuseOk),
                       rayGuide.extent.height / (lightGrid ? 6 : 2),
                       priorGrid.step.width, priorGrid.step.height};
            u.sparseExtents = {grid.extent.width, grid.extent.height, priorGrid.extent.width,
                               priorGrid.extent.height};
            u.sparseOffsets = {phase.x, phase.y, priorPhase.x, priorPhase.y};
            if (u.reuse.x)
                u.previousJitteredVP =
                    config.jitter ? Reconstruct::jitteredProjection(previous, input, frame - 1) : previous;
        }
        if (auto *history = directHistory ? directHistory.get() : reservoirs.get()) {
            u.previousJitteredVP = history->previousVP;
            u.previousScreenToWorld = history->screenToWorld;
            u.reuse.x = coherent && history->valid && !cut && !changed && !doShadow &&
                        lastMask == f.effects && reuseOk;
            history->valid = coherent;
            history->previousVP = cam.vp;
            // Reconstruct from linear clip W to avoid subtracting two nearly
            // equal depth values at large distances. Preserve projection jitter.
            auto screen = cam.vp;
            for (int i = 0; i < 4; ++i) {
                screen[i][2] = cam.vp[i][3];
                screen[i][3] = float(i == 3);
            }
            history->screenToWorld = glm::inverse(screen);
        }
        if (!gatherNeeded && !incidentReady) {
            incident.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, sample);
            incidentReady = true;
        }
        std::memcpy(globals[slot].mapped, &u, sizeof(u));
        if (hasActors()) {
            actorCurrent = uint32_t(actorFrame % actorOutputCount);
            actorPrevious = uint32_t((actorFrame + actorOutputCount - 1) % actorOutputCount);
            actorHasPrevious = actorFrame > 0;
        }
        updateActorPose(slot, f.seconds);
        updateSet(slot, depth, color);
        atlas->bind(slot, sets[slot]);
        deformActors(cmd, slot);
        if (hasActors())
            ++actorFrame;
        if (rt && actorRays) {
            const auto staticInstances = active->rays
                                             ? active->rays->instances()
                                             : std::span<const VkAccelerationStructureInstanceKHR>{};
            std::vector<uint8_t> hidden;
            if (liveAlone)
                hidden.resize(actorVisible.size());
            actorRays->record(cmd, slot, actorOutput[actorCurrent].buffer, staticInstances,
                              liveAlone ? hidden : actorVisible);
        }
        stamp(1);
        atlas->record(cmd, slot, sets[slot], active->vb.buffer, active->ib.buffer, *active->scene, pos, dir,
                      active->atlasData, lamps);
        if (active->cull)
            active->cull->record(cmd, cam.vp, slot, depth.view);
        if (doShadow) {
            beginPass(cmd, nullptr, sunMap);
            draw(cmd, slot, shadow, shadowSize, cam);
            sunMap.barrier(cmd, depthAttachment, sample);
        }
        if (doProbe)
            updateCube(cmd, slot, cam);
        stamp(2);
        if (pre.h || visibilityPipe.h) {
            if (visibilityPipe.h) {
                beginPass(cmd, &visibility, depth);
                draw(cmd, slot, visibilityPipe, input, cam, true);
#if VERA_OPT_HIZ
                if (active->cull && active->cull->hierarchical()) {
                    depth.barrier(cmd, depthAttachment, sample);
                    active->cull->retest(cmd, cam.vp, slot);
                    depth.barrier(cmd, sample, depthAttachment);
                    visibility.barrier(cmd, colorAttachment, colorAttachment);
                    loadPass(cmd, visibility, depth);
                    draw(cmd, slot, visibilityPipe, input, cam, true);
                }
#endif
                visibility.barrier(cmd, colorAttachment, sample);
            } else {
                beginPass(cmd, nullptr, depth);
                draw(cmd, slot, pre, input, cam, true);
            }
            stamp(3);
            if (coherent && internalMotionActive) {
                recordActorMotion(cmd, slot, cam, vp);
                motionComputed = true;
                internalMotion = motionImage.view;
            }
            if (coherent) {
                shadeCoherent(cmd, slot, cam, color,
                              sparseResolve.h && f.budget_ms > 0 ? queries : VK_NULL_HANDLE);
            } else {
                if (gatherNeeded)
                    gather(cmd, slot, cam, depth);
                else
                    depth.barrier(cmd, depthAttachment, depthAttachment);
                color.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, colorAttachment);
                VkRenderingAttachmentInfo a{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                a.imageView = color.view;
                a.imageLayout = colorAttachment;
                a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                a.clearValue.color = skyClear(!lamps, bool(filter));
                if (lightGrid && !daylight) {
                    // The night backdrop of the compute kernels, at mid elevation.
                    const float night[3] = {.05f, .08f, .16f};
                    for (int i = 0; i < 3; ++i) {
                        const float x = std::pow(night[i], 2.2f);
                        a.clearValue.color.float32[i] = filter ? x / (1.f - x) : night[i];
                    }
                }
                auto z = a;
                z.imageView = depth.view;
                z.imageLayout = depthAttachment;
                z.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                ri.layerCount = 1;
                ri.renderArea.extent = input;
                ri.pColorAttachments = &a;
                ri.colorAttachmentCount = 1;
                ri.pDepthAttachment = &z;
                vkCmdBeginRendering(cmd, &ri);
            }
        } else {
            stamp(3);
            beginPass(cmd, &color, depth, !lamps);
        }
        if (!coherent)
            draw(cmd, slot, full ? fullDay : opaque, input, cam, true);
        stamp(4);
        auto colorLayout = coherent && filter ? VK_IMAGE_LAYOUT_GENERAL : colorAttachment;
        if (active->glassIB.size || actorGlassIndices) {
            if (colorLayout != colorAttachment) {
                color.barrier(cmd, colorLayout, colorAttachment);
                colorLayout = colorAttachment;
            }
            copyAttachment(cmd, color, opaqueColor, colorAttachment);
            copyAttachment(cmd, depth, opaqueDepth, depthAttachment);
            loadPass(cmd, color, depth);
            draw(cmd, slot, glass, input, cam, true);
        }
        stamp(5);
        if (internalMotionActive && !motionComputed) {
            if (!visibilityPipe.h) {
                visibility.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, colorAttachment);
                VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                ca.imageView = visibility.view;
                ca.imageLayout = colorAttachment;
                ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                ca.clearValue.color.uint32[0] = 0;
                VkRenderingAttachmentInfo da = ca;
                da.imageView = depth.view;
                da.imageLayout = depthAttachment;
                da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                da.clearValue = {};
                VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
                ri.renderArea.extent = input;
                ri.layerCount = 1;
                ri.colorAttachmentCount = 1;
                ri.pColorAttachments = &ca;
                ri.pDepthAttachment = &da;
                vkCmdBeginRendering(cmd, &ri);
                vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &sets[slot], 0,
                                        nullptr);
                vkCmdPushConstants(cmd, layout, stages, 0, sizeof(cam), &cam);
                viewport(cmd, input);
                drawActors(cmd, motionVisibilityPipe, cam, true, false);
                vkCmdEndRendering(cmd);
                visibility.barrier(cmd, colorAttachment, sample);
            }
            recordActorMotion(cmd, slot, cam, vp);
            motionComputed = true;
            internalMotion = motionImage.view;
        }
        if (filter) {
            color.barrier(cmd, colorLayout, sample);
            depth.barrier(cmd, depthAttachment, sample);
            output.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
            filter->record(cmd, slot, color.view, depth.view, output.view, previous, vp, frame,
                           config.temporal - 1,
                           cut || changed || lastMask != f.effects || actorReset, config.jitter,
                           motion ? motion : internalMotion,
                           coherent && (denoisePass.h || sparseResolve.h));
        }
        stamp(6);
        lastTime = f.seconds;
        lastPos = pos;
        previous = vp;
        revision = active->scene->revision;
        lastMask = f.effects;
        frame++;
    }
};
World::World(Context &c, const VeraConfig &cfg, VkExtent2D in, VkExtent2D out)
    : impl(std::make_unique<Impl>(c, cfg, in, out)) {
    if (impl->coarse)
        impl->baseBytes = impl->sceneBytes() + impl->actorGpuBytes +
                          (impl->coarse->rays ? impl->coarse->rays->allocatedBytes() : 0);
    else if (impl->voxelWorld)
        impl->baseBytes = impl->voxelWorld->vramBytes + impl->guideBytes +
                          uint64_t(in.width) * in.height * 20 +
                          uint64_t(impl->voxelPrepass.extent.width) * impl->voxelPrepass.extent.height * 4;
    impl->live.init(cfg, c.props.limits.maxStorageBufferRange,
        [w = impl.get()](const std::vector<LiveMesh> &meshes, bool alone, uint64_t ticket) {
            return w->buildLive(meshes, alone, ticket);
        });
}
LiveAssets &World::live() { return impl->live; }
World::~World() = default;
void World::releaseBuildInputs(uint32_t slot) noexcept {
    auto &batch = impl->slots[slot];
    if (batch && batch->rays && !batch->pending) {
        batch->rays->releaseBuildInputs(slot);
        if (batch->cutouts)
            batch->cutouts->upload.reset();
    }
}
VeraFullRateGI World::fullRateGI() const {
    if (!impl->rt || impl->sparseResolve.h)
        return VERA_GI_NONE;
    if (!impl->coherentPass.h)
        return VERA_GI_FRAGMENT;
    if (impl->reservoirs)
        return (impl->config.flags & VERA_RESTIR_FAST) ? VERA_GI_FAST : VERA_GI_RESTIR;
    return (impl->config.flags & VERA_INDEPENDENT_AO) ? VERA_GI_INDEPENDENT : VERA_GI_SHARED;
}
void World::setRestirDI(bool enabled) {
    if (enabled != impl->reuseDirect) {
        impl->reuseDirect = enabled;
        impl->lightsChanged = true;
    }
}
void World::setRTQuality(const uint32_t quality[4]) {
    for (int i = 0; i < 4; ++i)
        impl->rtQuality[i] = quality[i];
}
void World::getRTQuality(uint32_t quality[4]) const noexcept {
    for (int i = 0; i < 4; ++i)
        quality[i] = impl->rtQuality[i];
}
void World::setPointLights(std::span<const VeraPointLight> lights) { impl->setLights(lights); }
void World::setDaylight(bool enabled) {
    require(impl->lightGrid != nullptr, "daylight control needs a point-light renderer");
    if (impl->daylight != enabled) {
        impl->daylight = enabled;
        impl->lightsChanged = true;
    }
}
VeraCamera World::routeCamera(float seconds) const {
    require(std::isfinite(seconds), "invalid route time");
    VeraCamera c{};
    std::snprintf(c.name, sizeof(c.name), "route");
    c.up[1] = 1;
    c.vertical_fov = 68;
    c.near_plane = .06f;
    if (impl->voxelWorld) {
        glm::dvec3 eye, target;
        impl->voxelRoute(seconds, eye, target);
        for (int i = 0; i < 3; ++i) {
            c.eye[i] = float(eye[i]);
            c.target[i] = float(target[i]);
        }
        c.far_plane = impl->voxelHorizonEnabled ? 35000.f : 1200.f;
    } else {
        const auto route = impl->stream->camera(seconds);
        std::copy_n(route.eye, 3, c.eye);
        std::copy_n(route.target, 3, c.target);
        c.far_plane = 1000;
    }
    return c;
}
void World::setVoxelGenerator(const VeraVoxelGenerator *gen) {
    require(impl->voxelWorld != nullptr, "voxel scene required");
    if (gen)
        require(gen->eval_column != nullptr, "VeraVoxelGenerator.eval_column must not be NULL");
    require(impl->voxelWorld->setGenerator(gen), "voxel streaming is not enabled on this scene");
    impl->voxelGeneratorDirty = true;
}
void World::rebuildVoxelWorld() {
    require(impl->voxelWorld != nullptr, "voxel scene required");
    impl->voxelWorld->requestRebuild();
    impl->voxelGeneratorDirty = true;
}
void World::setVoxelPalette(const VeraVoxelMaterial *materials, uint32_t count) {
    require(impl->voxelWorld != nullptr, "voxel scene required");
    impl->voxelWorld->setPalette(materials, count);
    impl->voxelGeneratorDirty = true;
}
uint32_t World::getVoxelPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) const noexcept {
    if (!impl->voxelWorld)
        return VoxelWorldGPU::getDefaultPalette(outMaterials, maxCount);
    return impl->voxelWorld->getPalette(outMaterials, maxCount);
}
uint32_t World::defaultVoxelPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) noexcept {
    return VoxelWorldGPU::getDefaultPalette(outMaterials, maxCount);
}
uint32_t World::actorCount() const noexcept { return impl->hasActors() ? uint32_t(impl->actorSet->list.size()) : 0; }
VeraActorInfo World::actorInfo(uint32_t actor) const {
    require(actor < actorCount(), "Invalid actor index");
    const auto &a = impl->actorSet->list[actor];
    VeraActorInfo info{};
    const size_t n = std::min(a.name.size(), sizeof(info.name) - 1);
    std::memcpy(info.name, a.name.data(), n);
    info.name[n] = 0;
    info.joint_count = uint32_t(a.joint_nodes.size());
    info.target_count = uint32_t(a.targets.size());
    info.clip_count = uint32_t(a.clips.size());
    return info;
}
void World::playActor(uint32_t actor, uint32_t clip, float startSeconds, uint32_t loop) {
    require(actor < actorCount(), "Invalid actor index");
    const auto &a = impl->actorSet->list[actor];
    require(clip == VERA_ACTOR_CLIP_NONE || clip < a.clips.size(), "Invalid actor clip");
    require(std::isfinite(startSeconds), "Invalid actor start time");
    require(loop <= 1, "Invalid actor loop flag");
    auto &host = impl->actorHost[actor];
    host.clip = clip == VERA_ACTOR_CLIP_NONE ? -1 : int(clip);
    host.start = startSeconds;
    host.loop = loop;
    Impl::clipSpan(a, host);
    host.hostJoints = host.hostWeights = false;
    host.joints.clear();
    host.weights.clear();
}
void World::setActorJoints(uint32_t actor, const float *matrices4x4, uint32_t count) {
    require(actor < actorCount(), "Invalid actor index");
    const auto &a = impl->actorSet->list[actor];
    require(count == a.joint_nodes.size() && count == a.inverse_bind.size(), "Joint count mismatch");
    require(!count || matrices4x4, "Missing actor joint matrices");
    for (size_t i = 0; i < size_t(count) * 16; ++i)
        require(std::isfinite(matrices4x4[i]), "Non-finite actor joint matrix");
    auto pose = assets::skinFromGlobals(a, matrices4x4, count);
    auto &host = impl->actorHost[actor];
    host.joints = std::move(pose.joints);
    host.hostJoints = true;
}
void World::setActorWeights(uint32_t actor, const float *weights, uint32_t count) {
    require(actor < actorCount(), "Invalid actor index");
    const auto &a = impl->actorSet->list[actor];
    require(count == a.targets.size(), "Morph weight count mismatch");
    require(!count || weights, "Missing actor morph weights");
    for (size_t i = 0; i < count; ++i)
        require(std::isfinite(weights[i]), "Non-finite actor morph weight");
    auto &host = impl->actorHost[actor];
    host.weights.clear();
    if (count)
        host.weights.assign(weights, weights + count);
    host.hostWeights = true;
}
void World::setActorTransform(uint32_t actor, const float *matrix4x4) {
    require(actor < actorCount(), "Invalid actor index");
    require(matrix4x4, "Missing actor transform");
    for (int i = 0; i < 16; ++i)
        require(std::isfinite(matrix4x4[i]), "Non-finite actor transform");
    require(matrix4x4[12] == 0 && matrix4x4[13] == 0 && matrix4x4[14] == 0 && matrix4x4[15] == 1,
            "Actor transform must be affine with a last row of 0 0 0 1");
    auto &host = impl->actorHost[actor];
    std::memcpy(host.root.data(), matrix4x4, 64);
    static constexpr float identity[16]{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    host.transformed = std::memcmp(matrix4x4, identity, sizeof(identity)) != 0;
}
void World::setActorVisible(uint32_t actor, uint32_t visible) {
    require(actor < actorCount(), "Invalid actor index");
    require(visible <= 1, "Invalid actor visibility flag");
    impl->actorHost[actor].visible = visible != 0;
    impl->actorVisible[actor] = uint8_t(visible);
}
void World::resetActorHistory(uint32_t actor) {
    require(actor < actorCount(), "Invalid actor index");
    impl->actorResetPending = true;
    // A teleport or pose cut also makes BLAS refits degenerate.
    if (impl->actorRays)
        impl->actorRays->requestRebuild();
}
void World::control(bool pause, bool evict) {
    if (!impl->stream)
        return;
    impl->stream->pause(pause);
    if (evict) {
        impl->stream->evict();
        impl->active = impl->coarse;
        impl->discardPending = impl->loading.valid();
    }
}
void World::record(VkCommandBuffer cmd, VkQueryPool q, uint32_t slot, Image &color, Image &depth,
                   Image &output, const VeraFrame &f, VeraMetrics &metrics, double ms, double traceMs,
                   VkImageView motion) {
    impl->render(cmd, q, slot, color, depth, output, f, metrics, ms, traceMs, motion);
}
} // namespace vera
