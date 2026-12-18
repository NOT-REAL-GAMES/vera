#include "voxel_world.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <thread>

namespace vera {
namespace {

inline uint64_t splitmix64(uint64_t x) noexcept {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

inline uint32_t hash3i(int32_t x, int32_t y, int32_t z, uint32_t seed) noexcept {
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(y) * 668265263u + uint32_t(z) * 2147483647u + seed * 1597334677u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline float hashFloat(uint32_t h) noexcept {
    return float(h & 0x00ffffffu) * (1.0f / 16777216.0f);
}

inline float fade(float t) noexcept { return t * t * (3.0f - 2.0f * t); }

inline float valueNoise2D(float x, float z, uint32_t seed) noexcept {
    int32_t ix = int32_t(std::floor(x)), iz = int32_t(std::floor(z));
    float fx = fade(x - float(ix)), fz = fade(z - float(iz));
    float v00 = hashFloat(hash3i(ix, 0, iz, seed));
    float v10 = hashFloat(hash3i(ix + 1, 0, iz, seed));
    float v01 = hashFloat(hash3i(ix, 0, iz + 1, seed));
    float v11 = hashFloat(hash3i(ix + 1, 0, iz + 1, seed));
    float a = v00 + (v10 - v00) * fx;
    float b = v01 + (v11 - v01) * fx;
    return a + (b - a) * fz;
}

inline float valueNoise3D(float x, float y, float z, uint32_t seed) noexcept {
    int32_t ix = int32_t(std::floor(x)), iy = int32_t(std::floor(y)), iz = int32_t(std::floor(z));
    float fx = fade(x - float(ix)), fy = fade(y - float(iy)), fz = fade(z - float(iz));
    auto h = [&](int32_t dx, int32_t dy, int32_t dz) {
        return hashFloat(hash3i(ix + dx, iy + dy, iz + dz, seed));
    };
    float c00 = h(0, 0, 0) + (h(1, 0, 0) - h(0, 0, 0)) * fx;
    float c10 = h(0, 1, 0) + (h(1, 1, 0) - h(0, 1, 0)) * fx;
    float c01 = h(0, 0, 1) + (h(1, 0, 1) - h(0, 0, 1)) * fx;
    float c11 = h(0, 1, 1) + (h(1, 1, 1) - h(0, 1, 1)) * fx;
    float c0 = c00 + (c10 - c00) * fy;
    float c1 = c01 + (c11 - c01) * fy;
    return c0 + (c1 - c0) * fz;
}

inline float fbm2D(float x, float z, uint32_t seed, int octaves) noexcept {
    float sum = 0.0f, amp = 0.5f, freq = 1.0f, norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        sum += amp * valueNoise2D(x * freq, z * freq, seed + uint32_t(i) * 1013u);
        norm += amp;
        amp *= 0.5f;
        freq *= 2.03f;
    }
    return sum / norm;
}

inline float ridged2D(float x, float z, uint32_t seed, int octaves) noexcept {
    float sum = 0.0f, amp = 0.5f, freq = 1.0f, norm = 0.0f;
    for (int i = 0; i < octaves; ++i) {
        float n = valueNoise2D(x * freq, z * freq, seed + uint32_t(i) * 2027u);
        float r = 1.0f - std::abs(2.0f * n - 1.0f);
        sum += amp * r * r;
        norm += amp;
        amp *= 0.5f;
        freq *= 2.07f;
    }
    return sum / norm;
}

inline uint32_t toroidalDirIndex(int32_t bx, int32_t by, int32_t bz) noexcept {
    uint32_t tx = uint32_t(bx) & (VOXEL_GRID_X - 1u);
    uint32_t ty = uint32_t(by) & (VOXEL_GRID_Y - 1u);
    uint32_t tz = uint32_t(bz) & (VOXEL_GRID_Z - 1u);
    return (ty << 12) | (tz << 6) | tx;
}

inline uint32_t toroidalMacroIndex(int32_t bx, int32_t by, int32_t bz) noexcept {
    uint32_t mx = uint32_t(bx >> 2) & (VOXEL_MACRO_X - 1u);
    uint32_t my = uint32_t(by >> 2) & (VOXEL_MACRO_Y - 1u);
    uint32_t mz = uint32_t(bz >> 2) & (VOXEL_MACRO_Z - 1u);
    return (my << 8) | (mz << 4) | mx;
}

struct TerrainParams {
    uint32_t sHeight, sRidge, sBiomeT, sBiomeM, sCave, sTree, sDetail;
    float archCx, archCz, archRadius, archThick, archAngle;
    float waterLevel;
    float mountainScale;
    float hillScale;
};

TerrainParams makeTerrainParams(uint64_t seed) noexcept {
    TerrainParams p{};
    p.sHeight = uint32_t(splitmix64(seed + 1));
    p.sRidge = uint32_t(splitmix64(seed + 2));
    p.sBiomeT = uint32_t(splitmix64(seed + 3));
    p.sBiomeM = uint32_t(splitmix64(seed + 4));
    p.sCave = uint32_t(splitmix64(seed + 5));
    p.sTree = uint32_t(splitmix64(seed + 6));
    p.sDetail = uint32_t(splitmix64(seed + 7));
    float a = hashFloat(uint32_t(splitmix64(seed + 8))) * 6.2831853f;
    float dist = 6.0f + hashFloat(uint32_t(splitmix64(seed + 9))) * 8.0f;
    p.archCx = std::cos(a) * dist;
    p.archCz = std::sin(a) * dist;
    p.archRadius = 7.5f + hashFloat(uint32_t(splitmix64(seed + 10))) * 4.0f;
    p.archThick = 2.0f + hashFloat(uint32_t(splitmix64(seed + 11))) * 0.8f;
    p.archAngle = hashFloat(uint32_t(splitmix64(seed + 12))) * 3.1415926f;
    p.waterLevel = -2.25f;
    p.mountainScale = 62.0f + hashFloat(uint32_t(splitmix64(seed + 13))) * 38.0f;
    p.hillScale = 9.0f + hashFloat(uint32_t(splitmix64(seed + 14))) * 6.0f;
    return p;
}

struct ColumnInfo {
    float height;
    float temp;
    float moisture;
    float slope;
    uint16_t surfaceMat;
    uint16_t subMat;
    uint16_t rockMat;
};

inline float sampleBaseHeight(const TerrainParams &p, float x, float z) noexcept {
    // Gentle valley near origin so L0 has rich playable decimeter terrain,
    // rising into dramatic ridged alpine mountains in L2..L4!
    float r = std::sqrt(x * x + z * z);
    float hills = (fbm2D(x * 0.014f, z * 0.014f, p.sHeight, 4) - 0.46f) * p.hillScale * 2.0f;
    float micro = (fbm2D(x * 0.075f, z * 0.075f, p.sDetail, 2) - 0.5f) * 1.4f;
    float mountainMask = std::clamp((r - 36.0f) / 140.0f, 0.0f, 1.0f);
    mountainMask = mountainMask * mountainMask * (3.0f - 2.0f * mountainMask);
    float ridge = ridged2D(x * 0.0055f, z * 0.0055f, p.sRidge, 4);
    float mountains = ridge * ridge * p.mountainScale * mountainMask;
    float plateau = fbm2D(x * 0.009f + 13.7f, z * 0.009f - 9.2f, p.sBiomeT, 2);
    float cliffBoost = plateau > 0.58f ? (plateau - 0.58f) * 28.0f * std::min(1.0f, r / 30.0f) : 0.0f;
    return hills + micro + mountains + cliffBoost;
}

inline ColumnInfo sampleColumn(const TerrainParams &p, float x, float z) noexcept {
    ColumnInfo c{};
    c.height = sampleBaseHeight(p, x, z);
    float hx = sampleBaseHeight(p, x + 0.75f, z);
    float hz = sampleBaseHeight(p, x, z + 0.75f);
    c.slope = std::sqrt((hx - c.height) * (hx - c.height) + (hz - c.height) * (hz - c.height)) / 0.75f;
    c.temp = fbm2D(x * 0.0045f + 31.1f, z * 0.0045f + 17.3f, p.sBiomeT, 3);
    c.moisture = fbm2D(x * 0.0050f - 19.4f, z * 0.0050f + 43.7f, p.sBiomeM, 3);

    if (c.height > 28.0f - c.temp * 10.0f) {
        c.surfaceMat = (c.slope > 1.05f) ? 4 : 9; // Alpine snow / limestone cliff
        c.subMat = (c.height > 42.0f) ? 10 : 4;   // Glacier ice or limestone
        c.rockMat = 5;                             // Basalt core
    } else if (c.height < p.waterLevel + 0.85f) {
        c.surfaceMat = (c.moisture > 0.55f) ? 8 : 7; // River gravel or beach sand
        c.subMat = 7;
        c.rockMat = 4;
    } else if (c.temp > 0.62f && c.moisture < 0.45f) {
        c.surfaceMat = (c.slope > 0.75f) ? 6 : 2; // Sandstone or savanna grass
        c.subMat = 6;
        c.rockMat = 6;
    } else if (c.moisture > 0.52f) {
        c.surfaceMat = (c.slope > 0.9f) ? 17 : 1; // Mossy rock or forest moss
        c.subMat = 3;
        c.rockMat = 4;
    } else {
        c.surfaceMat = (c.slope > 0.85f) ? 4 : 0; // Limestone or meadow grass
        c.subMat = 3;
        c.rockMat = 4;
    }
    return c;
}

// Evaluate a single voxel at world coordinate (wx, wy, wz) for level lod.
// Returns true if occupied and sets mat.
inline bool evalVoxel(const TerrainParams &p, const ColumnInfo &col, float wx, float wy, float wz,
                      uint32_t lod, uint16_t &mat) noexcept {
    // 1. Natural stone arch near L0/L1 center (always 3D)
    if (lod <= 2) {
        float dx = wx - p.archCx;
        float dz = wz - p.archCz;
        float ca = std::cos(p.archAngle), sa = std::sin(p.archAngle);
        float along = dx * ca + dz * sa;
        float across = -dx * sa + dz * ca;
        float archBaseY = sampleBaseHeight(p, p.archCx, p.archCz) - 1.0f;
        float ay = wy - archBaseY;
        if (ay >= -2.0f && ay <= p.archRadius + p.archThick + 2.0f &&
            std::abs(across) <= p.archThick + 1.5f && std::abs(along) <= p.archRadius + p.archThick + 2.0f) {
            float ringR = std::sqrt(along * along + ay * ay);
            float distToRing = std::sqrt((ringR - p.archRadius) * (ringR - p.archRadius) + across * across);
            float rough = (valueNoise3D(wx * 0.35f, wy * 0.35f, wz * 0.35f, p.sDetail) - 0.5f) * 0.75f;
            if (distToRing + rough < p.archThick && ay >= -1.0f) {
                mat = (wy > archBaseY + p.archRadius - 0.5f && rough > -0.05f) ? 17 : 6;
                return true;
            }
        }
    }

    // 2. Base terrain + 3D overhangs / caves in L0..L2
    float density = col.height - wy;
    if (lod <= 2 && std::abs(wy - col.height) < 8.0f) {
        float overhang = (valueNoise3D(wx * 0.085f, wy * 0.11f, wz * 0.085f, p.sCave) - 0.5f) * 4.5f;
        density += overhang * std::clamp(col.slope * 0.8f, 0.15f, 1.0f);
        if (wy < col.height - 1.8f && wy > p.waterLevel + 0.5f) {
            float c1 = valueNoise3D(wx * 0.07f, wy * 0.09f, wz * 0.07f, p.sCave + 77u);
            float c2 = valueNoise3D(wx * 0.07f + 19.3f, wy * 0.09f, wz * 0.07f - 11.7f, p.sCave + 199u);
            float tunnel = std::abs(c1 - 0.5f) + std::abs(c2 - 0.5f);
            if (tunnel < 0.16f)
                density = -1.0f;
        }
    }

    if (density >= 0.0f) {
        if (density < 0.45f) {
            mat = col.surfaceMat;
            if (lod == 0 && (mat == 0 || mat == 1)) {
                uint32_t fh = hash3i(int32_t(std::floor(wx * 4.0f)), 0, int32_t(std::floor(wz * 4.0f)), p.sDetail);
                if ((fh & 127u) == 0u)
                    mat = 22;
                else if ((fh & 127u) == 1u)
                    mat = 23;
            }
        } else if (density < 1.8f) {
            mat = col.subMat;
        } else {
            int32_t band = int32_t(std::floor(wy * 0.5f + valueNoise2D(wx * 0.06f, wz * 0.06f, p.sDetail) * 2.0f));
            mat = ((band & 3) == 0) ? 5 : col.rockMat;
        }
        return true;
    }

    // 3. Shallow water fill in low basins
    if (wy <= p.waterLevel && col.height < p.waterLevel) {
        mat = 20;
        return true;
    }

    // 4. Procedural voxel trees, boulders & ruin pillars (L0..L2)
    if (lod <= 2 && wy > col.height - 0.25f && wy < col.height + 11.0f &&
        col.height > p.waterLevel + 0.5f && col.height < 25.0f && col.slope < 0.72f) {
        constexpr float cellSize = 7.0f;
        int32_t cx = int32_t(std::floor(wx / cellSize));
        int32_t cz = int32_t(std::floor(wz / cellSize));
        uint32_t ch = hash3i(cx, 17, cz, p.sTree);
        float chance = hashFloat(ch);
        float treeDensity = (col.moisture > 0.50f) ? 0.58f : (col.temp < 0.62f ? 0.30f : 0.10f);
        float ox = (float(cx) + 0.36f + 0.28f * hashFloat(ch ^ 0x9e3779b9u)) * cellSize;
        float oz = (float(cz) + 0.36f + 0.28f * hashFloat(ch ^ 0x85ebca6bu)) * cellSize;
        float dx = wx - ox, dz = wz - oz;
        float r2 = dx * dx + dz * dz;
        if (r2 < 7.5f) {
            float baseH = sampleBaseHeight(p, ox, oz);
            float dy = wy - baseH;
            if (chance < treeDensity) {
                uint32_t kind = (ch >> 24) & 3u;
                float trunkH = 3.2f + hashFloat(ch ^ 0xc2b2ae35u) * 3.0f;
                float trunkR = (kind == 1) ? 0.28f : 0.36f;
                if (dy >= -0.3f && dy <= trunkH && r2 <= trunkR * trunkR) {
                    mat = (kind == 2) ? 12 : 11;
                    return true;
                }
                if (kind == 1) {
                    if (dy >= 1.4f && dy <= trunkH + 3.8f) {
                        float t = (dy - 1.4f) / (trunkH + 2.4f);
                        float coneR = (1.0f - t) * 2.1f + 0.25f * std::sin(dy * 5.0f);
                        float leafN = valueNoise3D(wx * 1.1f, wy * 1.1f, wz * 1.1f, p.sTree);
                        if (r2 <= coneR * coneR && leafN > 0.28f) {
                            mat = 13;
                            return true;
                        }
                    }
                } else {
                    float crownY = trunkH + 0.6f;
                    float crownR = 1.7f + hashFloat(ch ^ 0x27d4eb2fu) * 0.65f;
                    float cdy = (wy - (baseH + crownY)) * 1.15f;
                    float d2 = r2 + cdy * cdy;
                    if (d2 <= crownR * crownR) {
                        float leafN = valueNoise3D(wx * 1.0f, wy * 1.0f, wz * 1.0f, p.sTree + 31u);
                        if (d2 < (crownR * 0.62f) * (crownR * 0.62f) || leafN > 0.35f) {
                            mat = (kind == 3) ? 15 : 14;
                            return true;
                        }
                    }
                }
            } else if (chance > 0.93f) {
                float pillarH = 3.5f + hashFloat(ch ^ 0x165667b1u) * 3.0f;
                if (dy >= -0.3f && dy <= pillarH && std::abs(dx) <= 0.55f && std::abs(dz) <= 0.55f) {
                    if (dy > pillarH - 0.35f) {
                        mat = (ch & 1u) ? 18 : 19;
                    } else if (std::abs(dy - pillarH * 0.65f) < 0.16f) {
                        mat = 21;
                    } else {
                        mat = (valueNoise3D(wx * 1.5f, wy * 1.5f, wz * 1.5f, p.sDetail) > 0.65f) ? 17 : 16;
                    }
                    return true;
                }
            } else if (chance > 0.84f && r2 < 1.8f) {
                float br = 0.65f + hashFloat(ch ^ 0x517cc1b7u) * 0.55f;
                float bdy = (wy - (baseH + br * 0.45f)) * 1.2f;
                float bn = (valueNoise3D(wx * 1.2f, wy * 1.2f, wz * 1.2f, p.sDetail) - 0.5f) * 0.35f;
                if (std::sqrt(r2 + bdy * bdy) + bn < br) {
                    mat = (bdy > 0.15f && col.moisture > 0.4f) ? 17 : 4;
                    return true;
                }
            }
        }
    }

    return false;
}


inline uint32_t packHorizonTexel(float height, uint16_t mat, bool isWater) noexcept {
    int32_t q = int32_t(std::lround(height * 32.0f));
    q = std::clamp(q, -32767, 32767);
    uint32_t lo = uint32_t(uint16_t(int16_t(q)));
    return lo | ((uint32_t(mat) & 0xffu) << 16) | (isWater ? (1u << 24) : 0u);
}

inline float unpackHorizonHeight(uint32_t word) noexcept {
    int16_t q = int16_t(word & 0xffffu);
    return float(q) * (1.0f / 32.0f);
}

inline uint32_t horizonToroidalIndex(int32_t cx, int32_t cz) noexcept {
    uint32_t tx = uint32_t(cx) & (VOXEL_HORIZON_SIZE - 1u);
    uint32_t tz = uint32_t(cz) & (VOXEL_HORIZON_SIZE - 1u);
    return (tz << 8) | tx;
}

void generateHorizonRings(const TerrainParams &tp, VoxelWorldData &data) {
    using Clock = std::chrono::steady_clock;
    auto t0 = Clock::now();

    data.horizonBase.assign(VOXEL_HORIZON_RINGS * VOXEL_HORIZON_TEXELS, 0u);
    data.horizonMips.assign(VOXEL_HORIZON_RINGS * VOXEL_HORIZON_MIP_CELLS, -1024.0f);

    constexpr int32_t halfN = int32_t(VOXEL_HORIZON_SIZE / 2); // 128
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        auto &ring = data.uniforms.horizonRings[r];
        ring.originCell[0] = -halfN;
        ring.originCell[1] = -halfN;
        ring.cellSize = 8.0f * float(1u << r); // 8, 16, 32, 64, 128, 256 m
        ring.invCellSize = 1.0f / ring.cellSize;
        ring.halfExtent = float(halfN - 1) * ring.cellSize; // 1016 .. 32512 m
        ring.baseOffset = r * VOXEL_HORIZON_TEXELS;
        ring.mipOffset = r * VOXEL_HORIZON_MIP_CELLS;
        ring.pad = 0;
    }

    const uint32_t numThreads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    std::vector<float> threadMaxH(numThreads, tp.waterLevel);

    // Parallel fill of all 6 rings * 256 rows = 1536 work items
    constexpr uint32_t totalRows = VOXEL_HORIZON_RINGS * VOXEL_HORIZON_SIZE;
    std::atomic<uint32_t> nextRow{0};
    std::vector<std::thread> workers;
    workers.reserve(numThreads);
    for (uint32_t ti = 0; ti < numThreads; ++ti) {
        workers.emplace_back([&, ti]() {
            float localMax = tp.waterLevel;
            for (;;) {
                uint32_t item = nextRow.fetch_add(1, std::memory_order_relaxed);
                if (item >= totalRows)
                    break;
                uint32_t r = item / VOXEL_HORIZON_SIZE;
                uint32_t iz = item % VOXEL_HORIZON_SIZE;
                const auto &ring = data.uniforms.horizonRings[r];
                int32_t wcz = ring.originCell[1] + int32_t(iz);
                float wz = float(wcz) * ring.cellSize;
                uint32_t baseOff = ring.baseOffset;

                for (uint32_t ix = 0; ix < VOXEL_HORIZON_SIZE; ++ix) {
                    int32_t wcx = ring.originCell[0] + int32_t(ix);
                    float wx = float(wcx) * ring.cellSize;

                    float h = 0.0f;
                    uint16_t mat = 0;
                    if (r <= 1u) {
                        ColumnInfo col = sampleColumn(tp, wx, wz);
                        h = col.height;
                        mat = col.surfaceMat;
                    } else {
                        // 2x2 ridge-preserving supersample for coarse outer rings (32..256 m)
                        float q = 0.25f * ring.cellSize;
                        ColumnInfo c0 = sampleColumn(tp, wx - q, wz - q);
                        ColumnInfo c1 = sampleColumn(tp, wx + q, wz - q);
                        ColumnInfo c2 = sampleColumn(tp, wx - q, wz + q);
                        ColumnInfo c3 = sampleColumn(tp, wx + q, wz + q);
                        float hAvg = 0.25f * (c0.height + c1.height + c2.height + c3.height);
                        float hMax = std::max({c0.height, c1.height, c2.height, c3.height});
                        h = 0.70f * hAvg + 0.30f * hMax;
                        // Pick material from the highest tap so snowcaps & cliffs stay prominent
                        const ColumnInfo *best = &c0;
                        if (c1.height > best->height) best = &c1;
                        if (c2.height > best->height) best = &c2;
                        if (c3.height > best->height) best = &c3;
                        mat = best->surfaceMat;
                    }

                    bool isWater = (h < tp.waterLevel);
                    if (isWater) {
                        h = tp.waterLevel;
                        mat = 20;
                    }
                    localMax = std::max(localMax, h);
                    data.horizonBase[baseOff + horizonToroidalIndex(wcx, wcz)] = packHorizonTexel(h, mat, isWater);
                }
            }
            threadMaxH[ti] = localMax;
        });
    }
    for (auto &w : workers)
        w.join();

    float globalMax = tp.waterLevel;
    for (float m : threadMaxH)
        globalMax = std::max(globalMax, m);

    // Build exact conservative max-height mip pyramid (mips 1..6) for each ring
    // Mip 1 (mx, mz) covers 2x2 base cells (2*mx..2*mx+1, 2*mz..2*mz+1),
    // whose bilinear heights are bounded by the 3x3 corners (2*mx..2*mx+2, 2*mz..2*mz+2).
    static constexpr uint32_t mipOffsets[VOXEL_HORIZON_MIPS] = {0, 16384, 20480, 21504, 21760, 21824};
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        const auto &ring = data.uniforms.horizonRings[r];
        const uint32_t baseOff = ring.baseOffset;
        const uint32_t mipBase = ring.mipOffset;

        // Mip 1: 128 x 128
        for (uint32_t mz = 0; mz < 128; ++mz) {
            for (uint32_t mx = 0; mx < 128; ++mx) {
                float mh = -1024.0f;
                for (uint32_t dz = 0; dz <= 2; ++dz) {
                    int32_t cz = ring.originCell[1] + int32_t(std::min(2u * mz + dz, VOXEL_HORIZON_SIZE - 1u));
                    for (uint32_t dx = 0; dx <= 2; ++dx) {
                        int32_t cx = ring.originCell[0] + int32_t(std::min(2u * mx + dx, VOXEL_HORIZON_SIZE - 1u));
                        float h = unpackHorizonHeight(data.horizonBase[baseOff + horizonToroidalIndex(cx, cz)]);
                        mh = std::max(mh, h);
                    }
                }
                data.horizonMips[mipBase + mipOffsets[0] + (mz << 7) + mx] = mh;
            }
        }
        // Mips 2..6: 64, 32, 16, 8, 4
        for (uint32_t m = 1; m < VOXEL_HORIZON_MIPS; ++m) {
            uint32_t dim = 128u >> m;
            uint32_t prevDim = dim << 1;
            uint32_t prevOff = mipBase + mipOffsets[m - 1];
            uint32_t curOff = mipBase + mipOffsets[m];
            for (uint32_t mz = 0; mz < dim; ++mz) {
                for (uint32_t mx = 0; mx < dim; ++mx) {
                    uint32_t px = mx << 1, pz = mz << 1;
                    float a = data.horizonMips[prevOff + pz * prevDim + px];
                    float b = data.horizonMips[prevOff + pz * prevDim + px + 1];
                    float c = data.horizonMips[prevOff + (pz + 1) * prevDim + px];
                    float d = data.horizonMips[prevOff + (pz + 1) * prevDim + px + 1];
                    data.horizonMips[curOff + mz * dim + mx] = std::max({a, b, c, d});
                }
            }
        }
    }

