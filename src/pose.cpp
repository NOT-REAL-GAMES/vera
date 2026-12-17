#include "pose.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <unordered_map>

namespace vera::assets {
namespace {
void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}

Mat4 multiply(const Mat4 &a, const Mat4 &b) {
    Mat4 out{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) {
            float sum = 0;
            for (int k = 0; k < 4; ++k)
                sum += a[r * 4 + k] * b[k * 4 + c];
            out[r * 4 + c] = sum;
        }
    return out;
}

Mat4 trsMatrix(const float t[3], const float r[4], const float s[3]) {
    float x = r[0], y = r[1], z = r[2], w = r[3];
    const float n = std::sqrt(x * x + y * y + z * z + w * w);
    check(n > 1e-8f, "Invalid rotation quaternion");
    x /= n;
    y /= n;
    z /= n;
    w /= n;
    const float rot[3][3] = {
        {1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
        {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
        {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)},
    };
    Mat4 m{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col)
            m[row * 4 + col] = rot[row][col] * s[col];
    m[3] = t[0];
    m[7] = t[1];
    m[11] = t[2];
    m[15] = 1;
    return m;
}

Mat4 inverseBindRowMajor(const std::array<float, 16> &stored) {
    Mat4 m{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            m[r * 4 + c] = stored[c * 4 + r];
    return m;
}

void sample(const ActorSampler &s, float when, bool rotation, std::vector<float> &out) {
    const std::size_t n = s.times.size(), w = s.width;
    check(n && w, "Invalid animation sampler");
    check(s.values.size() == n * w * (s.interpolation == 2 ? 3 : 1), "Invalid animation sampler count");
    out.resize(w);
    auto row = [&](std::size_t r) { return s.values.data() + r * w; };
    if (n == 1) {
        const float *p = row(s.interpolation == 2 ? 1 : 0);
        std::memcpy(out.data(), p, w * sizeof(float));
        return;
    }
    std::size_t i = std::size_t(std::upper_bound(s.times.begin(), s.times.end(), when) - s.times.begin());
    i = i ? i - 1 : 0;
    if (i > n - 2)
        i = n - 2;
    const float dt = s.times[i + 1] - s.times[i];
    const float u = std::clamp((when - s.times[i]) / dt, 0.f, 1.f);
    if (s.interpolation == 1) {
        const float *p = row(i + (u == 1.f ? 1 : 0));
        std::memcpy(out.data(), p, w * sizeof(float));
        return;
    }
    if (s.interpolation == 2) {
        const float *p = row(i * 3 + 1), *m = row(i * 3 + 2), *q = row(i * 3 + 3), *l = row(i * 3 + 4);
        const float u2 = u * u, u3 = u2 * u;
        const float h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u;
        const float h01 = 3 * u2 - 2 * u3, h11 = u3 - u2;
        for (std::size_t c = 0; c < w; ++c)
            out[c] = h00 * p[c] + h10 * dt * m[c] + h01 * l[c] + h11 * dt * q[c];
        return;
    }
    check(s.interpolation == 0, "Unsupported animation interpolation");
    const float *p = row(i), *q = row(i + 1);
    if (rotation) {
        float dot = 0;
        for (std::size_t c = 0; c < w; ++c)
            dot += p[c] * q[c];
        float sign = 1;
        if (dot < 0) {
            dot = -dot;
            sign = -1;
        }
        if (dot < .9995f) {
            const float a = std::acos(std::clamp(dot, -1.f, 1.f));
            const float sa = std::sin(a);
            const float w0 = std::sin((1 - u) * a) / sa, w1 = std::sin(u * a) / sa;
            for (std::size_t c = 0; c < w; ++c)
                out[c] = w0 * p[c] + w1 * sign * q[c];
        } else {
            for (std::size_t c = 0; c < w; ++c)
                out[c] = p[c] + u * (sign * q[c] - p[c]);
        }
        return;
    }
    for (std::size_t c = 0; c < w; ++c)
        out[c] = p[c] + u * (q[c] - p[c]);
}
} // namespace

Pose evaluate(const Actor &actor, int clipIndex, float seconds) {
    Pose pose;
    PoseScratch scratch;
    evaluate(actor, clipIndex, seconds, pose, scratch);
    return pose;
}

void evaluate(const Actor &actor, int clipIndex, float seconds, Pose &pose, PoseScratch &scratch) {
    const std::size_t n = actor.nodes.size();
    check(n && actor.mesh_node < n, "Invalid actor skeleton");
    auto &translation = scratch.translation;
    auto &rotation = scratch.rotation;
    auto &scale = scratch.scale;
    translation.resize(n);
    rotation.resize(n);
    scale.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const auto &node = actor.nodes[i];
        std::memcpy(translation[i].data(), node.translation, 12);
        std::memcpy(rotation[i].data(), node.rotation, 16);
        std::memcpy(scale[i].data(), node.scale, 12);
    }
    pose.weights.assign(actor.default_weights.begin(), actor.default_weights.end());
    if (clipIndex >= 0 && std::size_t(clipIndex) < actor.clips.size()) {
        const auto &clip = actor.clips[clipIndex];
        auto &nodeMap = scratch.nodeMap;
        if (nodeMap.size() != n) {
            nodeMap.clear();
            nodeMap.reserve(n);
            for (std::size_t i = 0; i < n; ++i)
                nodeMap.emplace_back(actor.nodes[i].gltf_index, i);
            // Stable order keeps the first actor node for a repeated glTF index.
            std::stable_sort(nodeMap.begin(), nodeMap.end(),
                             [](const auto &a, const auto &b) { return a.first < b.first; });
        }
        const int meshGltf = actor.nodes[actor.mesh_node].gltf_index;
        auto &value = scratch.value;
        for (const auto &channel : clip.channels) {
            const int target = int(channel.target_node);
            auto it = std::lower_bound(nodeMap.begin(), nodeMap.end(), target,
                                       [](const auto &entry, int key) { return entry.first < key; });
            if (it == nodeMap.end() || it->first != target)
                continue;
            const std::size_t ni = it->second;
            check(channel.sampler < clip.samplers.size(), "Invalid animation channel");
            const auto &sampler = clip.samplers[channel.sampler];
            sample(sampler, seconds, channel.path == 1, value);
            if (channel.path == 3) {
                if (target == meshGltf) {
                    check(value.size() == pose.weights.size(), "Invalid weights animation width");
                    pose.weights.assign(value.begin(), value.end());
                }
            } else if (channel.path == 0) {
                check(value.size() == 3, "Invalid translation animation width");
                std::memcpy(translation[ni].data(), value.data(), 12);
            } else if (channel.path == 1) {
                check(value.size() == 4, "Invalid rotation animation width");
                std::memcpy(rotation[ni].data(), value.data(), 16);
            } else if (channel.path == 2) {
                check(value.size() == 3, "Invalid scale animation width");
                std::memcpy(scale[ni].data(), value.data(), 12);
            } else {
                check(false, "Invalid animation channel path");
            }
        }
    }
    auto &globals = scratch.globals;
    auto &state = scratch.state;
    globals.resize(n);
    state.assign(n, 0);
    auto get = [&](auto &&self, std::size_t i) -> const Mat4 & {
        if (state[i] == 2)
            return globals[i];
        check(state[i] == 0, "Actor node cycle");
        state[i] = 1;
        const Mat4 local = trsMatrix(translation[i].data(), rotation[i].data(), scale[i].data());
        const int parent = actor.nodes[i].parent;
        globals[i] = parent < 0 ? local : multiply(self(self, std::size_t(parent)), local);
        state[i] = 2;
        return globals[i];
    };
    for (std::size_t i = 0; i < n; ++i)
        get(get, i);
    pose.joints.resize(actor.joint_nodes.size());
    for (std::size_t j = 0; j < actor.joint_nodes.size(); ++j) {
        check(actor.joint_nodes[j] < n && j < actor.inverse_bind.size(), "Invalid actor joint");
        pose.joints[j] = multiply(globals[actor.joint_nodes[j]], inverseBindRowMajor(actor.inverse_bind[j]));
    }
}

Pose skinFromGlobals(const Actor &actor, const float *globals4x4, std::uint32_t count) {
    check(count == actor.joint_nodes.size() && count == actor.inverse_bind.size(), "Joint count mismatch");
    check(count == 0 || globals4x4, "Missing joint matrices");
    Pose pose;
    pose.weights = actor.default_weights;
    pose.joints.resize(count);
    for (std::uint32_t j = 0; j < count; ++j) {
        Mat4 global{};
        std::memcpy(global.data(), globals4x4 + std::size_t(j) * 16, 64);
        pose.joints[j] = multiply(global, inverseBindRowMajor(actor.inverse_bind[j]));
    }
    return pose;
}

void deform(const Actor &actor, const Pose &pose, std::vector<Vertex> &out) {
    const std::size_t n = actor.vertices.size();
    check(actor.joints.size() == n && actor.weights.size() == n, "Invalid actor skin stream");
    std::vector<float> pos(n * 3), nrm(n * 3);
    for (std::size_t i = 0; i < n; ++i) {
        std::memcpy(&pos[i * 3], actor.vertices[i].position, 12);
        std::memcpy(&nrm[i * 3], actor.vertices[i].normal, 12);
    }
    for (std::size_t t = 0; t < actor.targets.size(); ++t) {
        const float w = t < pose.weights.size() ? pose.weights[t] : 0.f;
        if (w == 0)
            continue;
        const auto &target = actor.targets[t];
        check(target.vertices.size() * 3 == target.position_delta.size() &&
                    target.vertices.size() * 3 == target.normal_delta.size(),
                "Invalid actor morph target");
        for (std::size_t k = 0; k < target.vertices.size(); ++k) {
            const std::size_t vi = target.vertices[k];
            check(vi < n, "Actor morph vertex out of range");
            for (int c = 0; c < 3; ++c) {
                pos[vi * 3 + c] += w * target.position_delta[k * 3 + c];
                nrm[vi * 3 + c] += w * target.normal_delta[k * 3 + c];
            }
        }
    }
    out.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        Mat4 blended{};
        for (int k = 0; k < 4; ++k) {
            const float w = actor.weights[i][k];
            if (w == 0)
                continue;
            const std::size_t j = actor.joints[i][k];
            check(j < pose.joints.size(), "Actor joint index out of range");
            for (int q = 0; q < 16; ++q)
                blended[q] += w * pose.joints[j][q];
        }
        const float x = pos[i * 3], y = pos[i * 3 + 1], z = pos[i * 3 + 2];
        const float nx = nrm[i * 3], ny = nrm[i * 3 + 1], nz = nrm[i * 3 + 2];
        float p[3], v[3];
        for (int r = 0; r < 3; ++r) {
            p[r] = blended[r * 4] * x + blended[r * 4 + 1] * y + blended[r * 4 + 2] * z + blended[r * 4 + 3];
            v[r] = blended[r * 4] * nx + blended[r * 4 + 1] * ny + blended[r * 4 + 2] * nz;
        }
        const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        const float d = std::max(len, 1e-20f);
        out[i] = actor.vertices[i];
        std::memcpy(out[i].position, p, 12);
        for (int r = 0; r < 3; ++r)
            out[i].normal[r] = v[r] / d;
    }
}
} // namespace vera::assets
