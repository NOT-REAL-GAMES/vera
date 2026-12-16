#include "core.hpp"
#include <filesystem>
#include <fstream>
#include <unordered_set>
namespace vera {
static VKAPI_ATTR VkBool32 VKAPI_CALL report(VkDebugUtilsMessageSeverityFlagBitsEXT level,
                                             VkDebugUtilsMessageTypeFlagsEXT,
                                             const VkDebugUtilsMessengerCallbackDataEXT *info, void *ptr) {
    if (level & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        ++static_cast<Context *>(ptr)->errors;
    std::fprintf(stderr, "[Vulkan] %s\n", info->pMessage);
    return VK_FALSE;
}
void Context::init(const VeraConfig &cfg) {
    owned = !cfg.host;
#if !VERA_AUTO_MESHLETS && (VERA_OPT_CLAS || VERA_OPT_HITORDER || VERA_SHORT_CANDIDATE)
    constexpr auto required = VERA_ENABLE_RT | VERA_POINT_LIGHTS | VERA_RESIDENT;
    require(owned && !(cfg.flags & raygenFlags) && (cfg.flags & required) == required,
            "Meshlet benchmark requires owned resident compute night RT");
#endif
    if (cfg.host) {
        static_cast<VeraBackend &>(*this) = *cfg.host;
        require(instance && physical && device && queue && (enabled & VERA_CAP_REQUIRED),
                "host must supply Vulkan handles and required enabled features");
    } else {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.pApplicationName = "Vera";
        app.apiVersion = VK_API_VERSION_1_4;
        VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ic.pApplicationInfo = &app;
        std::vector<const char *> exts;
        for (uint32_t i = 0; i < cfg.instance_extension_count; i++)
            exts.push_back(cfg.instance_extensions[i]);
        const char *layer = "VK_LAYER_KHRONOS_validation";
        if (cfg.flags & VERA_VALIDATE) {
            exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            ic.enabledLayerCount = 1;
            ic.ppEnabledLayerNames = &layer;
        }
        ic.enabledExtensionCount = uint32_t(exts.size());
        ic.ppEnabledExtensionNames = exts.data();
        VK(vkCreateInstance(&ic, nullptr, &instance));
        if (cfg.flags & VERA_VALIDATE) {
            VkDebugUtilsMessengerCreateInfoEXT dbg{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            dbg.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT |
                                  VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
            dbg.messageType = 7;
            dbg.pfnUserCallback = report;
            dbg.pUserData = this;
            auto make = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
                vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
            require(make, "debug utils unavailable");
            VK(make(instance, &dbg, nullptr, &debug));
        }
        uint32_t n = 0;
        VK(vkEnumeratePhysicalDevices(instance, &n, nullptr));
        std::vector<VkPhysicalDevice> gpus(n);
        VK(vkEnumeratePhysicalDevices(instance, &n, gpus.data()));
        require(cfg.gpu < n, "GPU index unavailable");
        physical = gpus[cfg.gpu];
    }
    vkGetPhysicalDeviceProperties(physical, &props);
    vkGetPhysicalDeviceMemoryProperties(physical, &mem);
    require(props.apiVersion >= VK_API_VERSION_1_4, "Vulkan 1.4 is required");
    uint32_t n = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
    std::vector<VkQueueFamilyProperties> qp(n);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, qp.data());
    auto usable = [&](uint32_t i) { return (qp[i].queueFlags & 3) == 3 && qp[i].timestampValidBits; };
    if (owned)
        for (family = 0; family < n && !usable(family); ++family) {
        }
    require(family < n && usable(family), "graphics + compute queue with timestamps required");
    timestampBits = qp[family].timestampValidBits;
    const bool ser = cfg.flags & raygenFlags;
#if VERA_AUTO_NIGHT
    // Only auto-select the measured Ada device and renderer-owned, full-rate
    // night pipeline. Explicit trial builds use their own feature gates.
    constexpr auto night = VERA_POINT_LIGHTS | VERA_RESTIR_DI | VERA_RESTIR_FAST;
    nightProfile =
        owned && !ser && props.vendorID == 0x10de && props.deviceID == 0x2704 && (cfg.flags & night) == night;
#elif VERA_AUTO_MESHLETS
    // The sparse profile can be compiled without the RTX night profile.
    nightProfile = false;
#endif
    if (ser) {
        VkPhysicalDeviceRayTracingInvocationReorderPropertiesNV hint{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_PROPERTIES_NV};
        VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hint};
        vkGetPhysicalDeviceProperties2(physical, &p);
        require(props.vendorID == 0x10de && hint.rayTracingInvocationReorderReorderingHint ==
                                                VK_RAY_TRACING_INVOCATION_REORDER_MODE_REORDER_NV,
                "hardware invocation reordering unavailable on this device");
    }
    if (owned) {
        VK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, nullptr));
        std::vector<VkExtensionProperties> eps(n);
        VK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &n, eps.data()));
        auto has = [&](const char *name) {
            return std::any_of(eps.begin(), eps.end(),
                               [&](auto &e) { return strcmp(e.extensionName, name) == 0; });
        };
        std::vector<const char *> names = {VK_EXT_MESH_SHADER_EXTENSION_NAME,
                                           VK_EXT_SHADER_OBJECT_EXTENSION_NAME};
        require(has(names[0]) && has(names[1]), "VK_EXT_mesh_shader and VK_EXT_shader_object required");
        bool rt = cfg.flags & VERA_ENABLE_RT;
        if (rt)
            for (auto s : {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                           VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME}) {
                require(has(s), "ray queries/acceleration structures unsupported");
                names.push_back(s);
            }
        if (ser)
            for (auto name : {VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
                              VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME}) {
                require(has(name), "ray tracing pipeline or NV invocation reorder extension unavailable");
                names.push_back(name);
            }
        if (cfg.flags & VERA_PRESENT)
            names.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
        VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV reorder{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV};
        VkPhysicalDeviceRayTracingPipelineFeaturesKHR pipeline{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, &reorder};
        VkPhysicalDeviceRayQueryFeaturesKHR rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
                                               ser ? &pipeline : nullptr};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR as{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq};
        VkPhysicalDeviceShaderObjectFeaturesEXT so{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_OBJECT_FEATURES_EXT, rt ? &as : nullptr};
        VkPhysicalDeviceMeshShaderFeaturesEXT mesh{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
                                                   &so};
        VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &mesh};
        VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
        VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &v12};