    data.uniforms.horizonMaxDist = data.uniforms.horizonRings[VOXEL_HORIZON_RINGS - 1].halfExtent - 12.0f;
    data.uniforms.horizonMaxHeight = globalMax + 0.5f;
    data.uniforms.horizonWaterLevel = tp.waterLevel;
    data.uniforms.horizonEnabled = 1u;

    data.stats.horizonGenMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    data.stats.horizonVramBytes = data.horizonBase.size() * sizeof(uint32_t) +
                                  data.horizonMips.size() * sizeof(float);
}

void uploadDeviceBuffer(Context &ctx, Buffer &dst, VkBufferUsageFlags usage, const void *data, VkDeviceSize bytes) {
    if (bytes == 0)
        bytes = 16;
    Buffer staging;
    staging.init(ctx, bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    if (data)
        std::memcpy(staging.mapped, data, bytes);
    else
        std::memset(staging.mapped, 0, bytes);

    dst.init(ctx, bytes, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);

    Handle<VkCommandPool, vkDestroyCommandPool> pool;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                VK_COMMAND_POOL_CREATE_TRANSIENT_BIT, ctx.family};
    VK(vkCreateCommandPool(ctx.device, &pci, nullptr, pool.put(ctx.device)));
    VkCommandBuffer cmd{};
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VK(vkAllocateCommandBuffers(ctx.device, &ai, &cmd));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VK(vkBeginCommandBuffer(cmd, &bi));
    VkBufferCopy region{0, 0, bytes};
    vkCmdCopyBuffer(cmd, staging.buffer, dst.buffer, 1, &region);
    VK(vkEndCommandBuffer(cmd));

    VkCommandBufferSubmitInfo csi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cmd, 0};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2, nullptr, 0, 0, nullptr, 1, &csi, 0, nullptr};
    ctx.submitOne(si);
    VK(vkQueueWaitIdle(ctx.queue));
}

} // namespace

