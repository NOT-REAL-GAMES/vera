#include "live_assets.hpp"
#include "pose.hpp"
#include <glm/ext.hpp>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <map>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace vera {
namespace {
using Scene = assets::Scene;
void check(bool valid, const char *reason) {
    if (!valid)
        throw std::runtime_error(reason);
}

glm::mat4 matrixOf(const float *m) {
    if (!m)
        return glm::mat4(1);
    check(std::all_of(m, m + 16, [](float v) { return std::isfinite(v); }) &&
              m[12] == 0 && m[13] == 0 && m[14] == 0 && m[15] == 1, "Invalid placement matrix");
    auto matrix = glm::transpose(glm::make_mat4(m));
    check(std::isfinite(glm::determinant(glm::mat3(matrix))), "Invalid placement scale");
    return matrix;
}

struct Part {
    glm::mat4 matrix{1};
    int clip = -1;
    bool visible = true, loop = false, ended = false;
    std::optional<float> start;
};

struct Placement {
    uint64_t id{}, revision{};
    glm::mat4 matrix{1};
    std::string source;
    std::shared_ptr<assets::Stream> stream;
    std::shared_ptr<const Scene> snapshot;
    std::vector<Part> parts;
    glm::vec3 center{};
    float radius{};
    bool committed = false;

    const assets::Actor &actor(size_t i) const {
        check(i < parts.size(), "Invalid placement part");
        return stream->actors()->list[i];
    }
    void load(assets::Budgets budget, glm::vec3 eye, uint64_t warmup, const std::atomic<bool> &stale) {
        if (!stream) {
            stream = std::make_shared<assets::Stream>(source, budget);
            // Keep the preceding preview visible while warming one bounded
            // batch of nearby detail. Never wait for full residency.
            if (warmup && !stale && stream->stats().total_pages) {
                const glm::vec3 local = glm::inverse(matrix) * glm::vec4(eye, 1);
                if (std::isfinite(local.x + local.y + local.z)) {
                    stream->updateBudgeted(local.x, local.y, local.z, warmup);
                    while (!stale && stream->stats().busy)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    check(!stream->stats().errors, "Could not read detail pages");
                }
            }
        }
        snapshot = stream->snapshot();
        if (auto actors = stream->actors())
            for (const auto &actor : actors->list) {
                auto &part = parts.emplace_back();
                if (!actor.clips.empty())
                    part.clip = 0;
            }
        check(!snapshot->indices.empty() || !parts.empty(), "No geometry in asset");
    }
    // Sample all parts at exactly the same instant, on the build worker.
    void draw(std::vector<LiveMesh> &meshes, float now) {
        const auto first = meshes.size();
        if (!snapshot->indices.empty())
            meshes.push_back({snapshot, matrix, id});
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto &part = parts[i];
            if (!part.visible)
                continue;
            const auto &a = actor(i);
            float when = part.start ? std::max(0.f, now - *part.start) : 0;
            if (part.clip >= 0 && part.loop) {
                float begin = INFINITY, end = -INFINITY;
                for (auto &s : a.clips[part.clip].samplers)
                    if (!s.times.empty()) {
                        begin = std::min(begin, s.times.front());
                        end = std::max(end, s.times.back());
                    }
                if (end > begin && when > end)
                    when = begin + std::fmod(when - begin, end - begin);
            }
            auto posed = std::make_shared<Scene>();
            assets::deform(a, assets::evaluate(a, part.clip, when), posed->vertices);
            posed->indices = a.indices;
            posed->materials = a.materials;
            posed->texels = a.texels;
            meshes.push_back({std::move(posed), matrix * part.matrix, id});
        }
        if (!committed && first < meshes.size()) {
            glm::vec3 lo(INFINITY), hi(-INFINITY);
            for (size_t i = first; i < meshes.size(); ++i)
                for (const auto &v : meshes[i].scene->vertices) {
                    const glm::vec3 p = meshes[i].transform * glm::vec4(glm::make_vec3(v.position), 1);
                    lo = glm::min(lo, p);
                    hi = glm::max(hi, p);
                }
            center = (lo + hi) * .5f;
            radius = glm::length(hi - center);
        }
    }
};
using Placements = std::map<uint64_t, Placement>;
struct Frame {
    std::shared_ptr<LivePayload> payload;
    bool alone = false;
};
struct Result {
    Frame frame;
    std::optional<Placement> candidate;
};
struct Attempt {
    uint64_t id{}, revision{};
    bool alone = false;
    Frame rollback;
    std::optional<Placement> preview;
    std::string error;
    bool pending = false;
};
} // namespace

