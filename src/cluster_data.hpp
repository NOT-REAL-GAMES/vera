#pragma once
#include <cstdint>
#include <span>
#include <vector>

namespace vera {
namespace assets {
struct Scene;
}

// Streams are tightly concatenated in range order. Each local index refers
// to the start of its range's xyz data. source[t] is the original primitive
// ID relative to the supplied triangle span, even for duplicate faces.
struct ClusterData {
    struct Range {
        uint32_t vertices, triangles;
        bool opaque;
    };
    std::vector<Range> ranges;
    std::vector<float> xyz; // three floats per vertex
    std::vector<uint8_t> indices;
    std::vector<uint32_t> source;
};

// Return the triangle offset of the first masked face. Reject uploads without
// a non-empty solid prefix followed by a non-empty deterministic cutout suffix.
uint32_t clusterCutoutStart(const assets::Scene &, std::span<const uint32_t> ordered);

// Pass indices in the order used to build CompactHit. An empty span selects
// the original scene order (Rays::partition returns empty for a single class).
// For a hybrid build, exactIndices contains the conventional BLAS triangles.
// Grid vertices shared with those triangles stay at their original positions.
ClusterData makeClusters(const assets::Scene &, std::span<const uint32_t> ordered, unsigned cap,
                         bool quantized, std::span<const uint32_t> exactIndices = {});
} // namespace vera
