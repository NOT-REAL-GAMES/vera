#pragma once
#include <vera/vera.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>
namespace vera {
constexpr uint32_t raygenFlags = VERA_RAYGEN | VERA_SER_DIRECTION | VERA_SER_MATERIAL | VERA_SER_BOUNCE |
                                 VERA_SER_VALIDATION | VERA_SER_HITS | VERA_SER_STRATUM | VERA_SER_SURFACE;
using Clock = std::chrono::steady_clock;
inline double ms(Clock::time_point from) {
    return std::chrono::duration<double, std::milli>(Clock::now() - from).count();
}
inline void require(bool cond, const char *msg) {
    if (!cond)
        throw std::runtime_error(msg);
}
inline void check(VkResult r, const char *s) {
    if (r != VK_SUCCESS)
        throw std::runtime_error(std::string(s) + " failed with VkResult " + std::to_string(r));
}
#define VK(call) ::vera::check((call), #call)
template <typename T, auto Free> struct Handle {
    VkDevice d{};
    T h{};
    ~Handle() {
        if (h)
            Free(d, h, nullptr);
    }
    Handle() = default;
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;
    operator T() const { return h; }
    T *put(VkDevice device) {
        d = device;
        return &h;
    }
};
struct Context : VeraBackend {
    bool owned = false;
    bool opacityMicromap = false;
    bool nightProfile = true;
    VkDebugUtilsMessengerEXT debug{};
    std::atomic<uint32_t> errors{};
    VkPhysicalDeviceProperties props{};
    VkPhysicalDeviceMemoryProperties mem{};
    uint32_t timestampBits{};
    Handle<VkPipelineCache, vkDestroyPipelineCache> pipelineCache;
    std::string cacheFile;
    Context() : VeraBackend{} {}
    void init(const VeraConfig &);
    ~Context();
    uint32_t type(uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred = 0);
    template <class T> T fn(const char *name) const {
        auto f = vkGetDeviceProcAddr(device, name);
        require(f != nullptr, name);
        return reinterpret_cast<T>(f);
    }
    void submitOne(const VkSubmitInfo2 &s) const {
        VK(submit ? submit(user, queue, &s) : vkQueueSubmit2(queue, 1, &s, VK_NULL_HANDLE));
    }
};
struct Buffer {
    Handle<VkDeviceMemory, vkFreeMemory> allocation;
    Handle<VkBuffer, vkDestroyBuffer> buffer;
    void *mapped{};
    VkDeviceSize size{};
    void init(Context &, VkDeviceSize, VkBufferUsageFlags, bool host = true, const void *source = nullptr);
    ~Buffer() {
        if (mapped)
            vkUnmapMemory(allocation.d, allocation);
    }
};
struct Image {
    Handle<VkDeviceMemory, vkFreeMemory> allocation;
    Handle<VkImage, vkDestroyImage> image;
    Handle<VkImageView, vkDestroyImageView> view;
    VkFormat format{};
    VkExtent2D extent{};
    bool narrow = false;
    void init(Context &, VkExtent2D, VkFormat, VkImageUsageFlags);
    VkImageAspectFlags aspect() const {
        return format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    }
    void barrier(VkCommandBuffer c, VkImageLayout a, VkImageLayout b) const;
};
void transition(VkCommandBuffer, VkImage, VkImageAspectFlags, VkImageLayout, VkImageLayout);
using Pipeline = Handle<VkPipeline, vkDestroyPipeline>;
using Layout = Handle<VkPipelineLayout, vkDestroyPipelineLayout>;
using SetLayout = Handle<VkDescriptorSetLayout, vkDestroyDescriptorSetLayout>;
using Pool = Handle<VkDescriptorPool, vkDestroyDescriptorPool>;
struct Shader {
    std::span<const uint32_t> bytes;
    const char *name;
};
// Only opt the measured Raphael iGPU into coherent lighting automatically.
// Sparse RT is an explicit opt-in and does not need a fixed subgroup size.
// Point lights exist only in the coherent kernels, so they select it on any GPU.
inline bool isRaphael(const VkPhysicalDeviceProperties &props) {
    return props.vendorID == 0x1002 && props.deviceID == 0x164e;
}
inline bool wantsCoherentRT(const Context &ctx, const VeraConfig &config) {
    constexpr uint32_t required = VERA_ENABLE_RT | VERA_RESIDENT | VERA_DEFERRED | VERA_DAYLIGHT;
    return config.scene && (config.flags & (required | VERA_REFERENCE_RT)) == required &&
           (ctx.props.vendorID == 0x10de || isRaphael(ctx.props) ||
            (config.flags & (VERA_SPARSE_RT | VERA_POINT_LIGHTS | VERA_DENOISE_RT)));
}
constexpr auto colorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr auto hdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr auto depthFormat = VK_FORMAT_D32_SFLOAT;
void graphics(Context &, Pipeline &, VkPipelineLayout, VkFormat, Shader, Shader, bool mesh = false,
              const VkPipelineVertexInputStateCreateInfo *vertex = nullptr, bool equalDepth = false,
              bool fullscreen = false, bool depthless = false);
void viewport(VkCommandBuffer, VkExtent2D, bool counted = false);
inline VkClearColorValue skyClear(bool daylight, bool hdr = false) {
    auto value =
        daylight ? VkClearColorValue{{.63f, .76f, .89f, 1.f}} : VkClearColorValue{{.19f, .36f, .57f, 1.f}};
    if (hdr) {
        for (int i = 0; i < 3; ++i) {
            float x = std::pow(value.float32[i], 2.2f);
            value.float32[i] = x / (1.f - x);
        }
        value.float32[3] = 0.f;
    }
    return value;
}
void beginPass(VkCommandBuffer, Image *color, Image &depth, bool daylight = false, bool probe = false);
struct Grid {
    struct Data {
        Buffer coords, transforms, indices, indirect;
        VkDescriptorSet set{};
    } data[2];
    Context &ctx;
    SetLayout ds;
    Pool pool;
    Layout layout;
    Pipeline pipelines[2];
    // Vertex, mesh, fragment, and the fragment shader linked to the mesh shader.
    VkShaderEXT objects[4]{};
    PFN_vkCmdDrawMeshTasksEXT drawMesh{};
    PFN_vkCmdBindShadersEXT bind{};
    PFN_vkCmdSetVertexInputEXT setVertexInput{};
    PFN_vkCmdSetPolygonModeEXT setPolygonMode{};
    PFN_vkCmdSetRasterizationSamplesEXT setRasterizationSamples{};
    PFN_vkCmdSetSampleMaskEXT setSampleMask{};
    PFN_vkCmdSetAlphaToCoverageEnableEXT setAlphaToCoverageEnable{};
    PFN_vkCmdSetColorBlendEnableEXT setColorBlendEnable{};
    PFN_vkCmdSetColorWriteMaskEXT setColorWriteMask{};
    bool verify{};
    explicit Grid(Context &c) : ctx(c) {}
    void init(bool verify, bool enableObjects);
    ~Grid();
    void draw(VkCommandBuffer, VkExtent2D, const VeraFrame &);
    void dynamic(VkCommandBuffer, VkExtent2D, bool mesh);
};
} // namespace vera