bool isVoxelScene(const char *scene) noexcept {
    if (!scene)
        return false;
    std::string_view sv(scene);
    return sv == "voxels" || sv.starts_with("voxels:");
}

uint64_t parseVoxelSeed(const char *scene) noexcept {
    if (!scene)
        return 1337ull;
    std::string_view sv(scene);
    if (sv.starts_with("voxels:")) {
        sv.remove_prefix(7);
        uint64_t val = 0;
        bool any = false;
        for (char c : sv) {
            if (c >= '0' && c <= '9') {
                val = val * 10ull + uint64_t(c - '0');
                any = true;
            } else {
                break;
            }
        }
        if (any)
            return val;
    }
    return 1337ull;
}

void buildVoxelPalette(std::vector<assets::Material> &openpbr, std::vector<VoxelMaterial> &palette) {
    struct Entry {
        float r, g, b;
        float roughness;
        float metalness;
        float er, eg, eb, elum;
    };
    static constexpr Entry entries[] = {
        {0.16f, 0.38f, 0.09f, 0.85f, 0.0f, 0, 0, 0, 0}, //  0: meadow grass
        {0.09f, 0.24f, 0.07f, 0.88f, 0.0f, 0, 0, 0, 0}, //  1: forest moss/grass
        {0.34f, 0.33f, 0.13f, 0.86f, 0.0f, 0, 0, 0, 0}, //  2: savanna dry grass
        {0.19f, 0.12f, 0.07f, 0.92f, 0.0f, 0, 0, 0, 0}, //  3: rich topsoil dirt
        {0.36f, 0.37f, 0.38f, 0.82f, 0.0f, 0, 0, 0, 0}, //  4: cliff limestone
        {0.13f, 0.14f, 0.16f, 0.78f, 0.0f, 0, 0, 0, 0}, //  5: dark basalt
        {0.52f, 0.31f, 0.17f, 0.84f, 0.0f, 0, 0, 0, 0}, //  6: warm sandstone
        {0.62f, 0.54f, 0.36f, 0.88f, 0.0f, 0, 0, 0, 0}, //  7: beach sand
        {0.28f, 0.27f, 0.25f, 0.86f, 0.0f, 0, 0, 0, 0}, //  8: river gravel
        {0.82f, 0.86f, 0.92f, 0.55f, 0.0f, 0, 0, 0, 0}, //  9: alpine snow
        {0.42f, 0.68f, 0.84f, 0.16f, 0.0f, 0, 0, 0, 0}, // 10: glacier ice
        {0.16f, 0.10f, 0.06f, 0.90f, 0.0f, 0, 0, 0, 0}, // 11: oak bark
        {0.68f, 0.64f, 0.57f, 0.82f, 0.0f, 0, 0, 0, 0}, // 12: birch bark
        {0.06f, 0.17f, 0.07f, 0.84f, 0.0f, 0, 0, 0, 0}, // 13: pine needles
        {0.13f, 0.33f, 0.08f, 0.82f, 0.0f, 0, 0, 0, 0}, // 14: oak foliage
        {0.58f, 0.21f, 0.05f, 0.80f, 0.0f, 0, 0, 0, 0}, // 15: autumn foliage
        {0.48f, 0.46f, 0.42f, 0.76f, 0.0f, 0, 0, 0, 0}, // 16: ancient ruin stone
        {0.24f, 0.31f, 0.21f, 0.82f, 0.0f, 0, 0, 0, 0}, // 17: mossy ruin stone
        {0.95f, 0.65f, 0.15f, 0.22f, 0.0f, 1.0f, 0.68f, 0.18f, 6.0f}, // 18: glowing amber crystal
        {0.20f, 0.85f, 0.95f, 0.22f, 0.0f, 0.22f, 0.88f, 1.0f, 6.0f}, // 19: glowing cyan crystal
        {0.07f, 0.26f, 0.34f, 0.10f, 0.0f, 0, 0, 0, 0}, // 20: shallow clear water
        {0.72f, 0.42f, 0.26f, 0.30f, 0.95f, 0, 0, 0, 0}, // 21: copper / bronze trim
        {0.68f, 0.12f, 0.14f, 0.75f, 0.0f, 0, 0, 0, 0}, // 22: wildflower coral red
        {0.62f, 0.48f, 0.08f, 0.75f, 0.0f, 0, 0, 0, 0}, // 23: wildflower gold
    };
    openpbr.clear();
    palette.clear();
    openpbr.reserve(std::size(entries));
    palette.reserve(std::size(entries));
    for (const auto &e : entries) {
        assets::Material m{};
        m.values[assets::Material::base_weight] = 1.0f;
        m.values[assets::Material::base_color + 0] = e.r;
        m.values[assets::Material::base_color + 1] = e.g;
        m.values[assets::Material::base_color + 2] = e.b;
        m.values[assets::Material::base_metalness] = e.metalness;
        m.values[assets::Material::specular_weight] = 1.0f;
        m.values[assets::Material::specular_roughness] = e.roughness;
        m.values[assets::Material::emission_luminance] = e.elum;
        m.values[assets::Material::emission_color + 0] = e.er;
        m.values[assets::Material::emission_color + 1] = e.eg;
        m.values[assets::Material::emission_color + 2] = e.eb;
        openpbr.push_back(m);

        VoxelMaterial vm{};
        vm.baseRough[0] = e.r;
        vm.baseRough[1] = e.g;
        vm.baseRough[2] = e.b;
        vm.baseRough[3] = e.roughness;
        vm.emitMetal[0] = e.er * e.elum;
        vm.emitMetal[1] = e.eg * e.elum;
        vm.emitMetal[2] = e.eb * e.elum;
        vm.emitMetal[3] = e.metalness;
        palette.push_back(vm);
    }
}

