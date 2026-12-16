// Native kernels kept outside the renderer. Input arrays are contiguous NumPy arrays.
// The Python importer validates all topology indices before crossing this boundary.
#include "meshoptimizer.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

#if defined(_WIN32)
#define API extern "C" __declspec(dllexport)
#else
#define API extern "C"
#endif
struct Vertex {
    float p[3], n[3];
    uint32_t rgba, flags;
};
static_assert(sizeof(Vertex) == 32);

// Recompute smooth normals once per original point, including across face-varying seams.
API void normals(float *positions, unsigned *indices, unsigned count, float *out, unsigned points) {
    for (unsigned i = 0; i < count; i += 3) {
        const float *a = positions + indices[i] * 3;
        const float *b = positions + indices[i+1] * 3;
        const float *c = positions + indices[i+2] * 3;
        for (int k = 0; k < 3; ++k) {
            int x = (k+1)%3, y = (k+2)%3;
            float n = (b[x]-a[x])*(c[y]-a[y]) - (b[y]-a[y])*(c[x]-a[x]);
            for (int j = 0; j < 3; ++j)
                out[indices[i+j]*3+k] += n;
        }
    }
    for (unsigned i = 0; i < points; ++i, out += 3) {
        float length = std::sqrt(out[0]*out[0] + out[1]*out[1] + out[2]*out[2]);
        if (length > 0)
            for (int j = 0; j < 3; ++j)
                out[j] /= length;
        else
            out[1] = 1;
    }
}

API unsigned simplify(Vertex *v, unsigned nv, unsigned *indices, unsigned count, unsigned target,
                      unsigned *result, bool fast) {
    if (!fast) {
        auto n = meshopt_simplify(result, indices, count, v->p, nv, sizeof(Vertex), target, 1,
                                  meshopt_SimplifyPermissive | meshopt_SimplifyPrune);
        if (n && n <= target * 1.5f)
            return unsigned(n);
    }
    return unsigned(meshopt_simplifySloppy(result, indices, count, v->p, nv, sizeof(Vertex), nullptr,
                                            target, 1));
}

// Serialize meshlet order as a regular triangle list usable by raster and BLAS alike.
API void order(Vertex *v, unsigned nv, unsigned *indices, unsigned count) {
    if (count < 128*3) return;
    constexpr unsigned vertices = 64, triangles = 96;
    std::vector<meshopt_Meshlet> chunks(meshopt_buildMeshletsBound(count, vertices, triangles));
    std::vector<unsigned> remap(count);
    std::vector<unsigned char> local(count);
    auto n = meshopt_buildMeshlets(chunks.data(), remap.data(), local.data(), indices, count, v->p, nv,
                                   sizeof(Vertex), vertices, triangles, 0.0f);
    for (size_t i = 0; i < n; ++i) {
        auto &c = chunks[i];
        for (size_t j = 0; j < c.triangle_count*3; ++j)
            *indices++ = remap[c.vertex_offset + local[c.triangle_offset+j]];
    }
}

API unsigned compact(Vertex *v, unsigned nv, unsigned *indices, unsigned count, Vertex *result) {
    std::vector<unsigned> remap(nv, ~0u);
    unsigned dest = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned j = indices[i];
        if (remap[j] == ~0u) {
            remap[j] = dest;
            result[dest++] = v[j];
        }
        indices[i] = remap[j];
    }
    return dest;
}