struct LiveAssets::Impl {
    assets::Budgets budget;
    Build build;
    Placements placed;
    Frame current;
    std::optional<Attempt> attempt;
    float seconds = 0;
    uint64_t serial = 0;
    bool dirty = false, paused = false;
    uint32_t uploadFailures = 0;
    glm::vec3 eye{};
    uint64_t nextStream = 0, pageBytes = 8ull << 20;
    std::shared_ptr<std::atomic<bool>> stale;
    // Keep ownership of any obsolete async states until the workers exit.
    // Destroying the last future earlier would make cancel wait for I/O.
    std::vector<std::future<Result>> discarded;
    std::future<Result> job;

    Placement &editable(uint64_t id) {
        check(!attempt || attempt->id != id, "Placement is being imported");
        auto i = placed.find(id);
        check(i != placed.end(), "Unknown placement");
        return i->second;
    }
    const Placement &lookup(uint64_t id) const {
        if (attempt && attempt->id == id && attempt->preview)
            return *attempt->preview;
        auto i = placed.find(id);
        check(i != placed.end(), "Unknown placement");
        return i->second;
    }
    static bool ready(const std::future<Result> &f) {
        return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }
    void discard() {
        if (job.valid()) {
            *stale = true;
            discarded.push_back(std::move(job));
        }
    }
    // Stream destruction joins a page reader. Retire old versions off the
    // submission thread, including a complete world during an open-alone swap.
    template<class T> void retire(T &value) {
        discarded.emplace_back(std::async(std::launch::async, [old = std::move(value)]() mutable {
            old = {};
            return Result{};
        }));
    }
    void launch(std::optional<Placement> candidate = {}) {
        bool replacing = attempt && attempt->alone && (candidate || attempt->preview);
        bool alone = replacing || current.alone;
        auto inputs = replacing ? Placements{} : placed;
        if (!candidate && attempt && attempt->preview)
            inputs[attempt->id] = *attempt->preview;
        if (candidate)
            inputs.erase(candidate->id);
        auto limits = budget;
        if (candidate) {
            // Immutable versions can share page data and actor definitions.
            // Clips, transforms and placement lifetimes stay independent.
            std::unordered_set<const assets::Stream *> seen;
            auto reserve = [&](const Placement &p) {
                if (p.source == candidate->source)
                    candidate->stream = p.stream;
                if (seen.insert(p.stream.get()).second) {
                    auto stats = p.stream->stats();
                    limits.ram -= std::min(limits.ram, stats.ram_bytes);
                    limits.vram -= std::min(limits.vram, stats.vram_bytes);
                }
            };
            for (auto &[id, p] : placed)
                reserve(p);
            if (attempt->preview)
                reserve(*attempt->preview);
        }
        stale = std::make_shared<std::atomic<bool>>(false);
        job = std::async(std::launch::async,
            [inputs = std::move(inputs), candidate = std::move(candidate), alone, stale = stale, eye = eye,
             warmup = !paused && attempt && attempt->preview ? pageBytes : 0,
             build = build, now = seconds, ticket = ++serial, limits]() mutable {
                Result result;
                std::vector<LiveMesh> meshes;
                if (candidate)
                    candidate->load(limits, eye, warmup, *stale);
                if (*stale)
                    return result;
                for (auto &[id, item] : inputs)
                    item.draw(meshes, now);
                if (candidate) {
                    candidate->draw(meshes, now);
                    result.candidate = std::move(candidate);
                }
                result.frame.alone = alone;
                if (!*stale && (!meshes.empty() || alone))
                    result.frame.payload = build(meshes, alone, ticket);
                return result;
            });
        dirty = false;
    }
    void poll(bool fromStatus) {
        std::erase_if(discarded, [](auto &old) { return ready(old); });
        // The editor samples readiness before choosing the camera and routing
        // controls. Do not switch a preview between that point and submission.
        bool incoming = attempt && attempt->pending;
        if (job.valid() && (!incoming || fromStatus) && ready(job)) {
            try {
                auto result = job.get();
                if (result.candidate) {
                    if (attempt->preview)
                        retire(*attempt->preview);
                    attempt->preview = std::move(result.candidate);
                    attempt->pending = false;
                }
                current = std::move(result.frame);
            } catch (const std::exception &e) {
                if (incoming) {
                    attempt->pending = false;
                    attempt->error = e.what();
                } else {
                    ++uploadFailures;
                    std::fprintf(stderr, "Vera kept the previous live geometry: %s\n", e.what());
                }
            }
        }
        if (dirty && !job.valid())
            launch();
    }
    void change() {
        // Coalesce drag updates into the next snapshot. At most one builder
        // needs to finish before the most recent transform is picked up.
        dirty = true;
    }
};