uint32_t packVoxelBrick(const uint8_t occ[512], const uint16_t mats[512],
                        std::vector<VoxelBrick> &bricks, std::vector<uint32_t> &matData,
                        VoxelStats *stats) {
    uint32_t count = 0;
    uint16_t localPal[4]{};
    uint32_t distinct = 0;
    bool exceeds4 = false;

    VoxelBrick b{};
    uint32_t mip2 = 0;
    for (uint32_t y = 0; y < 8; ++y) {
        for (uint32_t z = 0; z < 8; ++z) {
            for (uint32_t x = 0; x < 8; ++x) {
                uint32_t idx = (y << 6) | (z << 3) | x;
                if (!occ[idx])
                    continue;
                ++count;
                b.occ[idx >> 5] |= 1u << (idx & 31u);
                uint32_t m4 = ((y >> 1) << 4) | ((z >> 1) << 2) | (x >> 1);
                b.mip4[m4 >> 5] |= 1u << (m4 & 31u);
                uint32_t m2 = ((y >> 2) << 2) | ((z >> 2) << 1) | (x >> 2);
                mip2 |= 1u << m2;

                uint16_t m = mats[idx] & 0x7fffu;
                if (!exceeds4) {
                    bool found = false;
                    for (uint32_t k = 0; k < distinct; ++k) {
                        if (localPal[k] == m) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        if (distinct < 4)
                            localPal[distinct++] = m;
                        else
                            exceeds4 = true;
                    }
                }
            }
        }
    }

    if (count == 0)
        return 0u;

    if (count == 512 && !exceeds4 && distinct == 1) {
        if (stats)
            ++stats->solidBricks;
        return VOXEL_SOLID_BIT | uint32_t(localPal[0]);
    }

    if (!exceeds4 && distinct == 1) {
        b.flags = (mip2 & 0xffu) | (0u << 8) | (uint32_t(localPal[0]) << 16);
        b.matOffset = 0;
        if (stats)
            ++stats->uniformBricks;
    } else if (!exceeds4) {
        b.flags = (mip2 & 0xffu) | (1u << 8);
        b.matOffset = uint32_t(matData.size());
        matData.push_back(uint32_t(localPal[0]) | (uint32_t(localPal[1]) << 16));
        matData.push_back(uint32_t(localPal[2]) | (uint32_t(localPal[3]) << 16));
        for (uint32_t w = 0; w < 32; ++w) {
            uint32_t packed = 0;
            for (uint32_t i = 0; i < 16; ++i) {
                uint32_t idx = w * 16 + i;
                uint32_t code = 0;
                if (occ[idx]) {
                    uint16_t m = mats[idx] & 0x7fffu;
                    for (uint32_t k = 0; k < distinct; ++k) {
                        if (localPal[k] == m) {
                            code = k;
                            break;
                        }
                    }
                }
                packed |= code << (i * 2u);
            }
            matData.push_back(packed);
        }
        if (stats)
            ++stats->palette2Bricks;
    } else {
        b.flags = (mip2 & 0xffu) | (2u << 8);
        b.matOffset = uint32_t(matData.size());
        for (uint32_t w = 0; w < 128; ++w) {
            uint32_t packed = 0;
            for (uint32_t i = 0; i < 4; ++i) {
                uint32_t idx = w * 4 + i;
                uint32_t m = occ[idx] ? (uint32_t(mats[idx]) & 0xffu) : 0u;
                packed |= m << (i * 8u);
            }
            matData.push_back(packed);
        }
        if (stats)
            ++stats->palette8Bricks;
    }

    uint32_t brickIndex = uint32_t(bricks.size());
    bricks.push_back(b);
    if (stats)
        ++stats->totalBricks;
    return brickIndex + 1u;
}

