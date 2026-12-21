#include "stage.hpp"
#include "live_assets.hpp"
#include "reconstruct.hpp"
#include "sparse_sampling.hpp"
#include "stageCull.hpp"
#include "stageTrace.hpp"
#include "stageVS.hpp"
#include "stageSurface.hpp"
#include "stageDepth.hpp"
#include "stageShadowVS.hpp"
#include "stageShade.hpp"
#include "vsFull.hpp"
#include "reconstructCS.hpp"
#include <glm/ext.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <bit>
#include <cfloat>
#include <cstring>
#include <map>
#include <fstream>
#include <mutex>
#include <numeric>
#include <unordered_set>

namespace vera {
namespace {
using namespace stage;
using glm::mat4;
using glm::vec3;
using glm::vec4;
using glm::uvec4;
constexpr uint32_t capacity=100000;
// Keep the full streamed working set available when adding placements.
constexpr uint32_t liveCapacity=4096;
constexpr uint64_t MiB=1ull<<20;
constexpr auto storage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
constexpr auto indirect=VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr auto buildInput=VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
constexpr auto readOnly=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
constexpr auto colorLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
constexpr auto depthLayout=VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
constexpr auto asWrite=VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
constexpr auto asRead=VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR;
constexpr auto buildStage=VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR;

void barrier(VkCommandBuffer cmd,VkPipelineStageFlags2 from,VkAccessFlags2 written,VkPipelineStageFlags2 to,VkAccessFlags2 read){
    VkMemoryBarrier2 m{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,nullptr,from,written,to,read};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};dep.memoryBarrierCount=1;dep.pMemoryBarriers=&m;
    vkCmdPipelineBarrier2(cmd,&dep);
}
struct Uniform {
    mat4 vp,inverseVP,shadow;
    vec4 eye,sun,power;
    uvec4 size,state,grid,options;
    Rect lights[32];
};
struct Draw {vec4 x,y,z;uvec4 page,attr;};
struct Task {vec4 sphere;uvec4 part;};
static_assert(sizeof(Draw)==80 && sizeof(Task)==32 && sizeof(Uniform)==1840);

struct StagePayload final : LivePayload {
    struct Placement {
        std::shared_ptr<const Page> page;
        std::array<float, 12> rows;
        uint32_t key;
    };
    std::vector<Placement> placements;
    uint64_t revision{}, bytes{};
    bool alone{};
};

// Keep stage geometry at its native 32-byte stride. Live pages store the
// original float UVs after the normal. The index buffer is followed by one
// material offset per vertex, five words per material, then RGBA8 textures.
// The stage shader uses these same offsets for primary and secondary hits.
std::shared_ptr<Page> livePage(const assets::Scene& src, uint64_t available) {
    const auto nv = src.vertices.size(), ni = src.indices.size(), nm = src.materials.size();
    const uint64_t words = nv * 9 + ni + nm * 5 + src.texels.size();
    require(nv && ni && ni % 3 == 0 && nm, "invalid live stage geometry");
    require(words <= available / 4, "live mesh exceeds stage geometry budget");
    auto page = std::make_shared<Page>();
    auto& m = page->info;
    m.vertices = uint32_t(nv);
    m.indices = uint32_t(ni);
    page->data.resize(words);
    auto* data = page->data.data();
    auto* indices = data + nv * 8;
    auto* attributes = indices + ni;
    auto* materials = attributes + nv;
    auto* textures = materials + nm * 5;
    vec3 lo(FLT_MAX), hi(-FLT_MAX);
    for (size_t i = 0; i < nv; ++i) {
        const auto& v = src.vertices[i];
        require(v.material < nm, "invalid live stage material");
        std::memcpy(data + 8*i, &v, 32);
        attributes[i] = uint32_t(nv + v.material * 5);
        const auto position = glm::make_vec3(v.position);
        lo = glm::min(lo, position);
        hi = glm::max(hi, position);
    }
    require(*std::max_element(src.indices.begin(), src.indices.end()) < nv, "invalid live stage index");
    std::copy(src.indices.begin(), src.indices.end(), indices);
    for (size_t i = 0; i < nm; ++i) {
        using M = assets::Material;
        const auto* v = src.materials[i].values;
        const auto width = uint32_t(v[M::texture_width]), height = uint32_t(v[M::texture_height]);
        const auto offset = uint32_t(v[M::texel_offset]);
        require(offset + uint64_t(width)*height <= src.texels.size(), "invalid live stage texture");
        auto* record = materials + i * 5;
        for (int c = 0; c < 3; ++c) {
            float value = v[M::base_color + c] * v[M::base_weight];
            record[0] |= uint32_t(std::clamp(value, 0.f, 1.f)*255.f + .5f) << (8*c);
        }
        record[1] = uint32_t(textures - record) + offset;
        record[2] = width;
        record[3] = height;
        // Stage supports deterministic cutouts. Treat blended coverage as a
        // mask so raster, sun shadows and traversal all see the same surface.
        const float cutoff = v[M::alpha_cutoff] < 0.f ? .5f : v[M::alpha_cutoff];
        const float threshold = cutoff / std::max(v[M::geometry_opacity], 1.e-6f);
        record[4] = std::bit_cast<uint32_t>(threshold);
        m.cutout |= threshold > 1.f || (threshold > 0.f && width && height);
    }
    std::copy(src.texels.begin(), src.texels.end(), textures);
    page->clusters.push_back({vec4((lo+hi)*.5f, glm::length(hi-lo)*.5f), 0, m.indices});
    return page;
}

// This cache belongs to the preparation worker. A pose-only edit retains
// geometry and only changes the per-instance transform and TLAS.
struct StageBuilder {
    uint64_t limit;
    std::mutex guard;
    std::map<std::weak_ptr<const assets::Scene>, std::weak_ptr<const Page>, std::owner_less<>> pages;
    explicit StageBuilder(uint64_t bytes) : limit(bytes) {}
    std::shared_ptr<StagePayload> operator()(const std::vector<LiveMesh>& meshes, bool alone, uint64_t revision) {
        std::lock_guard lock(guard);
        require(meshes.size() <= liveCapacity, "too many live stage instances");
        auto payload = std::make_shared<StagePayload>();
        payload->alone = alone;
        payload->revision = revision;
        std::erase_if(pages, [](const auto& entry) { return entry.first.expired() || entry.second.expired(); });
        std::unordered_set<const Page*> unique;
        for (auto& item : meshes) {
            if (item.scene->indices.empty()) continue;
            // Zero scale is a valid way to hide a part. Omit it from both
            // passes because Vulkan requires invertible instance transforms.
            const auto determinant = glm::determinant(glm::mat3(item.transform));
            if (determinant == 0.f) continue;
            require(std::isfinite(determinant), "invalid live stage transform");
            auto& cached = pages[item.scene];
            auto page = cached.lock();
            if (!page) {
                page = livePage(*item.scene, limit - payload->bytes);
                cached = page;
            }
            if (unique.insert(page.get()).second) {
                payload->bytes += (page->data.size()*4 + 255) & ~255ull;
                require(payload->bytes <= limit, "live meshes exceed stage geometry budget");
            }
            auto& placement = payload->placements.emplace_back();
            placement.page = std::move(page);
            placement.key = uint32_t(item.id ^ (item.id >> 32));
            const auto rows = glm::transpose(item.transform);
            std::copy_n(glm::value_ptr(rows), 12, placement.rows.begin());
        }
        return payload;
    }
};

struct Arena{
    Buffer buffer;
    std::map<uint64_t,uint64_t> free;
    uint64_t used{};
    void init(Context&c,uint64_t size,VkBufferUsageFlags usage,bool host){
        buffer.init(c,size,usage,host); free[0]=size;
    }
    uint64_t take(uint64_t n){
        for(auto i=free.begin();i!=free.end();++i)if(i->second>=n){
            auto off=i->first,left=i->second-n;
            free.erase(i);if(left)free.emplace(off+n,left);
            used+=n;return off;
        }
        throw std::runtime_error("stage GPU arena exhausted");
    }
    void give(uint64_t offset,uint64_t n){
        used-=n;
        auto i=free.lower_bound(offset);
        if(i!=free.end()&&offset+n==i->first){n+=i->second;free.erase(i);}
        i=free.lower_bound(offset);
        if(i!=free.begin()){
            --i;if(i->first+i->second==offset){offset=i->first;n+=i->second;free.erase(i);}
        }
        free.emplace(offset,n);
    }
};
struct Block{
    Arena& arena;uint64_t size,off;
    Block(Arena&a,uint64_t n):arena(a),size((n+255)&~255ull),off(a.take(size)){}
    ~Block(){arena.give(off,size);}
    Block(const Block&)=delete;
};
struct AS {
    VkDevice device;
    PFN_vkDestroyAccelerationStructureKHR destroy;
    Block block;
    VkAccelerationStructureKHR handle{};
    uint64_t address{};
    AS(Context&ctx,Arena&a,uint64_t size,VkAccelerationStructureTypeKHR type)
        :device(ctx.device),destroy(ctx.fn<PFN_vkDestroyAccelerationStructureKHR>("vkDestroyAccelerationStructureKHR")),block(a,size){
        VkAccelerationStructureCreateInfoKHR ci{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
        ci.buffer=a.buffer.buffer;ci.offset=block.off;ci.size=size;ci.type=type;
        VK(ctx.fn<PFN_vkCreateAccelerationStructureKHR>("vkCreateAccelerationStructureKHR")(device,&ci,nullptr,&handle));
        VkAccelerationStructureDeviceAddressInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,nullptr,handle};
        address=ctx.fn<PFN_vkGetAccelerationStructureDeviceAddressKHR>("vkGetAccelerationStructureDeviceAddressKHR")(device,&info);
    }
    ~AS(){if(handle)destroy(device,handle,nullptr);}
};
struct PageGPU{
    Block geometry;
    std::shared_ptr<Block> texture; // impostor atlas, shared between pages
    std::shared_ptr<AS> blas;
    uint32_t firstFrame;
    explicit PageGPU(Arena&a,const Page&p,uint32_t frame):geometry(a,p.data.size()*4),firstFrame(frame){
        std::memcpy(static_cast<char*>(a.buffer.mapped)+geometry.off,p.data.data(),p.data.size()*4);
    }
};
struct Slot{
    Buffer uniform,draws,tasks,commands,shadowCommands,instances;
    VkDescriptorSet set{};
    std::shared_ptr<AS> tlas;
    uint64_t generation{};
    std::shared_ptr<const StagePayload> overlay;
    std::vector<std::shared_ptr<PageGPU>> pages;
    std::vector<std::shared_ptr<AS>> retained;
    std::vector<std::weak_ptr<PageGPU>> compact;
    Handle<VkQueryPool,vkDestroyQueryPool> sizes;
    uint32_t clusters{},count{};
    bool submitted{};
};
VkDeviceAddress address(Context&ctx,Buffer&b){
    VkBufferDeviceAddressInfo i{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,nullptr,b.buffer};
    return vkGetBufferDeviceAddress(ctx.device,&i);
}
struct Acceleration {
    Context& ctx;
    Arena memory;
    Buffer scratch;
    uint64_t base{},scratchAddress{};
    PFN_vkCmdBuildAccelerationStructuresKHR build;
    PFN_vkGetAccelerationStructureBuildSizesKHR getSize;
    PFN_vkCmdWriteAccelerationStructuresPropertiesKHR query;
    PFN_vkCmdCopyAccelerationStructureKHR copy;
    static constexpr uint32_t queryLimit=8192;
    Acceleration(Context&ctx,Arena&arena,uint64_t bytes):ctx(ctx){
        base=address(ctx,arena.buffer);
        memory.init(ctx,bytes,VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,false);
        scratch.init(ctx,std::min<uint64_t>(128*MiB,bytes/4),storage|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,false);
        VkPhysicalDeviceAccelerationStructurePropertiesKHR props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,&props};
        vkGetPhysicalDeviceProperties2(ctx.physical,&properties);
        auto align=props.minAccelerationStructureScratchOffsetAlignment;
        scratchAddress=(address(ctx,scratch)+align-1)&~uint64_t(align-1);
        build=ctx.fn<PFN_vkCmdBuildAccelerationStructuresKHR>("vkCmdBuildAccelerationStructuresKHR");
        getSize=ctx.fn<PFN_vkGetAccelerationStructureBuildSizesKHR>("vkGetAccelerationStructureBuildSizesKHR");
        query=ctx.fn<PFN_vkCmdWriteAccelerationStructuresPropertiesKHR>("vkCmdWriteAccelerationStructuresPropertiesKHR");
        copy=ctx.fn<PFN_vkCmdCopyAccelerationStructureKHR>("vkCmdCopyAccelerationStructureKHR");
    }
    void sync(VkCommandBuffer cmd){
        barrier(cmd,VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,asWrite|asRead,buildStage|VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,asRead|asWrite);
    }
    std::shared_ptr<AS> create(VkCommandBuffer cmd,const VkAccelerationStructureGeometryKHR& geom,uint32_t count,bool compact){
        VkAccelerationStructureBuildGeometryInfoKHR info{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
        info.type=geom.geometryType==VK_GEOMETRY_TYPE_INSTANCES_KHR?VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR:VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
        info.mode=VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
        info.flags=VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
        if(compact)info.flags|=VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
        info.geometryCount=1;info.pGeometries=&geom;
        VkAccelerationStructureBuildSizesInfoKHR sizes{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
        getSize(ctx.device,VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,&info,&count,&sizes);
        require(sizes.buildScratchSize+4096<=scratch.size,"stage BLAS scratch exceeds scene budget");
        auto result=std::make_shared<AS>(ctx,memory,sizes.accelerationStructureSize,info.type);
        info.dstAccelerationStructure=result->handle;info.scratchData.deviceAddress=scratchAddress;
        VkAccelerationStructureBuildRangeInfoKHR range{count,0,0,0};auto r=&range;
        sync(cmd);build(cmd,1,&info,&r);
        return result;
    }
    void start(VkCommandBuffer cmd,Slot& s){
        if(!s.sizes.h){
            VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            q.queryCount=queryLimit;q.queryType=VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR;
            VK(vkCreateQueryPool(ctx.device,&q,nullptr,s.sizes.put(ctx.device)));
        }
        s.retained.clear();
        if(!s.compact.empty()){
            std::vector<uint64_t> bytes(s.compact.size());
            VK(vkGetQueryPoolResults(ctx.device,s.sizes,0,uint32_t(bytes.size()),bytes.size()*8,bytes.data(),8,VK_QUERY_RESULT_64_BIT));
            for(size_t i=0;i<bytes.size();++i)if(auto page=s.compact[i].lock()){
                auto old=page->blas;
                if(!bytes[i]||bytes[i]+512>=old->block.size||memory.used+bytes[i]>memory.buffer.size*9/10)continue;
                auto small=std::make_shared<AS>(ctx,memory,bytes[i],VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR);
                VkCopyAccelerationStructureInfoKHR ci{VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR,nullptr,old->handle,small->handle,VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR};
                copy(cmd,&ci);
                // A concurrent remap may drop this page later in the same
                // frame. Keep both ends of the recorded copy until completion.
                page->blas=small;
                s.retained.push_back(std::move(old));
                s.retained.push_back(std::move(small));
            }
            s.compact.clear();
        }
        vkCmdResetQueryPool(cmd,s.sizes,0,queryLimit);
    }
    void bottom(VkCommandBuffer cmd,Slot&s,std::shared_ptr<PageGPU> page,const Mesh& m){
        VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        // Impostor cards go through the alpha test in each ray query's candidate loop.
        g.geometryType=VK_GEOMETRY_TYPE_TRIANGLES_KHR;g.flags=m.cutout?0:VK_GEOMETRY_OPAQUE_BIT_KHR;
        auto&t=g.geometry.triangles;t.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
        t.vertexData.deviceAddress=base+page->geometry.off;t.vertexFormat=VK_FORMAT_R32G32B32_SFLOAT;
        t.vertexStride=32;t.maxVertex=m.vertices-1;t.indexType=VK_INDEX_TYPE_UINT32;t.indexData.deviceAddress=t.vertexData.deviceAddress+32ull*m.vertices;
        bool compact=s.compact.size()<queryLimit;
        page->blas=create(cmd,g,m.indices/3,compact);
        if(compact){
            sync(cmd);
            query(cmd,1,&page->blas->handle,VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,s.sizes,uint32_t(s.compact.size()));
            s.compact.push_back(page);
        }
    }
    void top(VkCommandBuffer cmd,Slot&s){
        VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
        g.geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR;
        auto&a=g.geometry.instances;a.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
        a.data.deviceAddress=address(ctx,s.instances);
        s.tlas=create(cmd,g,s.count,false);sync(cmd);
    }
};
void compute(Context&ctx,Pipeline&out,VkPipelineLayout layout,Shader code){
    Handle<VkShaderModule,vkDestroyShaderModule> module;
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize=code.bytes.size_bytes();ci.pCode=code.bytes.data();
    VK(vkCreateShaderModule(ctx.device,&ci,nullptr,module.put(ctx.device)));
    VkComputePipelineCreateInfo p{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    p.layout=layout;
    p.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,nullptr,0,VK_SHADER_STAGE_COMPUTE_BIT,module,code.name};
    VK(vkCreateComputePipelines(ctx.device,ctx.pipelineCache,1,&p,nullptr,out.put(ctx.device)));
}
}
struct Stage::Impl {
    Context&ctx;VeraConfig cfg;
    VkExtent2D input;
    bool rt,sparse,compact,cut=true;
    SparseSampling sampling;
    Arena arena;
    std::unique_ptr<Cache> cache;
    std::unique_ptr<Acceleration> acceleration;
    Buffer sky,field;
    uint32_t skyWidth{},skyHeight{};
    Image surface,shadow;
    SetLayout ds;Pool pool;Layout layout;
    Pipeline cull,visibility,trace,shade,shadowPass;
    std::unique_ptr<Reconstruct> kru;
    std::unordered_map<uint32_t,std::weak_ptr<PageGPU>> resident;
    std::map<std::weak_ptr<const Page>, std::weak_ptr<PageGPU>, std::owner_less<>> liveResident;
    std::unordered_map<uint64_t,std::weak_ptr<Block>> atlases;
    Slot slots[VERA_IN_FLIGHT];
    std::string cameraName;
    uint32_t frame{},visible{},active{};
    uint64_t fixed{};
    mat4 previous{1};
    uint32_t rtQuality[4]={VERA_RT_MEDIUM,VERA_RT_MEDIUM,VERA_RT_MEDIUM,VERA_RT_MEDIUM};
    uint64_t liveRevision{};
    LiveAssets live;
    uint32_t packControls(uint32_t effects) const noexcept {
        uint32_t packed = (effects & 15u) | 0x1000u;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t q = (effects & (1u << i)) ? std::min<uint32_t>(rtQuality[i], VERA_RT_HIGH) : 0u;
            packed |= (q << (4u + i * 2u));
        }
        return packed;
    }
    Impl(Context&ctx,const VeraConfig&cfg,VkExtent2D in,VkExtent2D out,const char*dest,const char*camera)
        :ctx(ctx),cfg(cfg),input(in),rt(cfg.flags&VERA_ENABLE_RT),sparse(cfg.flags&VERA_SPARSE_RT),
         compact(ctx.enabled&VERA_CAP_INDIRECT_COUNT),sampling(input,cfg.flags){
        require(ctx.enabled&VERA_CAP_MULTIDRAW,"USD requires multiDrawIndirect and drawIndirectFirstInstance");
        require(!(cfg.flags&(VERA_POINT_LIGHTS|VERA_RESTIR_GI|VERA_RESTIR_FAST|raygenFlags)),"USD uses its authored lighting and shared ray path");
        auto budget=cfg.vram_bytes?cfg.vram_bytes:4096*MiB;
        auto ram=cfg.ram_bytes?cfg.ram_bytes:8192*MiB;
        auto limit=ctx.props.limits.maxStorageBufferRange;
        auto site=sampling.densest().sites();
        uint64_t fieldBytes=rt?32ull*(sparse?site:in.width*in.height):32;
        require(fieldBytes<=limit,"stage lighting exceeds storage buffer limit");
        require(budget>=256*MiB,"USD needs at least 256 MiB of scene memory");
        auto geometry=std::min<uint64_t>({limit,ram/3,budget/(rt?3u:2u),1536*MiB})&~255ull;
        cache=std::make_unique<Cache>(cfg.scene,dest,ram,geometry*7/10,capacity);
        auto snap=cache->snapshot();
        auto&m=*snap->manifest;
        cameraName=m.cameras.front().name;
        for(auto&c:m.cameras)if(std::string_view(c.name)=="shotCam")cameraName=c.name;
        if(camera&&*camera)select(camera);
        arena.init(ctx,geometry,storage|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|(rt?buildInput:0),true);
        if(rt)acceleration=std::make_unique<Acceleration>(ctx,arena,std::min<uint64_t>(budget/3,1024*MiB));
        field.init(ctx,fieldBytes,storage,false);
        auto usage=VK_IMAGE_USAGE_SAMPLED_BIT;
        surface.init(ctx,in,VK_FORMAT_R32G32B32A32_UINT,usage|VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        shadow.init(ctx,{2048,2048},depthFormat,usage|VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        if(m.sky){
            auto path=cache->path();path+=".sky";
            std::ifstream stream(path,std::ios::binary);
            stream.read(reinterpret_cast<char*>(&skyWidth),4).read(reinterpret_cast<char*>(&skyHeight),4);
            auto len=8+20ull*skyWidth*skyHeight;
            require(skyWidth&&skyHeight&&skyWidth<=8192&&skyHeight<=4096&&len<=limit,"invalid sky dimensions");
            constexpr uint32_t hazeBins=64; // matches stage.slang
            sky.init(ctx,len+hazeBins*16,storage);
            require(bool(stream.seekg(0).read(static_cast<char*>(sky.mapped),len)),"truncated sky");
            // Blur the visible sky just above the horizon into a ring of haze colours.
            auto*texels=static_cast<const uint8_t*>(sky.mapped)+8;
            auto*ring=reinterpret_cast<float*>(static_cast<char*>(sky.mapped)+len);
            uint32_t top=skyHeight/2-std::min(skyHeight/2,std::max(1u,skyHeight/12)),span=std::max(1u,skyWidth/hazeBins);
            for(uint32_t b=0;b<hazeBins;b++){
                glm::dvec3 sum(0);uint64_t n=0;
                int64_t center=(2ll*b+1)*skyWidth/(2*hazeBins);
                for(uint32_t y=top;y<std::max(top+1,skyHeight/2);y++)for(int64_t dx=-int64_t(span);dx<=int64_t(span);dx++){
                    auto x=uint32_t((center+dx+skyWidth)%skyWidth);
                    auto*t=texels+4ull*(uint64_t(y)*skyWidth+x);
                    for(int k=0;k<3;k++){
                        double c=t[k]/255.;
                        sum[k]+=c<.04045?c/12.92:std::pow((c+.055)/1.055,2.4);
                    }
                    n++;
                }
                for(int k=0;k<3;k++)ring[4*b+k]=float(sum[k]/double(n));
                ring[4*b+3]=1;
            }
        }else sky.init(ctx,8,storage);
        initSets();
        graphics(ctx,visibility,layout,surface.format,{spv::stageVS,"stageVS"},{spv::stageSurface,"stageSurface"});
        graphics(ctx,shadowPass,layout,VK_FORMAT_UNDEFINED,{spv::stageShadowVS,"stageShadowVS"},{spv::stageDepth,"stageDepth"});
        graphics(ctx,shade,layout,cfg.temporal?hdrFormat:colorFormat,{spv::vsFull,"vsFull"},{spv::stageShade,"stageShade"},false,nullptr,false,true,true);
        compute(ctx,cull,layout,{spv::stageCull,"stageCull"});
        if(rt)compute(ctx,trace,layout,{spv::stageTrace,"stageTrace"});
        if(cfg.temporal)kru=std::make_unique<Reconstruct>(ctx.physical,ctx.device,in,out,spv::reconstructCS);
        fixed=sky.size;
        for(auto&s:slots){
            s.uniform.init(ctx,sizeof(Uniform),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            s.draws.init(ctx,(capacity+liveCapacity)*sizeof(Draw),storage);
            s.tasks.init(ctx,(maxClusters+liveCapacity)*sizeof(Task),storage);
            s.commands.init(ctx,4+(maxClusters+liveCapacity)*20,storage|indirect|VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            s.shadowCommands.init(ctx,(capacity+liveCapacity)*20,indirect);
            if(rt)s.instances.init(ctx,(capacity+liveCapacity)*sizeof(VkAccelerationStructureInstanceKHR),buildInput);
            fixed+=s.uniform.size+s.draws.size+s.tasks.size+s.commands.size+s.instances.size+s.shadowCommands.size;
        }
        require(fixed+arena.buffer.size+(rt?acceleration->memory.buffer.size+acceleration->scratch.size:0)<=budget,"stage scene budget too small for geometry and acceleration structures");
        // Cache has 70% of the arena. Allow a distinct live revision per
        // frame in flight, with at least one free slot on a revision change.
        auto builder = std::make_shared<StageBuilder>((geometry - geometry*7/10) / VERA_IN_FLIGHT);
        live.init(cfg, limit, [builder](const auto& meshes, bool alone, uint64_t revision) {
            return (*builder)(meshes, alone, revision);
        });
    }
    VeraCamera selected(const Manifest&m)const{
        for(auto&c:m.cameras)if(cameraName==c.name)return c;
        throw std::runtime_error("unknown USD camera "+cameraName);
    }
    void select(const char*name){
        require(name&&*name,"empty camera");
        auto snap=cache->snapshot();
        for(auto&c:snap->manifest->cameras)if(std::string_view(name)==c.name){cameraName=name;cut=true;return;}
        throw std::runtime_error(std::string("unknown USD camera ")+name);
    }
    void initSets(){
        VkDescriptorSetLayoutBinding bindings[11]{};
        uint32_t count=0;
        for(uint32_t i=0;i<11;i++){
            if(i==9&&!rt)continue;
            auto type=i==0?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
                i==5||i==6||i==8?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
                i==9?VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
            bindings[count++]={i,type,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT|VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
        }
        VkDescriptorSetLayoutCreateInfo di{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,nullptr,0,count,bindings};
        VK(vkCreateDescriptorSetLayout(ctx.device,&di,nullptr,ds.put(ctx.device)));
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,nullptr,0,1,&ds.h};
        VK(vkCreatePipelineLayout(ctx.device,&li,nullptr,layout.put(ctx.device)));
        constexpr uint32_t n=VERA_IN_FLIGHT;
        VkDescriptorPoolSize sizes[]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,n},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,7*n},
            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,3*n},{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,n}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,nullptr,0,n,rt?4u:3u,sizes};
        VK(vkCreateDescriptorPool(ctx.device,&pi,nullptr,pool.put(ctx.device)));
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,nullptr,pool,1,&ds.h};
        for(auto&s:slots)VK(vkAllocateDescriptorSets(ctx.device,&ai,&s.set));
    }
    void descriptors(Slot&s,Image&depth){
        VkDescriptorBufferInfo buffers[11]{};
        VkDescriptorImageInfo images[11]{};
        VkWriteDescriptorSet writes[11]{};
        uint32_t n=0;
        auto bind=[&](uint32_t i,VkDescriptorType type)->VkWriteDescriptorSet&{
            auto&w=writes[n++];w={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,nullptr,s.set,i,0,1,type};return w;
        };
        auto buf=[&](uint32_t i,Buffer&b){
            buffers[i]={b.buffer,0,b.size};
            bind(i,i?VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo=&buffers[i];
        };
        auto image=[&](uint32_t i,Image&b){
            images[i]={VK_NULL_HANDLE,b.view,readOnly};
            bind(i,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo=&images[i];
        };
        buf(0,s.uniform);buf(1,arena.buffer);buf(2,s.draws);buf(3,s.tasks);buf(4,s.commands);
        image(5,surface);image(6,depth);buf(7,sky);image(8,shadow);buf(10,field);
        VkWriteDescriptorSetAccelerationStructureKHR as{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
        if(rt){
            as.accelerationStructureCount=1;as.pAccelerationStructures=&s.tlas->handle;
            bind(9,VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR).pNext=&as;
        }
        vkUpdateDescriptorSets(ctx.device,n,writes,0,nullptr);
    }
    void upload(VkCommandBuffer cmd,Slot&s,const Snapshot&data,
                const std::shared_ptr<const StagePayload>& overlay){
        if(rt){
            acceleration->start(cmd,s);
            if(!s.retained.empty())for(auto&slot:slots)slot.generation=0;
        }
        if(s.generation==data.generation && s.overlay==overlay)return;
        s.generation=0; // A rejected remap cannot publish an unfinished slot.
        s.tlas.reset();
        // Keep old pages alive through the remap. Already submitted slots retain
        // their own shared pages and exact BLAS handles until their ticket completes.
        auto old=std::move(s.pages);
        s.pages.clear();
        auto prior=std::move(s.overlay);
        if (prior != overlay) {
            // Drop this completed slot's outdated live pages before reserving
            // space for the next version. Other slots keep their exact BLAS.
            if (prior) {
                std::unordered_set<const Page*> retained;
                if (overlay)
                    for (const auto& item : overlay->placements)
                        retained.insert(item.page.get());
                const auto base = old.size() - prior->placements.size();
                for (size_t i = 0; i < prior->placements.size(); ++i)
                    if (!retained.contains(prior->placements[i].page.get()))
                        old[base + i].reset();
            }
            std::erase_if(liveResident, [](const auto& entry) { return entry.second.expired(); });
        }
        s.clusters=s.count=0;
        auto*d=static_cast<Draw*>(s.draws.mapped);
        auto*t=static_cast<Task*>(s.tasks.mapped);
        auto*instances=static_cast<VkAccelerationStructureInstanceKHR*>(s.instances.mapped);
        auto*shadows=static_cast<VkDrawIndexedIndirectCommand*>(s.shadowCommands.mapped);
        auto add=[&](const Page& p, std::weak_ptr<PageGPU>& cached, const float*matrix,uint32_t stable, bool imported){
            auto&m=p.info;
            auto page=cached.lock();
            if(!page){
                page=std::make_shared<PageGPU>(arena,p,frame);
                if(p.texture){
                    auto&slot=atlases[p.texture->offset];
                    page->texture=slot.lock();
                    if(!page->texture){
                        auto bytes=p.texture->data.size()*4;
                        slot=page->texture=std::make_shared<Block>(arena,bytes);
                        std::memcpy(static_cast<char*>(arena.buffer.mapped)+page->texture->off,p.texture->data.data(),bytes);
                    }
                }
                if(rt)acceleration->bottom(cmd,s,page,m);
                cached=page;
            }
            s.pages.push_back(page);
            auto base=uint32_t(page->geometry.off/4);
            auto first=base+m.vertices*8;
            auto index=s.count++;
            require(s.count<=capacity+liveCapacity&&s.clusters+p.clusters.size()<=maxClusters+liveCapacity,"stage working set overflows draw capacity");
            Draw draw{glm::make_vec4(matrix),glm::make_vec4(matrix+4),glm::make_vec4(matrix+8),
                     {base,first,page->texture?uint32_t(page->texture->off/4):first+m.indices,m.width},
                     {m.height,stable,page->firstFrame,uint32_t(m.cutout) | (imported ? 2u : 0u)}};
            d[index]=draw;shadows[index]={m.indices,1,first,0,index};
            vec3 a(draw.x),b(draw.y),c(draw.z);
            // sqrt(||A||_1 ||A||_inf) bounds singular values, including nonuniform scale and shear.
            auto sum=[](vec3 x){return std::abs(x.x)+std::abs(x.y)+std::abs(x.z);};
            auto columns=glm::abs(a)+glm::abs(b)+glm::abs(c);
            float scale=std::sqrt(std::max({sum(a),sum(b),sum(c)})*std::max({columns.x,columns.y,columns.z}));
            for(auto&cluster:p.clusters){
                vec4 v(vec3(cluster.sphere),1);
                t[s.clusters++]={{glm::dot(v,draw.x),glm::dot(v,draw.y),glm::dot(v,draw.z),cluster.sphere.w*scale},
                    {first+cluster.first,cluster.count,index,0}};
            }
            if(rt){
                auto&x=instances[index];x={};
                std::memcpy(&x.transform,matrix,48);
                x.instanceCustomIndex=index;x.mask=255;x.flags=VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
                x.accelerationStructureReference=page->blas->address;
            }
        };
        if (!overlay || !overlay->alone) {
            std::vector<bool> refined(data.manifest->cells.size());
            for(auto&cell:data.detail){
                refined[cell->cell]=true;
                uint32_t key=cell->cell*2654435761u;
                for(auto&item:cell->instances)
                    add(*data.pages.at(item.mesh),resident[item.mesh],item.transform,++key,false);
            }
            constexpr float identity[]={1,0,0,0,0,1,0,0,0,0,1,0};
            for(uint32_t i=0;i<refined.size();i++){
                auto id=data.manifest->cells[i].coarse;
                if(id&&!refined[i])add(*data.pages.at(id),resident[id],identity,i*2654435761u,false);
            }
        }
        if (overlay)
            for (auto& placement : overlay->placements)
                add(*placement.page, liveResident[placement.page], placement.rows.data(), placement.key, true);
        require(s.count || (overlay && overlay->alone), "scene has no resident geometry");
        if(rt)acceleration->top(cmd,s);
        s.generation=data.generation;
        s.overlay=overlay;
    }
    void record(VkCommandBuffer cmd,VkQueryPool q,uint32_t slot,Image&color,Image&depth,Image&out,
                const VeraFrame&f,VeraMetrics&metrics,double last,double traceTime,VkImageView motion){
        auto stamp=[&](uint32_t i){
#if !VERA_OPT_TIMESTAMPS
            vkCmdWriteTimestamp2(cmd,VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,q,i);
#else
            (void)i;(void)q;
#endif
        };
        auto snap=cache->snapshot();
        auto&m=*snap->manifest;
        auto camera=selected(m);
        auto eye=glm::make_vec3(f.manual_camera?f.eye:camera.eye);
        auto target=glm::make_vec3(f.manual_camera?f.target:camera.target);
        auto up=glm::make_vec3(camera.up);
        require(glm::distance(eye,target)>1e-6f,"zero-length USD view");
        auto dir=glm::normalize(target-eye);
        if(glm::length(glm::cross(dir,up))<.0001f)up=std::abs(dir.y)<.99f?vec3(0,1,0):vec3(1,0,0);
        auto lens=glm::radians(camera.vertical_fov);
        auto projection=glm::perspectiveRH_ZO(lens,float(input.width)/input.height,camera.near_plane,camera.far_plane);
        projection[1][1]*=-1;
        auto vp=projection*glm::lookAtRH(eye,target,up);
        cut|=bool(f.camera_cut);
        auto view=f;
        std::copy_n(glm::value_ptr(eye),3,view.eye);
        live.update(view, last);
        auto overlay=std::static_pointer_cast<const StagePayload>(live.payload());
        const uint64_t revision=overlay ? overlay->revision : 0;
        const bool changed=liveRevision!=revision;
        if (!overlay || !overlay->alone)
            cache->request(eye,dir,input.height/(2*std::tan(lens*.5f)),cut);
        auto&s=slots[slot];
        if(s.submitted)visible=*static_cast<uint32_t*>(s.commands.mapped);
        upload(cmd,s,*snap,overlay);
        liveRevision=revision;
        active=s.count;
        stamp(1);
        Uniform u{};
        u.vp=kru&&cfg.jitter?Reconstruct::jitteredProjection(vp,input,frame):vp;
        u.inverseVP=glm::inverse(u.vp);
        vec3 sun=glm::normalize(m.sun);
        auto focus=eye+dir*30.f;
        u.shadow=glm::orthoRH_ZO(-82.f,82.f,-82.f,82.f,.1f,1000.f)*glm::lookAtRH(focus+sun*500.f,focus,std::abs(sun.y)<.99?vec3(0,1,0):vec3(1,0,0));
        u.eye=vec4(eye,f.seconds);u.sun=vec4(sun,0);u.power=vec4(m.power,0);
        u.size={input.width,input.height,skyWidth,skyHeight};
        auto useCount=compact&&s.clusters<=ctx.props.limits.maxDrawIndirectCount;
        const uint32_t effectiveEffects =
            ((f.effects & VERA_SHADOW) && rtQuality[0] ? uint32_t(VERA_SHADOW) : 0u) |
            ((f.effects & VERA_REFLECTION) && rtQuality[1] ? uint32_t(VERA_REFLECTION) : 0u) |
            ((f.effects & VERA_AO) && rtQuality[2] ? uint32_t(VERA_AO) : 0u) |
            ((f.effects & VERA_GI) && rtQuality[3] ? uint32_t(VERA_GI) : 0u);
        u.state={s.clusters,useCount?1u:0u,packControls(effectiveEffects),frame};
        if(sparse)sampling.update(f.budget_ms,last,traceTime,cut);
        auto grid=sparse?sampling.active():SparseGrid{{1,1},input};
        auto off=grid.offset(frame);
        u.grid={grid.step.width,grid.step.height,uint32_t(off.x),uint32_t(off.y)};
        u.options={cfg.temporal,uint32_t(std::min<size_t>(32,m.lights.size())),grid.extent.width,grid.extent.height};
        std::copy_n(m.lights.begin(),u.options.y,u.lights);
        memcpy(s.uniform.mapped,&u,sizeof(u));
        descriptors(s,depth);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&s.set,0,nullptr);
        vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,layout,0,1,&s.set,0,nullptr);
        vkCmdBindIndexBuffer(cmd,arena.buffer.buffer,0,VK_INDEX_TYPE_UINT32);
        vkCmdFillBuffer(cmd,s.commands.buffer,0,4,0);
        barrier(cmd,VK_PIPELINE_STAGE_2_TRANSFER_BIT,VK_ACCESS_2_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_READ_BIT|VK_ACCESS_2_SHADER_WRITE_BIT);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,cull);
        vkCmdDispatch(cmd,(s.clusters+63)/64,1,1);
        barrier(cmd,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT|VK_PIPELINE_STAGE_2_HOST_BIT,VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT|VK_ACCESS_2_HOST_READ_BIT);
        auto indirectDraw=[&](Buffer&b,uint32_t total,uint32_t offset){
            for(uint32_t start=0;start<total;){
                uint32_t n=std::min(total-start,ctx.props.limits.maxDrawIndirectCount);
                vkCmdDrawIndexedIndirect(cmd,b.buffer,offset+20*start,n,20);
                start+=n;
            }
        };
        if(!(effectiveEffects&VERA_SHADOW)){
            beginPass(cmd,nullptr,shadow);
            viewport(cmd,shadow.extent);
            vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,shadowPass);
            indirectDraw(s.shadowCommands,s.count,0);
            vkCmdEndRendering(cmd);
            shadow.barrier(cmd,depthLayout,readOnly);
        }else if(!frame)shadow.barrier(cmd,VK_IMAGE_LAYOUT_UNDEFINED,readOnly);
        stamp(2);
        beginPass(cmd,&surface,depth);
        viewport(cmd,input);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,visibility);
        if(useCount)vkCmdDrawIndexedIndirectCount(cmd,s.commands.buffer,4,s.commands.buffer,0,s.clusters,20);
        else indirectDraw(s.commands,s.clusters,4);
        vkCmdEndRendering(cmd);
        surface.barrier(cmd,colorLayout,readOnly);depth.barrier(cmd,depthLayout,readOnly);
        stamp(3);
        if(effectiveEffects){
            barrier(cmd,VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,VK_ACCESS_2_SHADER_READ_BIT,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_WRITE_BIT);
            vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,trace);
            vkCmdDispatch(cmd,(grid.extent.width+7)/8,(grid.extent.height+7)/8,1);
            barrier(cmd,VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,VK_ACCESS_2_SHADER_WRITE_BIT,VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,VK_ACCESS_2_SHADER_READ_BIT);
        }
        if(sparse&&f.budget_ms>0)stamp(8);
        color.barrier(cmd,VK_IMAGE_LAYOUT_UNDEFINED,colorLayout);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView=color.view;ca.imageLayout=colorLayout;ca.loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;ca.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
        info.renderArea.extent=input;info.layerCount=info.colorAttachmentCount=1;info.pColorAttachments=&ca;
        vkCmdBeginRendering(cmd,&info);
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_GRAPHICS,shade);
        vkCmdDraw(cmd,3,1,0,0);
        vkCmdEndRendering(cmd);
        stamp(4);stamp(5);
        if(kru){
            color.barrier(cmd,colorLayout,readOnly);
            out.barrier(cmd,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_GENERAL);
            kru->record(cmd,slot,color.view,depth.view,out.view,previous,vp,frame,cfg.temporal-1,cut||changed,cfg.jitter,motion);
        }else depth.barrier(cmd,readOnly,depthLayout);
        stamp(6);
        for(unsigned i=0;i<4;i++)metrics.rates[i]=(f.effects&(1u<<i))?float(grid.sites())/(input.width*input.height):0;
        metrics.selected_path=VERA_INDIRECT;metrics.revision=snap->generation+revision;
        metrics.bytes_read=snap->read;metrics.missing_pages=snap->pending;
        metrics.ray_bytes=rt?acceleration->memory.used+acceleration->scratch.size:0;
        metrics.ram_bytes=snap->ram+fixed+(overlay?overlay->bytes:0);
        metrics.vram_bytes=fixed+arena.used+metrics.ray_bytes;
        previous=vp;cut=false;frame++;s.submitted=true;
    }
};
Stage::Stage(Context&c,const VeraConfig&cfg,VkExtent2D in,VkExtent2D out,const char*cache,const char*camera)
    :impl(std::make_unique<Impl>(c,cfg,in,out,cache,camera)){}
