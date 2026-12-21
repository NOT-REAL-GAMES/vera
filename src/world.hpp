#pragma once
#include "core.hpp"
namespace vera {
class LiveAssets;
class World {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    World(Context &, const VeraConfig &, VkExtent2D input, VkExtent2D out);
    LiveAssets &live();
    ~World();
    void releaseBuildInputs(uint32_t slot) noexcept;
    VeraFullRateGI fullRateGI() const;
    void setRestirDI(bool enabled);
    void setRTQuality(const uint32_t quality[4]);
    void getRTQuality(uint32_t quality[4]) const noexcept;
    void setPointLights(std::span<const VeraPointLight> lights);
    void setDaylight(bool enabled);
    VeraCamera routeCamera(float seconds) const;
    void setVoxelGenerator(const VeraVoxelGenerator *gen);
    void rebuildVoxelWorld();
    void setVoxelPalette(const VeraVoxelMaterial *materials, uint32_t count);
    uint32_t getVoxelPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) const noexcept;
    static uint32_t defaultVoxelPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) noexcept;
    uint32_t actorCount() const noexcept;
    VeraActorInfo actorInfo(uint32_t actor) const;
    void playActor(uint32_t actor, uint32_t clip, float startSeconds, uint32_t loop);
    void setActorJoints(uint32_t actor, const float *matrices4x4, uint32_t count);
    void setActorWeights(uint32_t actor, const float *weights, uint32_t count);
    void setActorTransform(uint32_t actor, const float *matrix4x4);
    void setActorVisible(uint32_t actor, uint32_t visible);
    void resetActorHistory(uint32_t actor);
    void record(VkCommandBuffer, VkQueryPool, uint32_t, Image &, Image &, Image &, const VeraFrame &,
                VeraMetrics &, double, double traceMs, VkImageView motion);
    void control(bool pause, bool evict);
};
} // namespace vera