#if VERA_OPT_OMM
        // EXT makes OpRayQueryProceedKHR consume opacity data without a new
        // SPIR-V execution mode. Never assume a host-owned device enabled it.
        VkPhysicalDeviceOpacityMicromapFeaturesEXT omm{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT, rq.pNext};
        if (rt && !ser && nightProfile && has(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME))
            rq.pNext = &omm;
#endif
#if VERA_OPT_CLAS
        require(has(VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME), "NV cluster AS unavailable");
        names.push_back(VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME);
        VkPhysicalDeviceClusterAccelerationStructureFeaturesNV cluster{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV, rq.pNext};
        rq.pNext = &cluster;
#endif
        vkGetPhysicalDeviceFeatures2(physical, &f);
#if VERA_OPT_CLAS
        require(cluster.clusterAccelerationStructure, "missing cluster acceleration structure feature");
#endif
#if VERA_OPT_OMM
        if (omm.micromap) {
            names.push_back(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
            opacityMicromap = true;
            omm.micromapHostCommands = omm.micromapCaptureReplay = VK_FALSE;
        } else {
#if VERA_OPT_CLAS
            cluster.pNext = omm.pNext;
#else
            rq.pNext = omm.pNext;
#endif
        }
#endif
        require(so.shaderObject && mesh.meshShader && v13.dynamicRendering && v13.synchronization2 &&
                    v12.timelineSemaphore && v13.maintenance4 && v13.shaderDemoteToHelperInvocation,
                "missing required device features");
        require(!rt || (v12.bufferDeviceAddress && as.accelerationStructure && rq.rayQuery),
                "missing ray query features");
        enabled = VERA_CAP_REQUIRED | (rt ? VERA_CAP_RT : 0);
        if (ser) {
            require(pipeline.rayTracingPipeline && reorder.rayTracingInvocationReorder,
                    "missing ray tracing pipeline or shader reordering feature");
            pipeline = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, &reorder};
            pipeline.rayTracingPipeline = VK_TRUE;
            enabled |= VERA_CAP_SER_NV;
        }
        bool count = v12.drawIndirectCount;
        bool multi = f.features.multiDrawIndirect && f.features.drawIndirectFirstInstance;
        bool geom = f.features.geometryShader && (cfg.flags & (VERA_CHECK_IDS | VERA_DEFERRED));
        if (multi)
            enabled |= VERA_CAP_MULTIDRAW;
        if (geom)
            enabled |= VERA_CAP_GEOMETRY;
        f.features = {};
        f.features.multiDrawIndirect = f.features.drawIndirectFirstInstance = multi;
        f.features.geometryShader = geom;
        v12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &v13};
        v12.timelineSemaphore = 1;
        v12.bufferDeviceAddress = rt;
        v12.drawIndirectCount = count;
        if (count)
            enabled |= VERA_CAP_INDIRECT_COUNT;
        v13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &mesh};
        v13.dynamicRendering = v13.synchronization2 = v13.maintenance4 = 1;
        v13.shaderDemoteToHelperInvocation = 1;
        mesh = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT, &so};
        mesh.meshShader = 1;
        as = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq};
        as.accelerationStructure = rt;
        float priority = 1;
        VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qc.queueFamilyIndex = family;
        qc.queueCount = 1;
        qc.pQueuePriorities = &priority;
        VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
        dc.queueCreateInfoCount = 1;
        dc.pQueueCreateInfos = &qc;
        dc.enabledExtensionCount = uint32_t(names.size());
        dc.ppEnabledExtensionNames = names.data();
        VK(vkCreateDevice(physical, &dc, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
    }
    require(!(cfg.flags & (VERA_CHECK_IDS | VERA_DEFERRED)) || (enabled & VERA_CAP_GEOMETRY),
            "this path needs geometryShader for fragment primitive IDs");
    require(!(cfg.flags & VERA_ENABLE_RT) || (enabled & VERA_CAP_RT),
            "host device has not enabled ray queries");
    require(!ser || (enabled & VERA_CAP_SER_NV), "host device has not enabled raygen and NV reordering");
    VkPipelineCacheCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    std::vector<char> bytes;
    if (cfg.cache_path) {
        cacheFile = cfg.cache_path;
        std::ifstream in(cacheFile, std::ios::binary | std::ios::ate);
        auto len = in.tellg();
        if (len >= std::streamoff(sizeof(VkPipelineCacheHeaderVersionOne)) && len < 128 * 1024 * 1024) {
            bytes.resize(size_t(len));
            in.seekg(0);
            if (in.read(bytes.data(), len)) {
                VkPipelineCacheHeaderVersionOne h;
                memcpy(&h, bytes.data(), sizeof(h));
                if (h.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE && h.vendorID == props.vendorID &&
                    h.deviceID == props.deviceID &&
                    !memcmp(h.pipelineCacheUUID, props.pipelineCacheUUID, VK_UUID_SIZE)) {
                    pi.initialDataSize = bytes.size();
                    pi.pInitialData = bytes.data();
                }
            }
        }
    }
    VK(vkCreatePipelineCache(device, &pi, nullptr, pipelineCache.put(device)));
}
Context::~Context() {
    if (pipelineCache.h) {
        if (!cacheFile.empty())
            try {
                size_t n = 0;
                if (vkGetPipelineCacheData(device, pipelineCache, &n, nullptr) == VK_SUCCESS) {
                    std::vector<char> data(n);
                    if (vkGetPipelineCacheData(device, pipelineCache, &n, data.data()) == VK_SUCCESS)
                        std::ofstream(cacheFile, std::ios::binary).write(data.data(), std::streamsize(n));
                }
            } catch (...) {
            }
        vkDestroyPipelineCache(device, std::exchange(pipelineCache.h, VK_NULL_HANDLE), nullptr);
    }
    if (owned && device)
        vkDestroyDevice(device, nullptr);
    if (debug)
        reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"))(instance, debug, nullptr);
    if (owned && instance)
        vkDestroyInstance(instance, nullptr);
}
uint32_t Context::type(uint32_t bits, VkMemoryPropertyFlags required, VkMemoryPropertyFlags preferred) {
    for (auto mask : {required | preferred, required})
        for (uint32_t i = 0; i < mem.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & mask) == mask)
                return i;
    throw std::runtime_error("no compatible Vulkan memory type");
}
void Buffer::init(Context &c, VkDeviceSize bytes, VkBufferUsageFlags usage, bool host, const void *src) {
    size = bytes;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage;
    VK(vkCreateBuffer(c.device, &info, nullptr, buffer.put(c.device)));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(c.device, buffer, &req);
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)
        alloc.pNext = &flags;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex =
        c.type(req.memoryTypeBits,
               host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                    : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
               (usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT) ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT
                                                           : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK(vkAllocateMemory(c.device, &alloc, nullptr, allocation.put(c.device)));
    VK(vkBindBufferMemory(c.device, buffer, allocation, 0));
    if (host) {
        VK(vkMapMemory(c.device, allocation, 0, bytes, 0, &mapped));
        if (src)
            memcpy(mapped, src, bytes);
    }
}
void Image::init(Context &c, VkExtent2D e, VkFormat f, VkImageUsageFlags usage) {
    extent = e;
    format = f;
#if VERA_OPT_BARRIERS
    narrow = !(c.enabled & VERA_CAP_SER_NV);
#endif
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = f;
    ci.extent = {e.width, e.height, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = usage;
    VK(vkCreateImage(c.device, &ci, nullptr, image.put(c.device)));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(c.device, image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = c.type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK(vkAllocateMemory(c.device, &ai, nullptr, allocation.put(c.device)));
    VK(vkBindImageMemory(c.device, image, allocation, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = f;
    vi.subresourceRange = {aspect(), 0, 1, 0, 1};
    VK(vkCreateImageView(c.device, &vi, nullptr, view.put(c.device)));
}
#if VERA_OPT_BARRIERS
// Only Vera-owned attachments follow these rules. Keep external handoff,
// unknown previous users and ray-generation pipelines conservative.
static void attachmentScope(VkImageLayout layout, VkPipelineStageFlags2 &stage, VkAccessFlags2 &access) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        access = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        access =
            VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        break;
    case VK_IMAGE_LAYOUT_GENERAL:
        stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        break;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
        stage = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
        access = layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ? VK_ACCESS_2_TRANSFER_READ_BIT
                                                                : VK_ACCESS_2_TRANSFER_WRITE_BIT;
        break;
    default:
        break;
    }
}
#endif
static void changeLayout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout old,
                         VkImageLayout next, [[maybe_unused]] bool internal) {
    VkImageMemoryBarrier2 bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    bar.image = image;
    bar.oldLayout = old;
    bar.newLayout = next;
    bar.subresourceRange = {aspect, 0, 1, 0, 1};
    bar.srcQueueFamilyIndex = bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bar.srcStageMask = bar.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    bar.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    bar.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
#if VERA_OPT_BARRIERS
    if (internal) {
        attachmentScope(old, bar.srcStageMask, bar.srcAccessMask);
        attachmentScope(next, bar.dstStageMask, bar.dstAccessMask);
    }
#endif
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &bar;
    vkCmdPipelineBarrier2(cmd, &di);
}
void transition(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout old,
                VkImageLayout next) {
    changeLayout(cmd, image, aspect, old, next, false);
}
void Image::barrier(VkCommandBuffer c, VkImageLayout a, VkImageLayout b) const {
#if VERA_OPT_BARRIERS
    changeLayout(c, image, aspect(), a, b, narrow);
#else
    transition(c, image, aspect(), a, b);
#endif
}
void graphics(Context &c, Pipeline &result, VkPipelineLayout layout, VkFormat format, Shader first,
              Shader frag, bool mesh, const VkPipelineVertexInputStateCreateInfo *vertex, bool equalDepth,
              bool fullscreen, bool depthless) {
    Handle<VkShaderModule, vkDestroyShaderModule> modules[2];
    VkPipelineShaderStageCreateInfo stages[2]{};
    // Depth-only geometry that needs no coverage test can omit the fragment stage.
    const int stageCount = frag.bytes.empty() ? 1 : 2;
    for (int i = 0; i < stageCount; i++) {
        auto s = i ? frag : first;
        VkShaderModuleCreateInfo mc{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mc.codeSize = s.bytes.size_bytes();
        mc.pCode = s.bytes.data();
        VK(vkCreateShaderModule(c.device, &mc, nullptr, modules[i].put(c.device)));
        stages[i] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                     nullptr,
                     0,
                     i ? VK_SHADER_STAGE_FRAGMENT_BIT
                       : (mesh ? VK_SHADER_STAGE_MESH_BIT_EXT : VK_SHADER_STAGE_VERTEX_BIT),
                     modules[i],
                     s.name};
    }
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = format == VK_FORMAT_UNDEFINED ? 0 : 1;
    ri.pColorAttachmentFormats = &format;
    ri.depthAttachmentFormat = depthless ? VK_FORMAT_UNDEFINED : depthFormat;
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
    z.depthTestEnable = z.depthWriteEnable = !fullscreen;
    z.depthCompareOp = equalDepth ? VK_COMPARE_OP_EQUAL : VK_COMPARE_OP_LESS;
    if (equalDepth)
        z.depthWriteEnable = 0;
    VkPipelineColorBlendAttachmentState a{};
    a.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = ri.colorAttachmentCount;
    blend.pAttachments = &a;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    ci.stageCount = uint32_t(stageCount);
    ci.pStages = stages;
    ci.layout = layout;
    ci.pVertexInputState = mesh ? nullptr : (vertex ? vertex : &vi);
    ci.pInputAssemblyState = mesh ? nullptr : &ia;
    ci.pViewportState = &vs;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &msaa;
    ci.pDepthStencilState = &z;
    ci.pColorBlendState = &blend;
    ci.pDynamicState = &dynamic;
    VK(vkCreateGraphicsPipelines(c.device, c.pipelineCache, 1, &ci, nullptr, result.put(c.device)));
}
void viewport(VkCommandBuffer c, VkExtent2D e, bool counted) {
    VkViewport v{0, 0, float(e.width), float(e.height), 0, 1};
    VkRect2D r{{}, e};
    if (counted) {
        vkCmdSetViewportWithCount(c, 1, &v);
        vkCmdSetScissorWithCount(c, 1, &r);
    } else {
        vkCmdSetViewport(c, 0, 1, &v);
        vkCmdSetScissor(c, 0, 1, &r);
    }
}
void beginPass(VkCommandBuffer cmd, Image *color, Image &depth, bool daylight, bool probe) {
    if (color)
        color->barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    depth.barrier(cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    if (color)
        ca.imageView = color->view;
    ca.clearValue.color = probe ? VkClearColorValue{} : skyClear(daylight, color && color->format == hdrFormat);
    if (color && color->format == VK_FORMAT_R32_UINT)
        ca.clearValue.color.uint32[0] = ~0u;
    auto da = ca;
    da.imageView = depth.view;
    da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    da.clearValue.depthStencil = {1, 0};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea.extent = depth.extent;
    info.layerCount = 1;
    info.colorAttachmentCount = color ? 1 : 0;
    info.pColorAttachments = &ca;
    info.pDepthAttachment = &da;
    vkCmdBeginRendering(cmd, &info);
}
} // namespace vera