Stage::~Stage()=default;
LiveAssets& Stage::live(){return impl->live;}
void Stage::record(VkCommandBuffer c,VkQueryPool q,uint32_t i,Image&color,Image&depth,Image&out,
                   const VeraFrame&f,VeraMetrics&m,double last,double trace,VkImageView motion){
    impl->record(c,q,i,color,depth,out,f,m,last,trace,motion);
}
VeraCamera Stage::camera(uint32_t i)const{return impl->cache->snapshot()->manifest->cameras.at(i);}
void Stage::select(const char*n){impl->select(n);}
void Stage::setRTQuality(const uint32_t quality[4]){for(int i=0;i<4;i++)impl->rtQuality[i]=quality[i];}
void Stage::getRTQuality(uint32_t quality[4]) const noexcept{for(int i=0;i<4;i++)quality[i]=impl->rtQuality[i];}
void Stage::control(bool paused,bool evict){impl->cache->control(paused,evict);}
VeraSceneStatus Stage::status()const{
    auto snap=impl->cache->snapshot();auto&m=*snap->manifest;
    return {uint32_t(m.cameras.size()),m.complete,m.revision,impl->active,impl->visible,
            m.groups,m.total,uint32_t(snap->pages.size()),uint32_t(m.meshes.size()),
            snap->reloads,snap->importer,snap->evictions,snap->physical};
}
}
