#pragma once
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <vera/material.hpp>

namespace vera::assets {
struct Vertex {
    float position[3], normal[3], uv[2];
    std::uint32_t material;
};
static_assert(sizeof(Vertex) == 36);

struct Scene {
    std::vector<Vertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<Material> materials;
    std::vector<std::uint32_t> texels; // sRGB RGBA8 in increasing byte order
    std::uint64_t revision = 0;
};

// Merge a validated snapshot, relocating vertex, texel and material-program offsets.
void appendScene(const std::shared_ptr<Scene> &dst, const Scene &src);

struct ActorNode {
    std::int32_t parent = -1, gltf_index = -1;
    float translation[3]{}, rotation[4]{0, 0, 0, 1}, scale[3]{1, 1, 1};
    std::string name;
};
struct ActorSampler {
    std::uint32_t interpolation = 0, width = 0;
    std::vector<float> times, values;
};
struct ActorChannel {
    std::uint32_t target_node = 0, path = 0, sampler = 0;
};
struct ActorClip {
    std::string name;
    std::vector<ActorSampler> samplers;
    std::vector<ActorChannel> channels;
};
struct ActorTarget {
    std::vector<std::uint32_t> vertices;
    std::vector<float> position_delta, normal_delta; // three floats per vertex
};
struct Actor {
    std::string name;
    std::vector<Vertex> vertices; // bind pose in mesh space, local material index
    std::vector<std::uint32_t> indices;
    std::vector<Material> materials;
    std::vector<std::uint32_t> texels;
    std::vector<std::array<std::uint16_t, 4>> joints;
    std::vector<std::array<float, 4>> weights;
    std::vector<ActorTarget> targets;
    std::vector<float> default_weights;
    std::vector<ActorNode> nodes;
    std::vector<std::uint32_t> joint_nodes; // actor node indices
    std::vector<std::array<float, 16>> inverse_bind; // column-major glTF order
    std::uint32_t mesh_node = 0;
    std::vector<ActorClip> clips;
    float bind_center[3]{}, bind_radius{};
    float animated_center[3]{}, animated_radius{};
    std::uint64_t bytes() const;
};
struct Actors {
    std::vector<Actor> list;
    std::uint64_t bytes() const;
};

struct Budgets {
    std::uint64_t ram = 8ull << 30;
    std::uint64_t vram = 4ull << 30;
    float near_distance = 35.f;
    float far_distance = 100.f;
    float prefetch_seconds = .5f;
    std::uint64_t max_buffer_bytes = UINT32_MAX;
    bool resident = false; // load only the finest level and keep it pinned
};

struct Stats {
    std::uint64_t coarse_bytes{}, ram_bytes{}, vram_bytes{};
    std::uint64_t bytes_read{}, pages_read{}, evictions{}, errors{}, revision{};
    std::uint32_t total_pages{}, resident_pages{}, desired_pages{}, fallback_pages{};
    bool busy{};
    std::uint64_t unique_bytes_read{};
    std::uint64_t actor_bytes{};
};

// Decode complete districts in file order with bounded memory. The callback
// receives cumulative counters. Return false to end after this district.
struct SweepStats {
    std::uint32_t district{};
    std::uint64_t pages{}, bytes{}, decoded_bytes{}, texel_sum{}, peak_page_bytes{};
};
void sweep(const std::filesystem::path &file, const std::function<bool(const SweepStats &)> &visit);

struct Camera;
class Stream {
    struct Impl;
    std::unique_ptr<Impl> impl;

  public:
    // Reads the complete coarse world before returning. All finer I/O runs on
    // a background worker. Release stale snapshots after handing off uploads.
    explicit Stream(const std::filesystem::path &file, Budgets budgets = {});
    ~Stream();
    Stream(const Stream &) = delete;
    Stream &operator=(const Stream &) = delete;
    std::shared_ptr<const Scene> snapshot() const;
    std::shared_ptr<const Scene> coarse() const;
    std::shared_ptr<const Actors> actors() const;
    void update(float x, float y, float z, float vx = 0, float vy = 0, float vz = 0);
    // Refine nearest pages up to this many new decoded bytes per request.
    // Always permit the first page so an oversized tile can make progress.
    void updateBudgeted(float x, float y, float z, std::uint64_t bytes,
                        float vx = 0, float vy = 0, float vz = 0);
    Stats stats() const;
    Camera camera(double seconds) const;
    std::uint32_t districts() const;
    void pause(bool paused);
    void evict();
};

struct Camera {
    float eye[3], target[3];
    std::uint32_t environment;
};
Camera route(double seconds); // five 10-second segments, repeated
} // namespace vera::assets
