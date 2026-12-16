#pragma once
#include <vera/vera.h>
#include <glm/glm.hpp>
#include <filesystem>
#include <memory>
#include <unordered_map>
#include <vector>
#include <array>
#include <string>

namespace vera::stage {
constexpr uint32_t maxClusters=262144, maxTriangles=12000000;
namespace fs = std::filesystem;
struct Mesh {
    uint64_t offset{}, texture{};
    uint32_t vertices{}, indices{}, width{}, height{};
    bool cutout{}; // alpha-tested impostor cards whose texture other meshes may share
    uint64_t geometryBytes() const { return vertices * 32ull + indices * 4ull; }
    uint64_t textureBytes() const { return width * 4ull * height; }
};
struct Cell {
    glm::vec3 center;
    float radius, error;
    uint32_t coarse;
    uint64_t offset;
    uint32_t count;
};
struct Instance {
    uint32_t mesh;
    float transform[12];
};
static_assert(sizeof(Instance)==52);
struct Rect { glm::vec4 center, normal, energy; };
struct Manifest {
    uint32_t revision{}, complete{}, groups{}, total{};
    std::vector<VeraCamera> cameras;
    glm::vec3 sun{.3,.85,.4}, power{3,2.8,2.5};
    std::vector<Rect> lights;
    std::vector<Cell> cells;
    std::unordered_map<uint32_t,Mesh> meshes;
    bool sky{};
};
bool isStage(const fs::path&);
bool isSource(const fs::path&);
Manifest inspect(const fs::path&);
int streamTool(int argc, char**argv);

struct Cluster { glm::vec4 sphere; uint32_t first,count; };
// Texels live apart from geometry, so every page that names the same offset shares them.
struct Texture {
    uint64_t offset{};
    std::vector<uint32_t> data;
};
struct Page {
    Mesh info;
    std::vector<uint32_t> data;
    std::vector<Cluster> clusters;
    std::shared_ptr<const Texture> texture;
    uint64_t bytes() const { return data.size()*4+clusters.size()*sizeof(Cluster); }
};
struct Detail {
    uint32_t cell;
    std::vector<Instance> instances;
};
struct Snapshot {
    std::shared_ptr<const Manifest> manifest;
    std::unordered_map<uint32_t,std::shared_ptr<const Page>> pages;
    std::vector<std::shared_ptr<const Detail>> detail;
    uint64_t read{}, ram{}, evictions{}, reloads{}, physical{}, importer{};
    uint32_t pending{};
    uint64_t generation{};
};
class Cache {
    struct Impl;
    std::unique_ptr<Impl> impl;
public:
    Cache(const char*scene,const char*dest,uint64_t ram,uint64_t geoBudget,uint32_t maxInstances);
    ~Cache();
    fs::path path() const;
    std::shared_ptr<const Snapshot> snapshot() const;
    void request(glm::vec3 eye,glm::vec3 forward,float pixels,bool cut);
    void control(bool pause,bool evict);
};
}
