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

// Bake a crossed-card impostor. Three orthographic views (along X, Z and Y) of the
// triangles are written side by side as sRGB RGBA8 tiles, res texels square each, into
// out[res][3*res][4]. Alpha is supersampled coverage. Each view keeps the surface
// nearest its positive axis, which is the one seen from outside or above.
API void impostor(const Vertex *v, const unsigned *indices, unsigned count, const float *lo,
                  const float *hi, unsigned res, unsigned char *out) {
    constexpr unsigned ss = 4;
    constexpr int axes[3][3] = {{2, 1, 0}, {0, 1, 2}, {0, 2, 1}}; // u, v, depth
    const unsigned g = res * ss;
    std::vector<float> depth(size_t(g) * g);
    std::vector<uint32_t> color(size_t(g) * g);
    auto encode = [](double linear) { return std::pow(std::clamp(linear, 0., 1.), 1 / 2.2) * 255 + .5; };
    for (unsigned view = 0; view < 3; ++view) {
        const int ua = axes[view][0], va = axes[view][1], da = axes[view][2];
        const float su = g / std::max(hi[ua] - lo[ua], 1e-12f), sv = g / std::max(hi[va] - lo[va], 1e-12f);
        std::fill(depth.begin(), depth.end(), -INFINITY);
        std::fill(color.begin(), color.end(), 0u);
        auto plot = [&](int x, int y, float z, uint32_t c) {
            if (x < 0 || y < 0 || x >= int(g) || y >= int(g)) return;
            auto at = size_t(y) * g + x;
            if (z > depth[at]) depth[at] = z, color[at] = c;
        };
        for (unsigned i = 0; i + 2 < count; i += 3) {
            float x[3], y[3], z[3];
            unsigned rgb[3]{};
            for (int k = 0; k < 3; ++k) {
                const Vertex &a = v[indices[i + k]];
                x[k] = (a.p[ua] - lo[ua]) * su, y[k] = (a.p[va] - lo[va]) * sv, z[k] = a.p[da];
                for (int c = 0; c < 3; ++c) rgb[c] += (a.rgba >> (8 * c)) & 255;
            }
            uint32_t c = 0xff000000u | (rgb[0] / 3) | (rgb[1] / 3) << 8 | (rgb[2] / 3) << 16;
            // Ribbons and leaves thinner than a sample would vanish between sample
            // centers, so always mark the corners and centroid.
            for (int k = 0; k < 3; ++k) plot(int(x[k]), int(y[k]), z[k], c);
            plot(int((x[0] + x[1] + x[2]) / 3), int((y[0] + y[1] + y[2]) / 3), (z[0] + z[1] + z[2]) / 3, c);
            float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
            if (std::abs(area) < 1e-6f) continue;
            int x0 = std::max(0, int(std::floor(std::min({x[0], x[1], x[2]}))));
            int x1 = std::min(int(g) - 1, int(std::ceil(std::max({x[0], x[1], x[2]}))));
            int y0 = std::max(0, int(std::floor(std::min({y[0], y[1], y[2]}))));
            int y1 = std::min(int(g) - 1, int(std::ceil(std::max({y[0], y[1], y[2]}))));
            for (int py = y0; py <= y1; ++py)
                for (int px = x0; px <= x1; ++px) {
                    float sx = px + .5f, sy = py + .5f;
                    float w0 = ((x[1] - sx) * (y[2] - sy) - (x[2] - sx) * (y[1] - sy)) / area;
                    float w1 = ((x[2] - sx) * (y[0] - sy) - (x[0] - sx) * (y[2] - sy)) / area;
                    float w2 = 1 - w0 - w1;
                    if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                    plot(px, py, w0 * z[0] + w1 * z[1] + w2 * z[2], c);
                }
        }
        // Box-filter to the tile. Colour averages covered samples only.
        std::vector<double> tile(size_t(res) * res * 4);
        for (unsigned ty = 0; ty < res; ++ty)
            for (unsigned tx = 0; tx < res; ++tx) {
                double sum[3]{};
                unsigned n = 0;
                for (unsigned sy = 0; sy < ss; ++sy)
                    for (unsigned sx = 0; sx < ss; ++sx) {
                        uint32_t c = color[size_t(ty * ss + sy) * g + tx * ss + sx];
                        if (!c) continue;
                        ++n;
                        for (int k = 0; k < 3; ++k) sum[k] += ((c >> (8 * k)) & 255) / 255.;
                    }
                double *t = &tile[(size_t(ty) * res + tx) * 4];
                for (int k = 0; k < 3; ++k) t[k] = n ? sum[k] / n : 0;
                t[3] = double(n) / (ss * ss);
            }
        // Spread colour into empty texels so bilinear filtering has no dark fringe.
        for (int pass = 0; pass < 3; ++pass) {
            auto source = tile;
            for (int ty = 0; ty < int(res); ++ty)
                for (int tx = 0; tx < int(res); ++tx) {
                    double *t = &tile[(size_t(ty) * res + tx) * 4];
                    if (source[(size_t(ty) * res + tx) * 4 + 3] > 0) continue;
                    double sum[3]{};
                    int n = 0;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx) {
                            int nx = tx + dx, ny = ty + dy;
                            if (nx < 0 || ny < 0 || nx >= int(res) || ny >= int(res)) continue;
                            const double *s = &source[(size_t(ny) * res + nx) * 4];
                            if (s[3] <= 0) continue;
                            ++n;
                            for (int k = 0; k < 3; ++k) sum[k] += s[k];
                        }
                    if (!n) continue;
                    for (int k = 0; k < 3; ++k) t[k] = sum[k] / n;
                    t[3] = 1e-9; // filled, still transparent
                }
        }
        for (unsigned ty = 0; ty < res; ++ty)
            for (unsigned tx = 0; tx < res; ++tx) {
                const double *t = &tile[(size_t(ty) * res + tx) * 4];
                unsigned char *o = out + (size_t(ty) * 3 * res + view * res + tx) * 4;
                for (int k = 0; k < 3; ++k) o[k] = (unsigned char)encode(t[k]);
                o[3] = (unsigned char)(std::min(1., t[3]) * 255 + .5);
            }
    }
}
