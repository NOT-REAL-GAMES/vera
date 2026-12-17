#pragma once

#include "core.hpp"
#include <vera/assets.hpp>

namespace vera {
// Optional resident texture arrays. Base color layers match material IDs so
// divergent ray hits need no indirection. Alpha layers use the compact tile map.
struct TextureArray {
    static constexpr uint32_t side = 1024; // Keep in sync with texture_array.slang.
    static constexpr VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    Handle<VkDeviceMemory, vkFreeMemory> memory;
    Handle<VkImage, vkDestroyImage> image;
    Handle<VkImageView, vkDestroyImageView> view;
    Handle<VkSampler, vkDestroySampler> sampler;
    VkDeviceSize bytes{};

    // available excludes the existing scene buffers. The packed source stays
    // live for detail maps, exact alpha tests and all other texture sizes.
    // Placeholder layer for actor-only packs. Actor materials never sample it.
    static std::unique_ptr<TextureArray> dummy(Context &ctx) {
        return allocate(ctx, VK_FORMAT_R8G8B8A8_SRGB, 1, {}, VkDeviceSize(1) << 30);
    }

    static std::unique_ptr<TextureArray> create(Context &ctx, const assets::Scene &scene,
                                                VkDeviceSize available) {
        auto count = scene.materials.size();
        constexpr VkDeviceSize pixels = VkDeviceSize(side) * side;
        if (!count || count > ctx.props.limits.maxImageArrayLayers || count > available / (4 * pixels))
            return {};
        std::vector<VkBufferImageCopy> regions;
        for (uint32_t i = 0; i < count; ++i) {
            using M = assets::Material;
            const auto &m = scene.materials[i].values;
            if (m[M::texture_width] != side || m[M::texture_height] != side)
                continue;
            // Offsets and dimensions have already been validated by the pack reader.
            const VkDeviceSize first = uint32_t(m[M::texel_offset]);
            if (first + pixels > scene.texels.size())
                return {};
            VkBufferImageCopy region{};
            region.bufferOffset = first * 4;
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, i, 1};
            region.imageExtent = {side, side, 1};
            regions.push_back(region);
        }
        // Avoid reserving a mostly empty image when the dominant format differs.
        if (regions.size() * 2 < count)
            return {};
        return allocate(ctx, VK_FORMAT_R8G8B8A8_SRGB, uint32_t(count), std::move(regions), available);
    }

    // The alpha cache packs only cutout layers, contiguously in its upload buffer.
    static std::unique_ptr<TextureArray> alpha(Context &ctx, uint32_t count, VkDeviceSize available) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, count};
        region.imageExtent = {side, side, 1};
        return allocate(ctx, VK_FORMAT_R8_UNORM, count, {region}, available);
    }

  private:
    static std::unique_ptr<TextureArray> allocate(Context &ctx, VkFormat format, uint32_t count,
                                                  std::vector<VkBufferImageCopy> regions,
                                                  VkDeviceSize available) {
        const auto size = VkDeviceSize(side) * side * count * (format == VK_FORMAT_R8_UNORM ? 1 : 4);
        if (!count || count > ctx.props.limits.maxImageArrayLayers || size > available)
            return {};
        auto cache = std::make_unique<TextureArray>();
        cache->layers = count;
        cache->regions = std::move(regions);
        VkFormatProperties features{};
        vkGetPhysicalDeviceFormatProperties(ctx.physical, format, &features);
        constexpr auto needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
                                VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        if ((features.optimalTilingFeatures & needed) != needed)
            return {};
        VkImageFormatProperties limits{};
        auto supported = vkGetPhysicalDeviceImageFormatProperties(ctx.physical, format, VK_IMAGE_TYPE_2D,
                                                                  VK_IMAGE_TILING_OPTIMAL, usage, 0, &limits);
        if (supported == VK_ERROR_FORMAT_NOT_SUPPORTED)
            return {};
        VK(supported);
        if (limits.maxArrayLayers < count || limits.maxExtent.width < side ||
            limits.maxExtent.height < side || limits.maxResourceSize < size)
            return {};
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_2D;
        ci.format = format;
        ci.extent = {side, side, 1};
        ci.mipLevels = 1;
        ci.arrayLayers = cache->layers;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = usage;
        if (!optional(vkCreateImage(ctx.device, &ci, nullptr, cache->image.put(ctx.device))))
            return {};
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(ctx.device, cache->image, &req);
        VkPhysicalDeviceMaintenance3Properties maintenance{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
        VkPhysicalDeviceProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
        props.pNext = &maintenance;
        vkGetPhysicalDeviceProperties2(ctx.physical, &props);
        if (req.size > available || req.size > maintenance.maxMemoryAllocationSize)
            return {};
        cache->bytes = req.size;
        VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
        dedicated.image = cache->image;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.pNext = &dedicated;
        ai.allocationSize = req.size;
        // An optional image must not prevent a packed-buffer scene from loading.
        for (; ai.memoryTypeIndex < ctx.mem.memoryTypeCount; ++ai.memoryTypeIndex) {
            const auto &type = ctx.mem.memoryTypes[ai.memoryTypeIndex];
            if ((req.memoryTypeBits & (1u << ai.memoryTypeIndex)) &&
                (type.propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) &&
                ctx.mem.memoryHeaps[type.heapIndex].size >= req.size)
                break;
        }
        if (ai.memoryTypeIndex == ctx.mem.memoryTypeCount)
            return {};
        if (!optional(vkAllocateMemory(ctx.device, &ai, nullptr, cache->memory.put(ctx.device))) ||
            !optional(vkBindImageMemory(ctx.device, cache->image, cache->memory, 0)))
            return {};
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = cache->image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cache->layers};
        if (!optional(vkCreateImageView(ctx.device, &vi, nullptr, cache->view.put(ctx.device))))
            return {};
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        if (!optional(vkCreateSampler(ctx.device, &si, nullptr, cache->sampler.put(ctx.device))))
            return {};
        return cache;
    }

  public:
    // First frame only. Upload on the same queue as the first consumer.
    void record(VkCommandBuffer cmd, VkBuffer source, bool raygen = false) {
        if (regions.empty())
            return;
        VkImageMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, layers};
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dep.imageMemoryBarrierCount = 1;
        dep.pImageMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(cmd, &dep);
        vkCmdCopyBufferToImage(cmd, source, image, barrier.newLayout, uint32_t(regions.size()),
                               regions.data());
        barrier.oldLayout = barrier.newLayout;
        barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT |
                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                               (raygen ? VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR : 0);
        barrier.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        vkCmdPipelineBarrier2(cmd, &dep);
        regions.clear();
    }

  private:
    uint32_t layers{};
    std::vector<VkBufferImageCopy> regions;
    static bool optional(VkResult result) {
        if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY)
            return false;
        VK(result);
        return true;
    }
};
} // namespace vera