void rebuildVoxelMacroOccupancy(VoxelWorldData &data) {
    std::memset(data.uniforms.macroOcc, 0, sizeof(data.uniforms.macroOcc));
    for (uint32_t lvl = 0; lvl < data.uniforms.numLevels; ++lvl) {
        const auto &info = data.uniforms.levels[lvl];
        const uint32_t base = info.dirOffset;
        uint32_t *macro = data.uniforms.macroOcc + lvl * VOXEL_MACRO_WORDS;
        for (int32_t by = 0; by < int32_t(VOXEL_GRID_Y); ++by) {
            for (int32_t bz = 0; bz < int32_t(VOXEL_GRID_Z); ++bz) {
                for (int32_t bx = 0; bx < int32_t(VOXEL_GRID_X); ++bx) {
                    int32_t wx = info.originBrick[0] + bx;
                    int32_t wy = info.originBrick[1] + by;
                    int32_t wz = info.originBrick[2] + bz;
                    if (data.directory[base + toroidalDirIndex(wx, wy, wz)] != 0u) {
                        uint32_t midx = toroidalMacroIndex(wx, wy, wz);
                        macro[midx >> 5] |= 1u << (midx & 31u);
                    }
                }
            }
        }
    }
}

VoxelWorldData generateProceduralVoxelWorld(uint64_t seed) {
    auto t0 = Clock::now();
    VoxelWorldData data{};
    data.stats.seed = seed;
    buildVoxelPalette(data.openpbr, data.palette);
    data.directory.assign(VOXEL_LEVELS * VOXEL_LEVEL_CELLS, 0u);

    const TerrainParams tp = makeTerrainParams(seed);
    data.uniforms.numLevels = VOXEL_LEVELS;
    data.uniforms.lodScale = 1.0f;
    data.uniforms.farPlane = 1200.0f;

    for (uint32_t lvl = 0; lvl < VOXEL_LEVELS; ++lvl) {
        auto &info = data.uniforms.levels[lvl];
        info.brickSize = float(1u << lvl);
        info.voxelSize = VOXEL_BASE_SIZE * info.brickSize;
        info.invBrickSize = 1.0f / info.brickSize;
        info.dirOffset = lvl * VOXEL_LEVEL_CELLS;
        info.originBrick[0] = -int32_t(VOXEL_GRID_X / 2);
        info.originBrick[1] = -int32_t(VOXEL_GRID_Y / 4);
        info.originBrick[2] = -int32_t(VOXEL_GRID_Z / 2);
    }

    struct ThreadOut {
        std::vector<VoxelBrick> bricks;
        std::vector<uint32_t> matData;
        struct DirWrite {
            uint32_t dirIdx;
            uint32_t entry;
        };
        std::vector<DirWrite> writes;
        VoxelStats stats{};
    };

    const uint32_t numThreads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    for (uint32_t lvl = 0; lvl < VOXEL_LEVELS; ++lvl) {
        const auto &info = data.uniforms.levels[lvl];
        const float bs = info.brickSize;
        const float vs = info.voxelSize;
        std::vector<ThreadOut> outs(numThreads);
        std::vector<std::thread> workers;
        workers.reserve(numThreads);

        for (uint32_t tid = 0; tid < numThreads; ++tid) {
            workers.emplace_back([&, tid]() {
                auto &out = outs[tid];
                uint8_t occ[512];
                uint16_t mats[512];
                ColumnInfo cols[64];

                uint32_t zStart = (VOXEL_GRID_Z * tid) / numThreads;
                uint32_t zEnd = (VOXEL_GRID_Z * (tid + 1)) / numThreads;

                for (uint32_t bz = zStart; bz < zEnd; ++bz) {
                    int32_t wbz = info.originBrick[2] + int32_t(bz);
                    for (uint32_t bx = 0; bx < VOXEL_GRID_X; ++bx) {
                        int32_t wbx = info.originBrick[0] + int32_t(bx);
                        float minH = 1e9f, maxH = -1e9f;
                        for (uint32_t lz = 0; lz < 8; ++lz) {
                            float wz = float(wbz) * bs + (float(lz) + 0.5f) * vs;
                            for (uint32_t lx = 0; lx < 8; ++lx) {
                                float wx = float(wbx) * bs + (float(lx) + 0.5f) * vs;
                                auto c = sampleColumn(tp, wx, wz);
                                cols[lz * 8 + lx] = c;
                                minH = std::min(minH, c.height);
                                maxH = std::max(maxH, c.height);
                            }
                        }
                        float minSurfaceY = std::min(minH - (lvl <= 2 ? 9.0f : 1.0f), tp.waterLevel - 1.0f);
                        float maxSurfaceY = std::max(maxH + (lvl <= 2 ? 12.0f : 1.0f), tp.waterLevel + 1.0f);
                        if (lvl <= 2) {
                            float adx = float(wbx) * bs - tp.archCx;
                            float adz = float(wbz) * bs - tp.archCz;
                            if (adx * adx + adz * adz < (tp.archRadius + tp.archThick + bs + 4.0f) *
                                                            (tp.archRadius + tp.archThick + bs + 4.0f)) {
                                maxSurfaceY = std::max(maxSurfaceY, maxH + tp.archRadius + tp.archThick + 4.0f);
                            }
                        }

                        for (uint32_t by = 0; by < VOXEL_GRID_Y; ++by) {
                            int32_t wby = info.originBrick[1] + int32_t(by);
                            float y0 = float(wby) * bs;
                            float y1 = y0 + bs;
                            if (y0 > maxSurfaceY)
                                continue;
                            if (y1 < minSurfaceY) {
                                uint16_t rock = cols[36].rockMat;
                                uint32_t dIdx = info.dirOffset + toroidalDirIndex(wbx, wby, wbz);
                                out.writes.push_back({dIdx, VOXEL_SOLID_BIT | uint32_t(rock)});
                                ++out.stats.solidBricks;
                                continue;
                            }

                            std::memset(occ, 0, sizeof(occ));
                            bool anyOcc = false;
                            for (uint32_t ly = 0; ly < 8; ++ly) {
                                float wy = y0 + (float(ly) + 0.5f) * vs;
                                for (uint32_t lz = 0; lz < 8; ++lz) {
                                    float wz = float(wbz) * bs + (float(lz) + 0.5f) * vs;
                                    for (uint32_t lx = 0; lx < 8; ++lx) {
                                        float wx = float(wbx) * bs + (float(lx) + 0.5f) * vs;
                                        uint16_t mat = 0;
                                        if (evalVoxel(tp, cols[lz * 8 + lx], wx, wy, wz, lvl, mat)) {
                                            uint32_t idx = (ly << 6) | (lz << 3) | lx;
                                            occ[idx] = 1;
                                            mats[idx] = mat;
                                            anyOcc = true;
                                        }
                                    }
                                }
                            }
                            if (anyOcc) {
                                uint32_t entry = packVoxelBrick(occ, mats, out.bricks, out.matData, &out.stats);
                                if (entry) {
                                    uint32_t dIdx = info.dirOffset + toroidalDirIndex(wbx, wby, wbz);
                                    out.writes.push_back({dIdx, entry});
                                }
                            }
                        }
                    }
                }
            });
        }
        for (auto &w : workers)
            w.join();

        for (const auto &out : outs) {
            uint32_t brickBase = uint32_t(data.bricks.size());
            uint32_t matBase = uint32_t(data.matData.size());
            data.matData.insert(data.matData.end(), out.matData.begin(), out.matData.end());
            data.bricks.reserve(data.bricks.size() + out.bricks.size());
            for (auto b : out.bricks) {
                uint32_t mode = (b.flags >> 8) & 3u;
                if (mode != 0)
                    b.matOffset += matBase;
                data.bricks.push_back(b);
            }
            for (const auto &w : out.writes) {
                uint32_t entry = w.entry;
                if ((entry & VOXEL_SOLID_BIT) == 0 && entry != 0)
                    entry += brickBase;
                data.directory[w.dirIdx] = entry;
            }
            data.stats.totalBricks += out.stats.totalBricks;
            data.stats.solidBricks += out.stats.solidBricks;
            data.stats.uniformBricks += out.stats.uniformBricks;
            data.stats.palette2Bricks += out.stats.palette2Bricks;
            data.stats.palette8Bricks += out.stats.palette8Bricks;
            data.stats.levelBricks[lvl] += out.stats.totalBricks;
        }
    }

    rebuildVoxelMacroOccupancy(data);
    generateHorizonRings(tp, data);

    float eyeX = -tp.archCx * 1.4f + 16.0f;
    float eyeZ = -tp.archCz * 1.4f + 22.0f;
    float groundAtEye = std::max(sampleBaseHeight(tp, eyeX, eyeZ), tp.waterLevel);
    float groundAtArch = std::max(sampleBaseHeight(tp, tp.archCx, tp.archCz), tp.waterLevel);
    data.defaultEye = {eyeX, groundAtEye + 11.5f, eyeZ};
    data.defaultTarget = {tp.archCx, groundAtArch + 4.5f, tp.archCz};

    data.stats.generateMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
    data.stats.vramBytes = data.directory.size() * sizeof(uint32_t) +
                           data.bricks.size() * sizeof(VoxelBrick) +
                           data.matData.size() * sizeof(uint32_t) +
                           data.palette.size() * sizeof(VoxelMaterial) +
                           data.openpbr.size() * sizeof(assets::Material) +
                           data.stats.horizonVramBytes +
                           sizeof(VoxelUniforms) * VERA_IN_FLIGHT;
    return data;
}

