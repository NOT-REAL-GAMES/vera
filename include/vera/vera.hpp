#pragma once
#include <vera/vera.h>
#include <array>
#include <stdexcept>
#include <memory>
#include <span>
namespace vera {
class Renderer {
    std::unique_ptr<Vera, decltype(&vera_destroy)> handle{nullptr, vera_destroy};

  public:
    explicit Renderer(const VeraConfig &config = vera_default_config())
        : handle(vera_create(&config), vera_destroy) {
        if (!handle)
            throw std::runtime_error(vera_error());
    }
    Renderer(const VeraConfig &config, const char *cache, const char *camera)
        : handle(vera_create_scene(&config, cache, camera), vera_destroy) {
        if (!handle)
            throw std::runtime_error(vera_error());
    }
    // Load a different scene cache on the same device, without recreating the Vulkan
    // device, swapchain or presentation surface. Waits for in-flight frames first.
    void setScene(const char *cache, const char *camera = nullptr) {
        if (!vera_set_scene(get(), cache, camera))
            throw std::runtime_error(vera_error());
    }
    void submitAsset(uint64_t id, uint64_t revision, const char *pack,
                     const float *matrix = nullptr, bool openAlone = false) {
        if (!vera_asset_submit(get(), id, revision, pack, matrix, openAlone))
            throw std::runtime_error(vera_error());
    }
    VeraAssetStatus assetStatus(uint64_t id) const {
        VeraAssetStatus result{};
        if (!vera_asset_status(get(), id, &result))
            throw std::runtime_error(vera_error());
        return result;
    }
    void commitAsset(uint64_t id) {
        if (!vera_asset_commit(get(), id)) throw std::runtime_error(vera_error());
    }
    void cancelAsset(uint64_t id) {
        if (!vera_asset_cancel(get(), id)) throw std::runtime_error(vera_error());
    }
    void clearAssets() {
        if (!vera_asset_clear(get())) throw std::runtime_error(vera_error());
    }
    void removeAsset(uint64_t id) {
        if (!vera_asset_remove(get(), id)) throw std::runtime_error(vera_error());
    }
    void transformAsset(uint64_t id, std::span<const float, 16> matrix) {
        if (!vera_asset_transform(get(), id, matrix.data())) throw std::runtime_error(vera_error());
    }
    VeraActorInfo assetActorInfo(uint64_t id, uint32_t part) const {
        VeraActorInfo info{};
        if (!vera_asset_actor_info(get(), id, part, &info))
            throw std::runtime_error(vera_error());
        return info;
    }
    void playAssetActor(uint64_t id, uint32_t part, uint32_t clip, bool loop = false) {
        if (!vera_asset_actor_play(get(), id, part, clip, loop))
            throw std::runtime_error(vera_error());
    }
    void transformAssetActor(uint64_t id, uint32_t part, std::span<const float, 16> matrix,
                             bool visible = true) {
        if (!vera_asset_actor_transform(get(), id, part, matrix.data(), visible))
            throw std::runtime_error(vera_error());
    }
    VeraSceneStatus sceneStatus() const {
        VeraSceneStatus result{};
        if (!vera_scene_status(get(), &result))
            throw std::runtime_error(vera_error());
        return result;
    }
    VeraCamera camera(uint32_t index) const {
        VeraCamera result{};
        if (!vera_camera(get(), index, &result))
            throw std::runtime_error(vera_error());
        return result;
    }
    void selectCamera(const char *name) {
        if (!vera_select_camera(get(), name))
            throw std::runtime_error(vera_error());
    }
    uint32_t actorCount() const noexcept { return vera_actor_count(get()); }
    VeraActorInfo actorInfo(uint32_t actor) const {
        VeraActorInfo result{};
        if (!vera_actor_info(get(), actor, &result))
            throw std::runtime_error(vera_error());
        return result;
    }
    void playActor(uint32_t actor, uint32_t clip, float startSeconds = 0.f, bool loop = false) {
        if (!vera_actor_play(get(), actor, clip, startSeconds, loop ? 1u : 0u))
            throw std::runtime_error(vera_error());
    }
    void setActorJoints(uint32_t actor, std::span<const float> matrices4x4) {
        if (matrices4x4.size() % 16)
            throw std::invalid_argument("Joint matrices must be 4x4");
        if (!vera_actor_set_joints(get(), actor, matrices4x4.data(), uint32_t(matrices4x4.size() / 16)))
            throw std::runtime_error(vera_error());
    }
    void setActorWeights(uint32_t actor, std::span<const float> weights) {
        if (!vera_actor_set_weights(get(), actor, weights.data(), uint32_t(weights.size())))
            throw std::runtime_error(vera_error());
    }
    // Clears joint and weight overrides and returns to the rest pose.
    void restActor(uint32_t actor) { playActor(actor, VERA_ACTOR_CLIP_NONE); }
    // Row-major affine 4x4 root transform (see vera_actor_set_transform).
    void setActorTransform(uint32_t actor, std::span<const float, 16> matrix4x4) {
        if (!vera_actor_set_transform(get(), actor, matrix4x4.data()))
            throw std::runtime_error(vera_error());
    }
    void setActorVisible(uint32_t actor, bool visible) {
        if (!vera_actor_set_visible(get(), actor, visible ? 1u : 0u))
            throw std::runtime_error(vera_error());
    }
    void resetActorHistory(uint32_t actor) {
        if (!vera_actor_reset_history(get(), actor))
            throw std::runtime_error(vera_error());
    }
    Vera *get() const noexcept { return handle.get(); }
    VeraBackend backend() const noexcept { return vera_backend(get()); }
    VeraFullRateGI fullRateGI() const noexcept { return vera_full_rate_gi(get()); }
    void setPointLights(std::span<const VeraPointLight> lights) {
        if (lights.size() > 65535)
            throw std::invalid_argument("Too many point lights");
        if (!vera_set_point_lights(get(), lights.data(), uint32_t(lights.size())))
            throw std::runtime_error(vera_error());
    }
    // Night (false) or full sun and sky (true) on a point-light renderer.
    void setDaylight(bool enabled) {
        if (!vera_set_daylight(get(), enabled))
            throw std::runtime_error(vera_error());
    }
    VeraCamera routeCamera(float seconds) const {
        VeraCamera camera{};
        if (!vera_route_camera(get(), seconds, &camera))
            throw std::runtime_error(vera_error());
        return camera;
    }
    void setRestirDI(bool enabled) {
        if (!vera_set_restir_di(get(), enabled))
            throw std::runtime_error(vera_error());
    }
    void setRTQuality(const std::array<uint32_t, 4> &quality) {
        if (!vera_set_rt_quality(get(), quality.data()))
            throw std::runtime_error(vera_error());
    }
    std::array<uint32_t, 4> rtQuality() const noexcept {
        std::array<uint32_t, 4> q{VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM};
        vera_rt_quality(get(), q.data());
        return q;
    }
    void setVoxelGenerator(const VeraVoxelGenerator *gen) {
        if (!vera_set_voxel_generator(get(), gen))
            throw std::runtime_error(vera_error());
    }
    void rebuildVoxelWorld() {
        if (!vera_rebuild_voxel_world(get()))
            throw std::runtime_error(vera_error());
    }
    void setVoxelPalette(std::span<const VeraVoxelMaterial> materials) {
        if (!vera_set_voxel_palette(get(), materials.empty() ? nullptr : materials.data(),
                                    uint32_t(materials.size())))
            throw std::runtime_error(vera_error());
    }
    std::array<VeraVoxelMaterial, VERA_VOXEL_PALETTE_SIZE> voxelPalette() const noexcept {
        std::array<VeraVoxelMaterial, VERA_VOXEL_PALETTE_SIZE> out{};
        vera_get_voxel_palette(get(), out.data(), uint32_t(out.size()));
        return out;
    }
    VeraTicket render(const VeraFrame &frame) {
        VeraTicket t{};
        if (!vera_render(get(), &frame, &t))
            throw std::runtime_error(vera_error());
        return t;
    }
    VeraTicket render(const VeraFrame &frame, VkImageView motion) {
        VeraTicket t{};
        if (!vera_render_with_motion(get(), &frame, motion, &t))
            throw std::runtime_error(vera_error());
        return t;
    }
    VeraMetrics wait(uint64_t value) {
        VeraMetrics m{};
        if (!vera_wait(get(), value, &m))
            throw std::runtime_error(vera_error());
        return m;
    }
};
} // namespace vera
