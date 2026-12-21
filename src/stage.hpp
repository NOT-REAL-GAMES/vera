#pragma once
#include "core.hpp"
#include "stage_cache.hpp"
namespace vera {
class LiveAssets;
class Stage {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    Stage(Context&,const VeraConfig&,VkExtent2D,VkExtent2D,const char*cache,const char*camera);
    LiveAssets &live();
    ~Stage();
    void record(VkCommandBuffer,VkQueryPool,uint32_t,Image&,Image&,Image&,const VeraFrame&,VeraMetrics&,double,double,VkImageView);
    VeraCamera camera(uint32_t) const;
    void select(const char*);
    void control(bool,bool);
    void setRTQuality(const uint32_t quality[4]);
    void getRTQuality(uint32_t quality[4]) const noexcept;
    VeraSceneStatus status() const;
};
}