VoxelWorldData buildTestVoxelWorld() {
    VoxelWorldData data{};
    data.stats.seed = 42;
    buildVoxelPalette(data.openpbr, data.palette);
    data.directory.assign(VOXEL_LEVELS * VOXEL_LEVEL_CELLS, 0u);
    data.uniforms.numLevels = VOXEL_LEVELS;
    data.uniforms.lodScale = 1.0f;
    data.uniforms.farPlane = 1200.0f;

    for (uint32_t lvl = 0; lvl < VOXEL_LEVELS; ++lvl) {
        auto &info = data.uniforms.levels[lvl];
        info.brickSize = float(1u << lvl);
        info.voxelSize = VOXEL_BASE_SIZE * info.brickSize;
        info.invBrickSize = 1.0f / info.brickSize;
        info.dirOffset = lvl * VOXEL_LEVEL_CELLS;
        info.originBrick[0] = -int32_t(VOXEL_GRID_X / 2);
        info.originBrick[1] = -int32_t(VOXEL_GRID_Y / 4);
        info.originBrick[2] = -int32_t(VOXEL_GRID_Z / 2);
    }

    auto setBrick = [&](uint32_t lvl, int32_t bx, int32_t by, int32_t bz,
                        const uint8_t occ[512], const uint16_t mats[512]) {
        uint32_t entry = packVoxelBrick(occ, mats, data.bricks, data.matData, &data.stats);
        data.directory[data.uniforms.levels[lvl].dirOffset + toroidalDirIndex(bx, by, bz)] = entry;
    };

    uint8_t occ[512];
    uint16_t mats[512];

    // 1. L0 (0, 0, 0): Mode 0 uniform sparse brick (staircase)
    std::memset(occ, 0, sizeof(occ));
    std::memset(mats, 0, sizeof(mats));
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t x = 0; x < 8; ++x)
                if (x + y <= 7) {
                    uint32_t idx = (y << 6) | (z << 3) | x;
                    occ[idx] = 1;
                    mats[idx] = 4;
                }
    setBrick(0, 0, 0, 0, occ, mats);

    // 2. L0 (2, 0, 0): Mode 1 2-bit local palette brick (3 materials)
    std::memset(occ, 0, sizeof(occ));
    for (uint32_t y = 0; y < 6; ++y)
        for (uint32_t z = 1; z < 7; ++z)
            for (uint32_t x = 1; x < 7; ++x) {
                uint32_t idx = (y << 6) | (z << 3) | x;
                occ[idx] = 1;
                mats[idx] = (y == 5) ? 0 : (y >= 3 ? 3 : 6);
            }
    setBrick(0, 2, 0, 0, occ, mats);

    // 3. L0 (-2, 0, 0): Mode 2 8-bit palette brick (6 distinct materials)
    std::memset(occ, 0, sizeof(occ));
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t x = 0; x < 8; ++x)
                if ((x < 4) || (y < 4)) {
                    uint32_t idx = (y << 6) | (z << 3) | x;
                    occ[idx] = 1;
                    mats[idx] = uint16_t((x + y + z) % 6 + 10);
                }
    setBrick(0, -2, 0, 0, occ, mats);

    // 4. L0 (0, 0, -3): Solid uniform brick shortcut
    std::memset(occ, 1, sizeof(occ));
    for (uint32_t i = 0; i < 512; ++i)
        mats[i] = 9;
    setBrick(0, 0, 0, -3, occ, mats);

    // 5. L1 (20, 0, 0): solid brick at L1 (world x = 40..42 m)
    for (uint32_t i = 0; i < 512; ++i)
        mats[i] = 18;
    setBrick(1, 20, 0, 0, occ, mats);

    // 6. L2 (20, 0, 0): sparse brick at L2 (world x = 80..84 m)
    std::memset(occ, 0, sizeof(occ));
    for (uint32_t y = 0; y < 8; ++y)
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t x = 0; x < 8; ++x)
                if ((x + y + z) % 2 == 0) {
                    uint32_t idx = (y << 6) | (z << 3) | x;
                    occ[idx] = 1;
                    mats[idx] = 19;
                }
    setBrick(2, 20, 0, 0, occ, mats);

    // 7. L4 (20, 0, 0): solid brick at L4 (world x = 320..336 m)
    std::memset(occ, 1, sizeof(occ));
    for (uint32_t i = 0; i < 512; ++i)
        mats[i] = 6;
    setBrick(4, 20, 0, 0, occ, mats);

    rebuildVoxelMacroOccupancy(data);
    data.uniforms.horizonEnabled = 0u;
    data.defaultEye = {0.5f, 3.0f, 6.0f};
    data.defaultTarget = {0.5f, 0.5f, 0.0f};
    return data;
}

vec3 voxelFaceNormalCPU(uint32_t face) noexcept {
    static constexpr vec3 normals[6] = {
        {1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1},
    };
    return normals[face < 6 ? face : 0];
}

