#pragma once
#include "core.hpp"
namespace vera {
class World {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    World(Context &, const VeraConfig &, VkExtent2D input, VkExtent2D out);
    ~World();
    void releaseBuildInputs(uint32_t slot) noexcept;
    VeraFullRateGI fullRateGI() const;
    void setRestirDI(bool enabled);
    void setPointLights(std::span<const VeraPointLight> lights);
    void record(VkCommandBuffer, VkQueryPool, uint32_t, Image &, Image &, Image &, const VeraFrame &,
                VeraMetrics &, double, double traceMs, VkImageView motion);
    void control(bool pause, bool evict);
};
} // namespace vera