LiveAssets::LiveAssets() : impl(std::make_unique<Impl>()) {}
LiveAssets::~LiveAssets() = default;
void LiveAssets::init(const VeraConfig &cfg, uint64_t maxBuffer, Build build) {
    auto &s = *impl;
    s.build = std::move(build);
    if (cfg.vram_bytes) s.budget.vram = cfg.vram_bytes;
    if (cfg.ram_bytes) s.budget.ram = cfg.ram_bytes;
    s.budget.max_buffer_bytes = maxBuffer;
}

void LiveAssets::submit(uint64_t id, uint64_t rev, const char *path, const float *matrix, bool alone) {
    auto &s = *impl;
    check(id && rev && path && *path, "Invalid import request");
    auto transform = matrixOf(matrix);
    if (s.attempt) {
        auto &a = *s.attempt;
        check(a.id == id && a.alone == alone && !a.pending && a.error.empty(), "Another import is active");
        check(rev > a.revision, "Stale import revision");
    } else {
        auto it = s.placed.find(id);
        check(it == s.placed.end() || it->second.revision < rev, "Stale placement revision");
        s.attempt.emplace();
        s.attempt->id = id;
        s.attempt->alone = alone;
        s.attempt->rollback = s.current;
    }
    s.discard();
    s.attempt->revision = rev;
    s.attempt->pending = true;
    Placement item;
    item.id = id;
    item.revision = rev;
    item.matrix = transform;
    item.source = path;
    try {
        s.launch(std::move(item));
    } catch (...) {
        s.attempt->pending = false;
        if (!s.attempt->preview)
            s.attempt.reset();
        throw;
    }
}

VeraAssetStatus LiveAssets::status(uint64_t id) {
    auto &s = *impl;
    s.poll(true);
    VeraAssetStatus status{};
    if (s.attempt && s.attempt->id == id) {
        const auto &a = *s.attempt;
        status.pending = a.pending;
        status.failed = !a.error.empty();
        std::snprintf(status.error, sizeof(status.error), "%s", a.error.c_str());
        if (!a.preview) return status;
    }
    const auto &item = s.lookup(id);
    status.revision = item.revision;
    status.actor_count = uint32_t(item.parts.size());
    status.committed = item.committed;
    std::copy_n(&item.center.x, 3, status.center);
    status.radius = item.radius;
    return status;
}

