#pragma once
#include <vera/assets.hpp>
#include <vera/vera.h>
#include <glm/glm.hpp>

namespace vera {
// An immutable input to a draw revision. Multiple instances may share a scene.
// Animated parts are sampled in mesh space before the placement is applied.
struct LiveMesh {
    std::shared_ptr<const assets::Scene> scene;
    glm::mat4 transform;
    uint64_t id;
};
struct LivePayload {
    virtual ~LivePayload() = default;
};

// Owned by the scene. The render thread is the sole publisher. Loader and
// draw preparation never hold a lock that submission has to wait on.
class LiveAssets {
    struct Impl;
    std::unique_ptr<Impl> impl;
  public:
    using Build = std::function<std::shared_ptr<LivePayload>(const std::vector<LiveMesh>&, bool, uint64_t)>;
    LiveAssets();
    ~LiveAssets();
    void init(const VeraConfig &, uint64_t maxBuffer, Build);
    void submit(uint64_t id, uint64_t revision, const char *path, const float *matrix, bool alone);
    VeraAssetStatus status(uint64_t id);
    void commit(uint64_t id);
    void cancel(uint64_t id);
    void clear();
    void remove(uint64_t id);
    void transform(uint64_t id, const float *matrix);
    VeraActorInfo actorInfo(uint64_t id, uint32_t part) const;
    void play(uint64_t id, uint32_t part, uint32_t clip, bool loop);
    void pose(uint64_t id, uint32_t part, const float *matrix, bool visible);
    void update(const VeraFrame &, double gpuMs);
    void metrics(VeraMetrics &) const;
    void control(bool paused, bool evict);
    std::shared_ptr<LivePayload> payload() const;
    bool alone() const;
};
}
