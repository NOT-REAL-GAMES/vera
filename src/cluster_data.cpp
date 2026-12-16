#include "cluster_data.hpp"
#include "cluster_mesh.hpp"

namespace vera {
uint32_t clusterCutoutStart(const assets::Scene &scene, std::span<const uint32_t> ordered) {
    using M = assets::Material;
    if (ordered.empty() || ordered.size() % 3 || ordered.size() > UINT32_MAX)
        throw std::runtime_error("invalid hybrid triangle list");
    size_t split = ordered.size();
    for (size_t i = 0; i < ordered.size(); i += 3) {
        const auto material = scene.vertices.at(ordered[i]).material;
        if (scene.vertices.at(ordered[i + 1]).material != material ||
            scene.vertices.at(ordered[i + 2]).material != material)
            throw std::runtime_error("mixed materials in hybrid triangle");
        const auto &m = scene.materials.at(material).values;
        const auto cutoff = m[M::alpha_cutoff];
        if (m[M::transmission_weight] != 0 || m[M::geometry_opacity] != 1 || !(cutoff >= 0 && cutoff <= 1))
            throw std::runtime_error("hybrid requires opaque and deterministic cutout geometry");
        if (cutoff > 0)
            split = std::min(i, split);
        else if (split != ordered.size())
            throw std::runtime_error("hybrid requires opaque triangles before cutouts");
    }
    if (!split || split == ordered.size())
        throw std::runtime_error("hybrid requires both opaque and cutout triangles");
    return uint32_t(split / 3);
}

namespace {
// The two BLASes may have different vertex IDs at the same UV seam. Use
// the same position weld as prepare(), then connect original indices to
// dense coordinates via the pre-clustering source triangle map.
void pinShared(cluster::Study &trial, const assets::Scene &scene, std::span<const uint32_t> ordered,
               std::span<const uint32_t> exactIndices) {
    if (exactIndices.size() % 3)
        throw std::runtime_error("invalid exact triangle list");
    std::vector<unsigned> root(scene.vertices.size());
    meshopt_generatePositionRemap(root.data(), scene.vertices[0].position, scene.vertices.size(),
                                  sizeof(assets::Vertex));
    std::vector<bool> exact(root.size());
    for (auto index : exactIndices)
        exact[root.at(index)] = true;
    for (const auto &batch : trial.batches)
        for (size_t i = 0; i < batch.sourceIDs.size(); ++i)
            for (unsigned j = 0; j < 3; ++j)
                if (exact[root[ordered[3 * batch.sourceIDs[i] + j]]])
                    trial.keep[batch.indices[3 * i + j]] = true;
}
} // namespace

ClusterData makeClusters(const assets::Scene &scene, std::span<const uint32_t> ordered, unsigned cap,
                         bool quantized, std::span<const uint32_t> exactIndices) {
    if (cap != 32 && cap != 64 && cap != 128 && cap != 256)
        throw std::runtime_error("cluster triangle cap must be 32, 64, 128 or 256");
    if (ordered.empty())
        ordered = scene.indices;
    auto [points, groups] = cluster::prepare(scene, ordered);
    size_t vertexCount = 0;
    for (auto &group : groups) {
        group.build(points, cap);
        for (const auto &range : group.clusters)
            vertexCount += range.vertex_count;
    }

    // Protect across both classes before copying any positions. A welded seam
    // promoted by a cutout must also be exact in every opaque cluster.
    if (quantized) {
        cluster::Study trial(points, groups, cluster::grid14);
        if (!exactIndices.empty())
            pinShared(trial, scene, ordered, exactIndices);
        trial.bounds();
        trial.protect();
        trial.verify();
        points = std::move(trial.decoded);
    }

    ClusterData data;
    data.ranges.reserve(groups[0].clusters.size() + groups[1].clusters.size());
    data.xyz.reserve(vertexCount * 3);
    data.indices.reserve(ordered.size());
    data.source.reserve(ordered.size() / 3);
    for (size_t b = 0; b < groups.size(); ++b) {
        const auto &group = groups[b];
        for (const auto &r : group.clusters) {
            data.ranges.push_back({r.vertex_count, r.triangle_count, b == 0});
            for (auto vertex : group.vertices(r)) {
                const auto p = points[vertex];
                data.xyz.push_back(p.x);
                data.xyz.push_back(p.y);
                data.xyz.push_back(p.z);
            }
            // meshoptimizer may leave padding between clusters. The renderer
            // consumes one tightly packed index triple per source-map entry.
            auto first = group.micro.begin() + r.triangle_offset;
            data.indices.insert(data.indices.end(), first, first + 3 * r.triangle_count);
        }
        data.source.insert(data.source.end(), group.remap.begin(), group.remap.end());
    }
    if (data.source.size() * 3 != ordered.size() || data.indices.size() != ordered.size())
        throw std::runtime_error("incomplete cluster stream");
    return data;
}
} // namespace vera