void LiveAssets::commit(uint64_t id) {
    auto &s = *impl;
    check(s.attempt && s.attempt->id == id && s.attempt->preview &&
          !s.attempt->pending && s.attempt->error.empty(), "Import is not ready");
    auto &a = *s.attempt;
    auto &item = *a.preview;
    item.committed = true;
    item.stream->pause(s.paused);
    if (a.alone && !s.placed.empty()) {
        s.retire(s.placed);
        s.placed.clear();
    } else if (auto old = s.placed.find(id); old != s.placed.end()) {
        s.retire(old->second);
    }
    s.placed.insert_or_assign(id, std::move(item));
    s.attempt.reset();
}
void LiveAssets::cancel(uint64_t id) {
    auto &s = *impl;
    check(s.attempt && s.attempt->id == id, "Unknown import");
    s.discard();
    s.current = std::move(s.attempt->rollback);
    if (s.attempt->preview)
        s.retire(*s.attempt->preview);
    s.attempt.reset();
    if (s.placed.empty() && !s.current.alone)
        s.current = {};
    s.dirty = !s.placed.empty() || s.current.alone;
}
void LiveAssets::clear() {
    auto &s = *impl;
    s.discard();
    if (s.attempt && s.attempt->preview)
        s.retire(*s.attempt->preview);
    s.attempt.reset();
    if (!s.placed.empty())
        s.retire(s.placed);
    s.placed.clear();
    s.current = {};
    s.dirty = false;
}
void LiveAssets::remove(uint64_t id) {
    auto &s = *impl;
    s.retire(s.editable(id));
    s.placed.erase(id);
    s.change();
}
void LiveAssets::transform(uint64_t id, const float *m) {
    auto &s = *impl;
    auto &item = s.editable(id);
    auto matrix = matrixOf(m);
    if (item.matrix != matrix) {
        item.matrix = matrix;
        s.change();
    }
}
VeraActorInfo LiveAssets::actorInfo(uint64_t id, uint32_t part) const {
    auto &a = impl->lookup(id).actor(part);
    VeraActorInfo info{};
    std::snprintf(info.name, sizeof(info.name), "%s", a.name.c_str());
    info.joint_count = uint32_t(a.joint_nodes.size());
    info.target_count = uint32_t(a.targets.size());
    info.clip_count = uint32_t(a.clips.size());
    return info;
}
void LiveAssets::play(uint64_t id, uint32_t part, uint32_t clip, bool loop) {
    auto &item = impl->editable(id);
    check(clip == VERA_ACTOR_CLIP_NONE || clip < item.actor(part).clips.size(), "Invalid clip");
    auto &p = item.parts.at(part);
    p.clip = clip == VERA_ACTOR_CLIP_NONE ? -1 : int(clip);
    p.start.reset();
    p.ended = false;
    p.loop = loop;
    impl->change();
}
void LiveAssets::pose(uint64_t id, uint32_t part, const float *m, bool visible) {
    auto &p = impl->editable(id).parts.at(part);
    auto matrix = matrixOf(m);
    if (p.matrix != matrix || p.visible != visible) {
        p.matrix = matrix;
        p.visible = visible;
        impl->change();
    }
}
void LiveAssets::update(const VeraFrame &f, double gpuMs) {
    auto &s = *impl;
    s.seconds = f.seconds;
    s.eye = glm::make_vec3(f.eye);
    const bool slow = f.budget_ms > 0 && gpuMs > f.budget_ms;
    s.pageBytes = (slow ? 1ull : 8ull) << 20;
    s.poll(false);
    if (s.attempt && s.attempt->alone && s.attempt->preview)
        return;
    // Spend one page budget per frame across the entire import queue. The
    // closest instance of an immutable asset drives its shared page requests.
    if (!s.placed.empty() && !s.paused) {
        auto slot = s.placed.upper_bound(s.nextStream);
        if (slot == s.placed.end()) slot = s.placed.begin();
        s.nextStream = slot->first;
        auto &stream = slot->second.stream;
        float best = INFINITY;
        glm::vec3 local{};
        for (auto &[id, item] : s.placed) {
            if (item.stream != stream || (s.attempt && id == s.attempt->id))
                continue;
            const glm::vec3 p = glm::inverse(item.matrix) * glm::vec4(s.eye, 1);
            const float distance = glm::length(p);
            if (distance < best) {
                best = distance;
                local = p;
            }
        }
        if (std::isfinite(best) && !stream->stats().busy)
            stream->updateBudgeted(local.x, local.y, local.z, s.pageBytes);
    }
    for (auto &[id, item] : s.placed) {
        if (s.attempt && id == s.attempt->id) continue;
        auto snapshot = item.stream->snapshot();
        if (snapshot != item.snapshot) {
            item.snapshot = std::move(snapshot);
            s.dirty = true;
        }
        for (size_t i = 0; i < item.parts.size(); ++i) {
            auto &part = item.parts[i];
            if (part.clip < 0 || !part.visible || part.ended)
                continue;
            if (!part.start)
                part.start = s.seconds;
            if (!part.loop) {
                float last = 0.f;
                for (auto &sampler : item.actor(i).clips[part.clip].samplers)
                    if (!sampler.times.empty())
                        last = std::max(last, sampler.times.back());
                part.ended = s.seconds - *part.start >= last;
            }
            s.dirty = true;
        }
    }
    if (!s.job.valid() && s.dirty)
        s.launch();
}
void LiveAssets::control(bool paused, bool evict) {
    auto &s = *impl;
    s.paused = paused;
    for (auto &[id, p] : s.placed) {
        p.stream->pause(paused);
        if (evict)
            p.stream->evict();
    }
}
void LiveAssets::metrics(VeraMetrics &m) const {
    m.upload_failures += impl->uploadFailures;
    std::unordered_set<const assets::Stream *> counted;
    auto add = [&](const Placement &p) {
        if (!counted.insert(p.stream.get()).second)
            return;
        auto stats = p.stream->stats();
        m.ram_bytes += stats.ram_bytes;
        m.bytes_read += stats.bytes_read;
        m.missing_pages += stats.fallback_pages;
        m.upload_failures += uint32_t(stats.errors);
    };
    for (const auto &[id, p] : impl->placed)
        add(p);
    if (impl->attempt && impl->attempt->preview)
        add(*impl->attempt->preview);
}
std::shared_ptr<LivePayload> LiveAssets::payload() const { return impl->current.payload; }
bool LiveAssets::alone() const { return impl->current.alone; }
} // namespace vera