namespace {

inline vec3 safeInvDirCPU(vec3 d) noexcept {
    return {std::abs(d.x) < 1e-7f ? 0.0f : 1.0f / d.x,
            std::abs(d.y) < 1e-7f ? 0.0f : 1.0f / d.y,
            std::abs(d.z) < 1e-7f ? 0.0f : 1.0f / d.z};
}
inline vec3 boundaryTCPU(vec3 origin, vec3 target, vec3 d, vec3 invDir) noexcept {
    return {std::abs(d.x) < 1e-7f ? 1e30f : (target.x - origin.x) * invDir.x,
            std::abs(d.y) < 1e-7f ? 1e30f : (target.y - origin.y) * invDir.y,
            std::abs(d.z) < 1e-7f ? 1e30f : (target.z - origin.z) * invDir.z};
}
inline vec3 deltaTCPU(float size, vec3 d, vec3 invDir) noexcept {
    return {std::abs(d.x) < 1e-7f ? 1e30f : std::abs(size * invDir.x),
            std::abs(d.y) < 1e-7f ? 1e30f : std::abs(size * invDir.y),
            std::abs(d.z) < 1e-7f ? 1e30f : std::abs(size * invDir.z)};
}

inline bool intersectAABBCPU(vec3 origin, vec3 dir, vec3 invDir, vec3 bmin, vec3 bmax,
                             float &t0, float &t1, uint32_t &entryFace) noexcept {
    vec3 tSmall{}, tBig{};
    for (int a = 0; a < 3; ++a) {
        if (std::abs(dir[a]) < 1e-7f) {
            if (origin[a] < bmin[a] || origin[a] >= bmax[a])
                return false;
            tSmall[a] = -1e30f;
            tBig[a] = 1e30f;
        } else {
            float ta = (bmin[a] - origin[a]) * invDir[a];
            float tb = (bmax[a] - origin[a]) * invDir[a];
            tSmall[a] = std::min(ta, tb);
            tBig[a] = std::max(ta, tb);
        }
    }
    t0 = std::max(tSmall.x, std::max(tSmall.y, tSmall.z));
    t1 = std::min(tBig.x, std::min(tBig.y, tBig.z));
    uint32_t axis = (tSmall.x >= tSmall.y && tSmall.x >= tSmall.z) ? 0u : (tSmall.y >= tSmall.z ? 1u : 2u);
    entryFace = axis * 2u + (dir[axis] >= 0.0f ? 1u : 0u);
    return t1 >= std::max(t0, 0.0f);
}

inline uint32_t sampleBrickMaterialCPU(const VoxelWorldData &w, const VoxelBrick &b,
                                       uint32_t x, uint32_t y, uint32_t z) noexcept {
    uint32_t mode = (b.flags >> 8) & 3u;
    if (mode == 0u)
        return (b.flags >> 16) & 0x7fffu;
    uint32_t idx = (y << 6) | (z << 3) | x;
    if (mode == 1u) {
        uint32_t word = w.matData[b.matOffset + 2u + (idx >> 4)];
        uint32_t code = (word >> ((idx & 15u) * 2u)) & 3u;
        uint32_t palWord = w.matData[b.matOffset + (code >> 1)];
        return (palWord >> ((code & 1u) * 16u)) & 0x7fffu;
    }
    uint32_t word = w.matData[b.matOffset + (idx >> 2)];
    return (word >> ((idx & 3u) * 8u)) & 0xffu;
}

inline bool traceBrickCPU(const VoxelWorldData &w, const VoxelBrick &b, vec3 brickOrigin, float voxelSize,
                          vec3 origin, vec3 dir, vec3 invDir, glm::ivec3 step,
                          float tEnter, float tExit, uint32_t entryFace,
                          float &hitT, uint32_t &hitFace, uint32_t &hitMat) noexcept {
    float invVoxel = 1.0f / voxelSize;
    vec3 pEnter = (origin + dir * tEnter - brickOrigin) * invVoxel;
    glm::ivec3 cell = glm::clamp(glm::ivec3(glm::floor(pEnter)), glm::ivec3(0), glm::ivec3(7));
    glm::ivec3 stepPos = glm::max(step, glm::ivec3(0));
    vec3 tMax = boundaryTCPU(origin, brickOrigin + vec3(cell + stepPos) * voxelSize, dir, invDir);
    vec3 tDelta = deltaTCPU(voxelSize, dir, invDir);

    float tCur = tEnter;
    uint32_t face = entryFace;
    uint32_t mip2 = b.flags & 0xffu;

    for (int iter = 0; iter < 32; ++iter) {
        uint32_t m2Bit = ((uint32_t(cell.y) >> 2) << 2) | ((uint32_t(cell.z) >> 2) << 1) | (uint32_t(cell.x) >> 2);
        if ((mip2 & (1u << m2Bit)) == 0u) {
            glm::ivec3 bound(step.x > 0 ? ((cell.x | 3) + 1) : (cell.x & ~3),
                             step.y > 0 ? ((cell.y | 3) + 1) : (cell.y & ~3),
                             step.z > 0 ? ((cell.z | 3) + 1) : (cell.z & ~3));
            vec3 tb = boundaryTCPU(origin, brickOrigin + vec3(bound) * voxelSize, dir, invDir);
            uint32_t a = (tb.x <= tb.y && tb.x <= tb.z) ? 0u : (tb.y <= tb.z ? 1u : 2u);
            float tJump = tb[a];
            if (tJump >= tExit)
                return false;
            tCur = tJump;
            face = a * 2u + (step[a] > 0 ? 1u : 0u);
            vec3 np = (origin + dir * tJump - brickOrigin) * invVoxel;
            cell = glm::clamp(glm::ivec3(glm::floor(np)), glm::ivec3(0), glm::ivec3(7));
            cell[a] = step[a] > 0 ? bound[a] : (bound[a] - 1);
            if (cell[a] < 0 || cell[a] > 7)
                return false;
            tMax = boundaryTCPU(origin, brickOrigin + vec3(cell + stepPos) * voxelSize, dir, invDir);
            continue;
        }

        uint32_t m4Bit = ((uint32_t(cell.y) >> 1) << 4) | ((uint32_t(cell.z) >> 1) << 2) | (uint32_t(cell.x) >> 1);
        if ((b.mip4[m4Bit >> 5] & (1u << (m4Bit & 31u))) == 0u) {
            glm::ivec3 bound(step.x > 0 ? ((cell.x | 1) + 1) : (cell.x & ~1),
                             step.y > 0 ? ((cell.y | 1) + 1) : (cell.y & ~1),
                             step.z > 0 ? ((cell.z | 1) + 1) : (cell.z & ~1));
            vec3 tb = boundaryTCPU(origin, brickOrigin + vec3(bound) * voxelSize, dir, invDir);
            uint32_t a = (tb.x <= tb.y && tb.x <= tb.z) ? 0u : (tb.y <= tb.z ? 1u : 2u);
            float tJump = tb[a];
            if (tJump >= tExit)
                return false;
            tCur = tJump;
            face = a * 2u + (step[a] > 0 ? 1u : 0u);
            vec3 np = (origin + dir * tJump - brickOrigin) * invVoxel;
            cell = glm::clamp(glm::ivec3(glm::floor(np)), glm::ivec3(0), glm::ivec3(7));
            cell[a] = step[a] > 0 ? bound[a] : (bound[a] - 1);
            if (cell[a] < 0 || cell[a] > 7)
                return false;
            tMax = boundaryTCPU(origin, brickOrigin + vec3(cell + stepPos) * voxelSize, dir, invDir);
            continue;
        }

        uint32_t bit = (uint32_t(cell.y) << 6) | (uint32_t(cell.z) << 3) | uint32_t(cell.x);
        if ((b.occ[bit >> 5] & (1u << (bit & 31u))) != 0u) {
            hitT = tCur;
            hitFace = face;
            hitMat = sampleBrickMaterialCPU(w, b, uint32_t(cell.x), uint32_t(cell.y), uint32_t(cell.z));
            return true;
        }

        uint32_t a = (tMax.x <= tMax.y && tMax.x <= tMax.z) ? 0u : (tMax.y <= tMax.z ? 1u : 2u);
        tCur = tMax[a];
        if (tCur >= tExit)
            return false;
        tMax[a] += tDelta[a];
        cell[a] += step[a];
        face = a * 2u + (step[a] > 0 ? 1u : 0u);
        if (cell[a] < 0 || cell[a] > 7)
            return false;
    }
    return false;
}

inline uint32_t desiredLodCPU(float t, float coneSpread, uint32_t numLevels) noexcept {
    if (coneSpread <= 0.0f)
        return 0u;
    float target = t * coneSpread;
    if (target <= VOXEL_BASE_SIZE)
        return 0u;
    int l = int(std::floor(std::log2(target / VOXEL_BASE_SIZE)));
    return uint32_t(std::clamp(l, 0, int(numLevels) - 1));
}

} // namespace

