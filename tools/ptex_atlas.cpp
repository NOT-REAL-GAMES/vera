// Importer-only Ptex decoder. The renderer consumes ordinary RGBA8 page data.
#include <Ptexture.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#ifdef _WIN32
#define PTX_EXPORT __declspec(dllexport)
#else
#define PTX_EXPORT __attribute__((visibility("default")))
#endif

namespace {
using RGBA = std::array<uint8_t, 4>;

// Return the texel that touches a given edge. Ptex numbers edges CCW from the bottom.
RGBA &edge(RGBA *tile, int stride, int side, int e, int t, int depth = 0) {
    switch (e) {
    case 0:
        return tile[t + stride * depth];
    case 1:
        return tile[side - 1 - depth + stride * t];
    case 2:
        return tile[side - 1 - t + stride * (side - 1 - depth)];
    default:
        return tile[depth + stride * (side - 1 - t)];
    }
}
} // namespace

extern "C" PTX_EXPORT int vera_ptex_atlas(const char *path, int faces, int columns, int logSide,
                                          RGBA *pixels) try {
    if (columns < 1 || faces < 1 || logSide < 0 || logSide > 4)
        return -1;
    static PtexPtr<PtexCache> cache(PtexCache::create(32, 128ull << 20));
    Ptex::String error;
    PtexPtr<PtexTexture> tx(cache->get(path, error));
    if (!tx || tx->numFaces() != faces || tx->meshType() != Ptex::mt_quad)
        return -2;
    const int channels = tx->numChannels();
    if (channels < 1 || channels > 4)
        return -3;
    const int side = 1 << logSide, pitch = side + 2, stride = columns * pitch;
    auto tileAt = [&](int i) {
        return pixels + ((i / columns) * pitch + 1) * stride + (i % columns) * pitch + 1;
    };
    for (int i = 0; i < faces; ++i) {
        auto *tile = tileAt(i);
        auto res = tx->getFaceInfo(i).res;
        res.ulog2 = std::min<int>(logSide, res.ulog2);
        res.vlog2 = std::min<int>(logSide, res.vlog2);
        if (res.ulog2 < 0 || res.vlog2 < 0)
            return -4;
        uint8_t data[16 * 16 * 4];
        if (tx->dataType() == Ptex::dt_uint8)
            tx->getData(i, data, 0, res);
        else {
            float rgb[4]{};
            for (int v = 0; v < res.v(); ++v)
                for (int u = 0; u < res.u(); ++u) {
                    tx->getPixel(i, u, v, rgb, 0, channels, res);
                    for (int c = 0; c < channels; ++c)
                        data[(v * res.u() + u) * channels + c] =
                            uint8_t(std::clamp(rgb[c], 0.f, 1.f) * 255 + .5f);
                }
        }
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) {
                const auto *rgb = data + ((y * res.v() / side) * res.u() + x * res.u() / side) * channels;
                tile[y * stride + x] = {rgb[0], rgb[channels < 3 ? 0 : 1], rgb[channels < 3 ? 0 : 2], 255};
            }
    }

    for (int i = 0; i < faces; ++i) {
        auto *tile = tileAt(i);
        const auto &info = tx->getFaceInfo(i);
        for (int e = 0; e < 4; ++e) {
            const int next = info.adjface(e);
            const bool shared =
                next >= 0 && next < faces && tx->getFaceInfo(next).isSubface() == info.isSubface();
            for (int t = 0; t < side; ++t)
                edge(tile, stride, side, e, t, -1) =
                    shared ? edge(tileAt(next), stride, side, info.adjedge(e), side - 1 - t)
                           : edge(tile, stride, side, e, t);
            edge(tile, stride, side, e, -1, -1) = edge(tile, stride, side, e, 0);
        }
    }
    return 0;
} catch (...) {
    return -5;
}