VoxelHitCPU voxelTraceCPU(const VoxelWorldData &w, vec3 origin, vec3 dir,
                          float tMin, float tMax, float coneSpread, bool /*visibilityOnly*/) {
    VoxelHitCPU res{};
    vec3 invDir = safeInvDirCPU(dir);
    glm::ivec3 step(dir.x >= 0.0f ? 1 : -1, dir.y >= 0.0f ? 1 : -1, dir.z >= 0.0f ? 1 : -1);
    glm::ivec3 stepPos = glm::max(step, glm::ivec3(0));

    const auto &outer = w.uniforms.levels[w.uniforms.numLevels - 1];
    vec3 outerMin = vec3(outer.originBrick[0], outer.originBrick[1], outer.originBrick[2]) * outer.brickSize;
    vec3 outerMax = outerMin + vec3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * outer.brickSize;
    float tOuter0 = 0.0f, tOuter1 = 0.0f;
    uint32_t outerFace = 0;
    if (!intersectAABBCPU(origin, dir, invDir, outerMin, outerMax, tOuter0, tOuter1, outerFace))
        return res;

    float t = std::max(tMin, tOuter0);
    float tEnd = std::min(tMax, tOuter1);
    if (t >= tEnd)
        return res;

    uint32_t face = (tOuter0 > tMin) ? outerFace : 0u;
    uint32_t lod = desiredLodCPU(t, coneSpread, w.uniforms.numLevels);

    auto findContainingLod = [&](vec3 p, uint32_t minLod) -> uint32_t {
        for (uint32_t l = minLod; l < w.uniforms.numLevels; ++l) {
            const auto &lv = w.uniforms.levels[l];
            vec3 bmin = vec3(lv.originBrick[0], lv.originBrick[1], lv.originBrick[2]) * lv.brickSize;
            vec3 bmax = bmin + vec3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * lv.brickSize;
            if (p.x >= bmin.x && p.y >= bmin.y && p.z >= bmin.z &&
                p.x < bmax.x && p.y < bmax.y && p.z < bmax.z)
                return l;
        }
        return w.uniforms.numLevels;
    };

    vec3 pStart = origin + dir * (t + 1e-4f);
    lod = findContainingLod(pStart, lod);

    for (int lodIter = 0; lodIter < 8 && lod < w.uniforms.numLevels && t < tEnd; ++lodIter) {
        bool promoted = false;
        const auto &lv = w.uniforms.levels[lod];
        vec3 lvMin = vec3(lv.originBrick[0], lv.originBrick[1], lv.originBrick[2]) * lv.brickSize;
        vec3 tDelta = deltaTCPU(lv.brickSize, dir, invDir);

        vec3 pLocal = (origin + dir * (t + 1e-4f) - lvMin) * lv.invBrickSize;
        glm::ivec3 bc = glm::clamp(glm::ivec3(glm::floor(pLocal)), glm::ivec3(0),
                                   glm::ivec3(VOXEL_GRID_X - 1, VOXEL_GRID_Y - 1, VOXEL_GRID_Z - 1));
        vec3 tMaxB = boundaryTCPU(origin, lvMin + vec3(bc + stepPos) * lv.brickSize, dir, invDir);
        const uint32_t *macro = w.uniforms.macroOcc + lod * VOXEL_MACRO_WORDS;

        for (int iter = 0; iter < 160; ++iter) {
            int32_t wbx = lv.originBrick[0] + bc.x;
            int32_t wby = lv.originBrick[1] + bc.y;
            int32_t wbz = lv.originBrick[2] + bc.z;

            uint32_t midx = toroidalMacroIndex(wbx, wby, wbz);
            if ((macro[midx >> 5] & (1u << (midx & 31u))) == 0u) {
                glm::ivec3 bound(step.x > 0 ? ((bc.x | 3) + 1) : (bc.x & ~3),
                                 step.y > 0 ? ((bc.y | 3) + 1) : (bc.y & ~3),
                                 step.z > 0 ? ((bc.z | 3) + 1) : (bc.z & ~3));
                vec3 tb = boundaryTCPU(origin, lvMin + vec3(bound) * lv.brickSize, dir, invDir);
                uint32_t a = (tb.x <= tb.y && tb.x <= tb.z) ? 0u : (tb.y <= tb.z ? 1u : 2u);
                float tJump = tb[a];
                if (tJump >= tEnd)
                    return res;
                t = tJump;
                face = a * 2u + (step[a] > 0 ? 1u : 0u);
                uint32_t wantLod = desiredLodCPU(t, coneSpread, w.uniforms.numLevels);
                if (wantLod > lod) {
                    lod = findContainingLod(origin + dir * (t + 1e-4f), wantLod);
                    promoted = true;
                    break;
                }
                vec3 np = (origin + dir * t - lvMin) * lv.invBrickSize;
                bc = glm::clamp(glm::ivec3(glm::floor(np)), glm::ivec3(0),
                                glm::ivec3(VOXEL_GRID_X - 1, VOXEL_GRID_Y - 1, VOXEL_GRID_Z - 1));
                bc[a] = step[a] > 0 ? bound[a] : (bound[a] - 1);
                if (bc.x < 0 || bc.x >= int32_t(VOXEL_GRID_X) ||
                    bc.y < 0 || bc.y >= int32_t(VOXEL_GRID_Y) ||
                    bc.z < 0 || bc.z >= int32_t(VOXEL_GRID_Z)) {
                    lod = findContainingLod(origin + dir * (t + 1e-4f), lod + 1u);
                    promoted = true;
                    break;
                }
                tMaxB = boundaryTCPU(origin, lvMin + vec3(bc + stepPos) * lv.brickSize, dir, invDir);
                continue;
            }

            uint32_t nextAxis = (tMaxB.x <= tMaxB.y && tMaxB.x <= tMaxB.z) ? 0u : (tMaxB.y <= tMaxB.z ? 1u : 2u);
            float tBrickExit = std::min(tMaxB[nextAxis], tEnd);

            uint32_t entry = w.directory[lv.dirOffset + toroidalDirIndex(wbx, wby, wbz)];
            if (entry != 0u) {
                if ((entry & VOXEL_SOLID_BIT) != 0u) {
                    res.hit = true;
                    res.distance = t;
                    res.face = face;
                    res.material = entry & 0x7fffu;
                    res.lod = lod;
                    res.position = origin + dir * t;
                    return res;
                }
                vec3 brickOrigin = lvMin + vec3(bc) * lv.brickSize;
                float hitT = 0.0f;
                uint32_t hitFace = 0, hitMat = 0;
                if (traceBrickCPU(w, w.bricks[entry - 1u], brickOrigin, lv.voxelSize,
                                  origin, dir, invDir, step, t, tBrickExit, face,
                                  hitT, hitFace, hitMat)) {
                    res.hit = true;
                    res.distance = hitT;
                    res.face = hitFace;
                    res.material = hitMat;
                    res.lod = lod;
                    res.position = origin + dir * hitT;
                    return res;
                }
            }

            t = tMaxB[nextAxis];
            if (t >= tEnd)
                return res;
            tMaxB[nextAxis] += tDelta[nextAxis];
            bc[nextAxis] += step[nextAxis];
            face = nextAxis * 2u + (step[nextAxis] > 0 ? 1u : 0u);

            uint32_t wantLod = desiredLodCPU(t, coneSpread, w.uniforms.numLevels);
            if (wantLod > lod ||
                bc.x < 0 || bc.x >= int32_t(VOXEL_GRID_X) ||
                bc.y < 0 || bc.y >= int32_t(VOXEL_GRID_Y) ||
                bc.z < 0 || bc.z >= int32_t(VOXEL_GRID_Z)) {
                lod = findContainingLod(origin + dir * (t + 1e-4f), std::max(lod + 1u, wantLod));
                promoted = true;
                break;
            }
        }
        if (!promoted) break;
    }
    return res;
}

void VoxelWorldGPU::init(Context &ctx, VoxelWorldData &&data) {
    cpu = std::move(data);
    uploadDeviceBuffer(ctx, directoryBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.directory.data(), cpu.directory.size() * sizeof(uint32_t));
    if (cpu.bricks.empty())
        cpu.bricks.push_back(VoxelBrick{});
    uploadDeviceBuffer(ctx, brickBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.bricks.data(), cpu.bricks.size() * sizeof(VoxelBrick));
    if (cpu.matData.empty())
        cpu.matData.push_back(0u);
    uploadDeviceBuffer(ctx, matDataBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.matData.data(), cpu.matData.size() * sizeof(uint32_t));
    uploadDeviceBuffer(ctx, paletteBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.palette.data(), cpu.palette.size() * sizeof(VoxelMaterial));
    uploadDeviceBuffer(ctx, openpbrBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.openpbr.data(), cpu.openpbr.size() * sizeof(assets::Material));
    if (cpu.horizonBase.empty())
        cpu.horizonBase.push_back(0u);
    if (cpu.horizonMips.empty())
        cpu.horizonMips.push_back(-1024.0f);
    uploadDeviceBuffer(ctx, horizonBaseBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.horizonBase.data(), cpu.horizonBase.size() * sizeof(uint32_t));
    uploadDeviceBuffer(ctx, horizonMipBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.horizonMips.data(), cpu.horizonMips.size() * sizeof(float));
    for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i)
        uniformBuf[i].init(ctx, sizeof(VoxelUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &cpu.uniforms);

    vramBytes = directoryBuf.size + brickBuf.size + matDataBuf.size + paletteBuf.size + openpbrBuf.size +
                horizonBaseBuf.size + horizonMipBuf.size + sizeof(VoxelUniforms) * VERA_IN_FLIGHT;
    cpu.stats.vramBytes = vramBytes;
}

void VoxelWorldGPU::updateUniforms(uint32_t slot, float pixelAngle, float lodScale, float farPlane,
                                   bool prepassEnabled, bool horizonEnabled) {
    cpu.uniforms.pixelAngle = pixelAngle;
    cpu.uniforms.lodScale = lodScale;
    cpu.uniforms.farPlane = farPlane;
    cpu.uniforms.levels[0].pad = prepassEnabled ? 1u : 0u;
    cpu.uniforms.horizonEnabled = (horizonEnabled && cpu.horizonBase.size() >= VOXEL_HORIZON_TEXELS) ? 1u : 0u;
    std::memcpy(uniformBuf[slot].mapped, &cpu.uniforms, sizeof(VoxelUniforms));
}

bool sampleVoxelHorizonCPU(const VoxelWorldData &world, float x, float z, float &outHeight, uint16_t &outMat) noexcept {
    if (world.horizonBase.size() < VOXEL_HORIZON_RINGS * VOXEL_HORIZON_TEXELS)
        return false;
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        const auto &ring = world.uniforms.horizonRings[r];
        float fx = x * ring.invCellSize - float(ring.originCell[0]);
        float fz = z * ring.invCellSize - float(ring.originCell[1]);
        if (fx >= 0.0f && fx < float(VOXEL_HORIZON_SIZE - 1) &&
            fz >= 0.0f && fz < float(VOXEL_HORIZON_SIZE - 1)) {
            int32_t ix = int32_t(std::floor(fx));
            int32_t iz = int32_t(std::floor(fz));
            float u = fx - float(ix);
            float v = fz - float(iz);
            int32_t wcx = ring.originCell[0] + ix;
            int32_t wcz = ring.originCell[1] + iz;
            uint32_t off = ring.baseOffset;
            uint32_t w00 = world.horizonBase[off + horizonToroidalIndex(wcx, wcz)];
            uint32_t w10 = world.horizonBase[off + horizonToroidalIndex(wcx + 1, wcz)];
            uint32_t w01 = world.horizonBase[off + horizonToroidalIndex(wcx, wcz + 1)];
            uint32_t w11 = world.horizonBase[off + horizonToroidalIndex(wcx + 1, wcz + 1)];
            float h00 = unpackHorizonHeight(w00);
            float h10 = unpackHorizonHeight(w10);
            float h01 = unpackHorizonHeight(w01);
            float h11 = unpackHorizonHeight(w11);
            float a = h00 + (h10 - h00) * u;
            float b = h01 + (h11 - h01) * u;
            outHeight = a + (b - a) * v;
            uint32_t nearW = (u < 0.5f) ? ((v < 0.5f) ? w00 : w01) : ((v < 0.5f) ? w10 : w11);
            outMat = uint16_t((nearW >> 16) & 0xffu);
            return true;
        }
    }
    return false;
}

} // namespace vera
