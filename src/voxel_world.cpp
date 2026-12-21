#include "voxel_world.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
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

struct CustomGeneratorState {
    bool active = false;
    VeraVoxelGenerator gen{};
};

struct ColumnInfo {
    float height;
    float temp;
    float moisture;
    float slope;
    float waterLevel;
    float treeDensity;
    uint16_t surfaceMat;
    uint16_t subMat;
    uint16_t rockMat;
    uint16_t waterMat;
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

inline ColumnInfo sampleColumn(const TerrainParams &p, float x, float z,
                               const CustomGeneratorState *custom = nullptr) noexcept {
    ColumnInfo c{};
    if (custom && custom->active && custom->gen.eval_column) {
        VeraVoxelColumn vc{};
        vc.water_level = custom->gen.default_water_level;
        vc.surface_mat = 0;
        vc.sub_mat = 3;
        vc.rock_mat = 4;
        vc.water_mat = 20;
        custom->gen.eval_column(custom->gen.user_data, x, z, &vc);
        c.height = std::isfinite(vc.height) ? std::clamp(vc.height, -512.0f, 512.0f) : 0.0f;
        c.waterLevel = std::isfinite(vc.water_level) ? vc.water_level : -1e6f;
        c.slope = std::isfinite(vc.slope) ? std::max(0.0f, vc.slope) : 0.0f;
        c.treeDensity = std::isfinite(vc.tree_density) ? std::clamp(vc.tree_density, 0.0f, 1.0f) : 0.0f;
        c.surfaceMat = uint16_t(vc.surface_mat % 24u);
        c.subMat = uint16_t(vc.sub_mat % 24u);
        c.rockMat = uint16_t(vc.rock_mat % 24u);
        c.waterMat = vc.water_mat ? uint16_t(vc.water_mat % 24u) : 20u;
        return c;
    }
    c.waterLevel = p.waterLevel;
    c.waterMat = 20u;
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
                      uint32_t lod, uint16_t &mat, float voxelSize = 0.125f,
                      const CustomGeneratorState *custom = nullptr) noexcept {
    if (custom && custom->active && custom->gen.eval_column) {
        if (custom->gen.eval_voxel) {
            VeraVoxelColumn vc{};
            vc.height = col.height;
            vc.water_level = col.waterLevel;
            vc.slope = col.slope;
            vc.tree_density = col.treeDensity;
            vc.surface_mat = col.surfaceMat;
            vc.sub_mat = col.subMat;
            vc.rock_mat = col.rockMat;
            vc.water_mat = col.waterMat;
            uint8_t r = custom->gen.eval_voxel(custom->gen.user_data, wx, wy, wz, &vc, voxelSize, lod);
            if (r == 0u)
                return false;
            mat = uint16_t((r - 1u) % 24u);
            return true;
        }
        float depth = col.height - wy;
        if (depth >= 0.0f) {
            if (depth < std::max(0.45f, voxelSize * 1.1f))
                mat = col.surfaceMat;
            else if (depth < 2.6f)
                mat = col.subMat;
            else
                mat = col.rockMat;
            return true;
        }
        if (wy <= col.waterLevel) {
            mat = col.waterMat;
            return true;
        }
        return false;
    }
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

inline void computeIdealOriginBrick(glm::dvec3 eye, double invBrickSize, int32_t out[3]) noexcept {
    // Snap to 4-brick macro-cell boundaries so toroidal 4x4x4 macroOcc cells never alias across clipmap edges
    out[0] = (int32_t(std::floor(eye.x * invBrickSize)) - int32_t(VOXEL_GRID_X / 2)) & ~3;
    out[1] = (int32_t(std::floor(eye.y * invBrickSize)) - int32_t(VOXEL_GRID_Y / 2)) & ~3;
    out[2] = (int32_t(std::floor(eye.z * invBrickSize)) - int32_t(VOXEL_GRID_Z / 2)) & ~3;
}

inline void computeIdealHorizonOrigin(glm::dvec3 eye, double invCellSize, int32_t out[2]) noexcept {
    out[0] = int32_t(std::floor(eye.x * invCellSize)) - int32_t(VOXEL_HORIZON_SIZE / 2);
    out[1] = int32_t(std::floor(eye.z * invCellSize)) - int32_t(VOXEL_HORIZON_SIZE / 2);
}

inline void updateVoxelRelativeOrigins(VoxelUniforms &u, glm::dvec3 origin64) noexcept {
    for (uint32_t l = 0; l < VOXEL_LEVELS; ++l) {
        auto &lv = u.levels[l];
        const double bs = double(lv.brickSize);
        lv.originRel[0] = float(double(lv.originBrick[0]) * bs - origin64.x);
        lv.originRel[1] = float(double(lv.originBrick[1]) * bs - origin64.y);
        lv.originRel[2] = float(double(lv.originBrick[2]) * bs - origin64.z);
    }
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        auto &rg = u.horizonRings[r];
        const double cs = double(rg.cellSize);
        rg.originRelXZ[0] = float(double(rg.originCell[0]) * cs - origin64.x);
        rg.originRelXZ[1] = float(double(rg.originCell[1]) * cs - origin64.z);
    }
    auto wrap256 = [](double v) -> float {
        return float(v - std::floor(v * (1.0 / 256.0)) * 256.0);
    };
    u.originMod[0] = wrap256(origin64.x);
    u.originMod[1] = wrap256(origin64.y);
    u.originMod[2] = wrap256(origin64.z);
    u.originY = float(origin64.y);
}

inline uint32_t sampleHorizonCell(const TerrainParams &tp, uint32_t r, float cellSize,
                                  int32_t wcx, int32_t wcz, float &outHeight,
                                  const CustomGeneratorState *custom = nullptr) noexcept {
    float wx = float(wcx) * cellSize;
    float wz = float(wcz) * cellSize;
    float h = 0.0f;
    float wLevel = tp.waterLevel;
    uint16_t mat = 0;
    uint16_t wMat = 20;
    if (r <= 1u) {
        ColumnInfo col = sampleColumn(tp, wx, wz, custom);
        h = col.height;
        wLevel = col.waterLevel;
        mat = col.surfaceMat;
        wMat = col.waterMat;
    } else {
        float q = 0.25f * cellSize;
        ColumnInfo c0 = sampleColumn(tp, wx - q, wz - q, custom);
        ColumnInfo c1 = sampleColumn(tp, wx + q, wz - q, custom);
        ColumnInfo c2 = sampleColumn(tp, wx - q, wz + q, custom);
        ColumnInfo c3 = sampleColumn(tp, wx + q, wz + q, custom);
        float hAvg = 0.25f * (c0.height + c1.height + c2.height + c3.height);
        float hMax = std::max({c0.height, c1.height, c2.height, c3.height});
        h = 0.70f * hAvg + 0.30f * hMax;
        const ColumnInfo *best = &c0;
        if (c1.height > best->height) best = &c1;
        if (c2.height > best->height) best = &c2;
        if (c3.height > best->height) best = &c3;
        mat = best->surfaceMat;
        wLevel = best->waterLevel;
        wMat = best->waterMat;
    }
    bool isWater = (h < wLevel);
    if (isWater) {
        h = wLevel;
        mat = wMat;
    }
    outHeight = h;
    return packHorizonTexel(h, mat, isWater);
}

void rebuildHorizonRingMips(VoxelWorldData &data, uint32_t r) {
    static constexpr uint32_t mipOffsets[VOXEL_HORIZON_MIPS] = {0, 16384, 20480, 21504, 21760, 21824};
    const auto &ring = data.uniforms.horizonRings[r];
    const uint32_t baseOff = ring.baseOffset;
    const uint32_t mipBase = ring.mipOffset;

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
    for (uint32_t m = 1; m < VOXEL_HORIZON_MIPS; ++m) {
        uint32_t dim = 128u >> m;
        uint32_t prevDim = dim << 1;
        uint32_t prevOff = mipBase + mipOffsets[m - 1];
        uint32_t curOff = mipBase + mipOffsets[m];
        for (uint32_t mz = 0; mz < dim; ++mz) {
            for (uint32_t mx = 0; mx < dim; ++mx) {
                uint32_t px = mx << 1;
                uint32_t pz = mz << 1;
                float h00 = data.horizonMips[prevOff + pz * prevDim + px];
                float h10 = data.horizonMips[prevOff + pz * prevDim + px + 1];
                float h01 = data.horizonMips[prevOff + (pz + 1) * prevDim + px];
                float h11 = data.horizonMips[prevOff + (pz + 1) * prevDim + px + 1];
                data.horizonMips[curOff + mz * dim + mx] = std::max({h00, h10, h01, h11});
            }
        }
    }
}

void generateHorizonRingsAt(const TerrainParams &tp, VoxelWorldData &data, bool customCenter, vec3 center) {
    using Clock = std::chrono::steady_clock;
    auto t0 = Clock::now();

    data.horizonBase.assign(VOXEL_HORIZON_RINGS * VOXEL_HORIZON_TEXELS, 0u);
    data.horizonMips.assign(VOXEL_HORIZON_RINGS * VOXEL_HORIZON_MIP_CELLS, -1024.0f);

    constexpr int32_t halfN = int32_t(VOXEL_HORIZON_SIZE / 2); // 128
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        auto &ring = data.uniforms.horizonRings[r];
        ring.cellSize = 8.0f * float(1u << r); // 8, 16, 32, 64, 128, 256 m
        ring.invCellSize = 1.0f / ring.cellSize;
        if (customCenter) {
            computeIdealHorizonOrigin(center, ring.invCellSize, ring.originCell);
        } else {
            ring.originCell[0] = -halfN;
            ring.originCell[1] = -halfN;
        }
        ring.halfExtent = float(halfN - 1) * ring.cellSize; // 1016 .. 32512 m
        ring.baseOffset = r * VOXEL_HORIZON_TEXELS;
        ring.mipOffset = r * VOXEL_HORIZON_MIP_CELLS;
        ring.pad = 0;
    }

    const uint32_t numThreads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    std::vector<float> threadMaxH(numThreads, tp.waterLevel);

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
                uint32_t baseOff = ring.baseOffset;
                for (uint32_t ix = 0; ix < VOXEL_HORIZON_SIZE; ++ix) {
                    int32_t wcx = ring.originCell[0] + int32_t(ix);
                    float h = 0.0f;
                    uint32_t word = sampleHorizonCell(tp, r, ring.cellSize, wcx, wcz, h);
                    localMax = std::max(localMax, h);
                    data.horizonBase[baseOff + horizonToroidalIndex(wcx, wcz)] = word;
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

    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r)
        rebuildHorizonRingMips(data, r);

    data.uniforms.horizonMaxDist = data.uniforms.horizonRings[VOXEL_HORIZON_RINGS - 1].halfExtent;
    data.uniforms.horizonMaxHeight = globalMax + 4.0f;
    data.uniforms.horizonWaterLevel = tp.waterLevel;
    data.uniforms.horizonEnabled = 1u;
    data.stats.horizonVramBytes =
        data.horizonBase.size() * sizeof(uint32_t) + data.horizonMips.size() * sizeof(float);
    data.stats.horizonGenMs = std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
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


void initDeviceBufferWithCapacity(Context &ctx, Buffer &dst, VkBufferUsageFlags usage,
                                  const void *data, VkDeviceSize initBytes, VkDeviceSize capBytes) {
    if (capBytes < 16)
        capBytes = 16;
    if (initBytes > capBytes)
        initBytes = capBytes;
    dst.init(ctx, capBytes, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false);
    if (initBytes == 0)
        return;

    Buffer staging;
    staging.init(ctx, initBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    if (data)
        std::memcpy(staging.mapped, data, initBytes);
    else
        std::memset(staging.mapped, 0, initBytes);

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
    VkBufferCopy region{0, 0, initBytes};
    vkCmdCopyBuffer(cmd, staging.buffer, dst.buffer, 1, &region);
    VK(vkEndCommandBuffer(cmd));

    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    Handle<VkFence, vkDestroyFence> fence;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK(vkCreateFence(ctx.device, &fci, nullptr, fence.put(ctx.device)));
    VK(vkQueueSubmit(ctx.queue, 1, &si, fence));
    VK(vkWaitForFences(ctx.device, 1, &fence.h, VK_TRUE, UINT64_MAX));
}

struct SlabDirWrite {
    uint32_t dirIdx;
    int32_t wbx, wby, wbz;
    uint32_t entry;
};

struct SlabOut {
    std::vector<VoxelBrick> bricks;
    std::vector<uint32_t> matData;
    std::vector<SlabDirWrite> writes;
    VoxelStats stats{};
};

void generateSlabRange(const TerrainParams &tp, uint32_t lvl, float bs, float vs, uint32_t dirOffset,
                       const int32_t oldOrigin[3], const int32_t newOrigin[3],
                       uint32_t zStart, uint32_t zEnd, bool fullLevel, SlabOut &out,
                       const CustomGeneratorState *custom = nullptr) {
    uint8_t occ[512];
    uint16_t mats[512];
    ColumnInfo cols[64];
    const bool hasCustom = custom && custom->active && custom->gen.eval_column;
    const bool hasCustom3D = hasCustom && custom->gen.eval_voxel != nullptr;

    for (uint32_t bz = zStart; bz < zEnd; ++bz) {
        int32_t wbz = newOrigin[2] + int32_t(bz);
        bool zNew = fullLevel || (wbz < oldOrigin[2] || wbz >= oldOrigin[2] + int32_t(VOXEL_GRID_Z));
        for (uint32_t bx = 0; bx < VOXEL_GRID_X; ++bx) {
            int32_t wbx = newOrigin[0] + int32_t(bx);
            bool xzNew = zNew || (wbx < oldOrigin[0] || wbx >= oldOrigin[0] + int32_t(VOXEL_GRID_X));
            if (!xzNew && newOrigin[1] == oldOrigin[1])
                continue;

            float minH = 1e9f, maxH = -1e9f;
            float maxWater = -1e6f;
            for (uint32_t lz = 0; lz < 8; ++lz) {
                float wz = float(wbz) * bs + (float(lz) + 0.5f) * vs;
                for (uint32_t lx = 0; lx < 8; ++lx) {
                    float wx = float(wbx) * bs + (float(lx) + 0.5f) * vs;
                    auto c = sampleColumn(tp, wx, wz, custom);
                    cols[lz * 8 + lx] = c;
                    minH = std::min(minH, c.height);
                    maxH = std::max(maxH, c.height);
                    if (c.waterLevel > -1e5f)
                        maxWater = std::max(maxWater, c.waterLevel);
                }
            }
            float minSurfaceY = minH - (hasCustom3D ? (lvl <= 2 ? 18.0f : 4.0f) : (lvl <= 2 ? 9.0f : 1.0f));
            float maxSurfaceY = maxH + (lvl <= 2 ? 14.0f : 2.0f);
            if (maxWater > -1e5f) {
                minSurfaceY = std::min(minSurfaceY, maxWater - 1.0f);
                maxSurfaceY = std::max(maxSurfaceY, maxWater + 1.0f);
            }
            if (!hasCustom && lvl <= 2) {
                float adx = float(wbx) * bs - tp.archCx;
                float adz = float(wbz) * bs - tp.archCz;
                if (adx * adx + adz * adz < (tp.archRadius + tp.archThick + bs + 4.0f) *
                                                (tp.archRadius + tp.archThick + bs + 4.0f)) {
                    maxSurfaceY = std::max(maxSurfaceY, maxH + tp.archRadius + tp.archThick + 4.0f);
                }
            }

            for (uint32_t by = 0; by < VOXEL_GRID_Y; ++by) {
                int32_t wby = newOrigin[1] + int32_t(by);
                if (!xzNew && wby >= oldOrigin[1] && wby < oldOrigin[1] + int32_t(VOXEL_GRID_Y))
                    continue;
                float y0 = float(wby) * bs;
                float y1 = y0 + bs;
                if (y0 > maxSurfaceY)
                    continue;
                if (y1 < minSurfaceY) {
                    uint16_t rock = cols[36].rockMat;
                    uint32_t dIdx = dirOffset + toroidalDirIndex(wbx, wby, wbz);
                    out.writes.push_back({dIdx, wbx, wby, wbz, VOXEL_SOLID_BIT | uint32_t(rock)});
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
                            if (evalVoxel(tp, cols[lz * 8 + lx], wx, wy, wz, lvl, mat, vs, custom)) {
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
                        uint32_t dIdx = dirOffset + toroidalDirIndex(wbx, wby, wbz);
                        out.writes.push_back({dIdx, wbx, wby, wbz, entry});
                    }
                }
            }
        }
    }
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

static VoxelWorldData generateProceduralVoxelWorldImpl(uint64_t seed, bool customCenter, vec3 center) {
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
        if (customCenter) {
            computeIdealOriginBrick(center, info.invBrickSize, info.originBrick);
        } else {
            info.originBrick[0] = -int32_t(VOXEL_GRID_X / 2);
            info.originBrick[1] = -int32_t(VOXEL_GRID_Y / 4);
            info.originBrick[2] = -int32_t(VOXEL_GRID_Z / 2);
        }
    }

    const uint32_t numThreads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
    for (uint32_t lvl = 0; lvl < VOXEL_LEVELS; ++lvl) {
        const auto &info = data.uniforms.levels[lvl];
        std::vector<SlabOut> outs(numThreads);
        std::vector<std::thread> workers;
        workers.reserve(numThreads);

        for (uint32_t tid = 0; tid < numThreads; ++tid) {
            workers.emplace_back([&, tid]() {
                uint32_t zStart = (VOXEL_GRID_Z * tid) / numThreads;
                uint32_t zEnd = (VOXEL_GRID_Z * (tid + 1)) / numThreads;
                generateSlabRange(tp, lvl, info.brickSize, info.voxelSize, info.dirOffset,
                                  info.originBrick, info.originBrick, zStart, zEnd, true, outs[tid]);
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
    generateHorizonRingsAt(tp, data, customCenter, center);
    updateVoxelRelativeOrigins(data.uniforms, glm::dvec3(0.0));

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

VoxelWorldData generateProceduralVoxelWorld(uint64_t seed) {
    return generateProceduralVoxelWorldImpl(seed, false, vec3(0.0f));
}

VoxelWorldData generateProceduralVoxelWorldAt(uint64_t seed, vec3 center) {
    return generateProceduralVoxelWorldImpl(seed, true, center);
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
    updateVoxelRelativeOrigins(data.uniforms, glm::dvec3(0.0));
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
                glm::ivec3 wbBound(step.x > 0 ? ((wbx | 3) + 1) : (wbx & ~3),
                                   step.y > 0 ? ((wby | 3) + 1) : (wby & ~3),
                                   step.z > 0 ? ((wbz | 3) + 1) : (wbz & ~3));
                glm::ivec3 bound = glm::clamp(wbBound - glm::ivec3(lv.originBrick[0], lv.originBrick[1], lv.originBrick[2]),
                                              glm::ivec3(0),
                                              glm::ivec3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z));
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

struct VoxelStreamState {
    static constexpr uint32_t MACRO_CELLS = VOXEL_MACRO_X * VOXEL_MACRO_Y * VOXEL_MACRO_Z;
    static constexpr VkDeviceSize INITIAL_STAGING_BYTES = 4u * 1024u * 1024u;

    TerrainParams tp{};
    bool enabled = false;

    // Fixed-capacity pool allocators with VERA_IN_FLIGHT-safe retire rings
    uint32_t brickCapacity = 0;
    uint32_t brickWatermark = 0;
    uint32_t activeBricks = 0;
    uint32_t matCapacity = 0;
    uint32_t matWatermark = 0;
    std::vector<uint32_t> freeBricks;
    std::vector<uint32_t> freeMat34;
    std::vector<uint32_t> freeMat128;
    std::vector<uint32_t> retiredBricks[VERA_IN_FLIGHT];
    std::vector<uint32_t> retiredMat34[VERA_IN_FLIGHT];
    std::vector<uint32_t> retiredMat128[VERA_IN_FLIGHT];
    uint32_t poolOverflows = 0;

    // Exact per-macro-cell occupancy counts for O(1) incremental macroOcc updates
    uint8_t macroCount[VOXEL_LEVELS][MACRO_CELLS]{};

    // Per-slot host-visible staging ring
    std::unique_ptr<Buffer> stagingBuf[VERA_IN_FLIGHT];

    // Counters
    uint64_t slabsCompleted = 0;
    uint64_t horizonStripsCompleted = 0;
    uint64_t teleports = 0;
    uint64_t stagedBytesTotal = 0;

    // Background worker thread pool
    struct PendingJob {
        bool isHorizon = false;
        uint64_t gen = 0;
        uint32_t index = 0; // lvl or ring
        int32_t oldOrigin[3]{};
        int32_t newOrigin[3]{};
        float size = 1.0f;
        float voxelSize = 0.125f;
        uint32_t dirOffset = 0;
    };
    struct CompletedSlab {
        uint64_t gen = 0;
        uint32_t lvl = 0;
        int32_t oldOrigin[3]{};
        int32_t newOrigin[3]{};
        SlabOut out;
    };
    struct CompletedHorizon {
        uint64_t gen = 0;
        uint32_t ring = 0;
        int32_t oldOrigin[2]{};
        int32_t newOrigin[2]{};
        std::vector<std::pair<uint32_t, uint32_t>> writes;
        float maxH = -1024.0f;
    };

    CustomGeneratorState customGen{};
    bool forceRebuild = false;

    std::vector<std::thread> workers;
    std::mutex mtx;
    std::condition_variable cvWork;
    std::condition_variable cvIdle;
    bool stop = false;
    uint32_t activeWorkers = 0;
    uint64_t generation = 1;
    std::deque<PendingJob> jobQueue;
    std::deque<CompletedSlab> completedSlabs;
    std::deque<CompletedHorizon> completedHorizons;
    bool levelPending[VOXEL_LEVELS]{};
    bool ringPending[VOXEL_HORIZON_RINGS]{};

    struct FrameStager {
        uint8_t *dst = nullptr;
        VkDeviceSize capacity = 0;
        VkDeviceSize used = 0;
        std::vector<VkBufferCopy> dirCopies;
        std::vector<VkBufferCopy> brickCopies;
        std::vector<VkBufferCopy> matCopies;
        std::vector<VkBufferCopy> hBaseCopies;
        std::vector<VkBufferCopy> hMipCopies;

        void stage(const void *src, VkDeviceSize bytes, VkDeviceSize dstOffset, std::vector<VkBufferCopy> &list) {
            if (bytes == 0)
                return;
            used = (used + 3u) & ~VkDeviceSize(3u);
            if (used + bytes > capacity)
                return;
            VkDeviceSize srcOff = used;
            std::memcpy(dst + srcOff, src, size_t(bytes));
            used += bytes;
            if (!list.empty()) {
                auto &prev = list.back();
                if (prev.srcOffset + prev.size == srcOff && prev.dstOffset + prev.size == dstOffset) {
                    prev.size += bytes;
                    return;
                }
            }
            list.push_back({srcOff, dstOffset, bytes});
        }
    };

    ~VoxelStreamState() { stopWorkers(); }

    void startWorkers() {
        uint32_t n = std::max(1u, std::min(4u, std::thread::hardware_concurrency() / 2u));
        workers.reserve(n);
        for (uint32_t i = 0; i < n; ++i) {
            workers.emplace_back([this]() { workerLoop(); });
        }
    }

    void stopWorkers() {
        if (workers.empty())
            return;
        {
            std::lock_guard<std::mutex> lk(mtx);
            stop = true;
            jobQueue.clear();
        }
        cvWork.notify_all();
        for (auto &t : workers) {
            if (t.joinable())
                t.join();
        }
        workers.clear();
    }

    void cancelAndDrainWorkers() {
        std::unique_lock<std::mutex> lk(mtx);
        ++generation;
        jobQueue.clear();
        cvIdle.wait(lk, [this]() { return activeWorkers == 0; });
        completedSlabs.clear();
        completedHorizons.clear();
        for (bool &p : levelPending) p = false;
        for (bool &p : ringPending) p = false;
    }

    void workerLoop() {
        for (;;) {
            PendingJob job{};
            {
                std::unique_lock<std::mutex> lk(mtx);
                cvWork.wait(lk, [this]() { return stop || !jobQueue.empty(); });
                if (stop)
                    return;
                job = jobQueue.front();
                jobQueue.pop_front();
                ++activeWorkers;
            }

            if (!job.isHorizon) {
                CompletedSlab res{};
                res.gen = job.gen;
                res.lvl = job.index;
                std::memcpy(res.oldOrigin, job.oldOrigin, sizeof(res.oldOrigin));
                std::memcpy(res.newOrigin, job.newOrigin, sizeof(res.newOrigin));
                generateSlabRange(tp, job.index, job.size, job.voxelSize, job.dirOffset,
                                  job.oldOrigin, job.newOrigin, 0, VOXEL_GRID_Z, false, res.out,
                                  customGen.active ? &customGen : nullptr);
                std::lock_guard<std::mutex> lk(mtx);
                if (res.gen == generation)
                    completedSlabs.push_back(std::move(res));
                if (--activeWorkers == 0 && jobQueue.empty())
                    cvIdle.notify_all();
            } else {
                CompletedHorizon res{};
                res.gen = job.gen;
                res.ring = job.index;
                res.oldOrigin[0] = job.oldOrigin[0];
                res.oldOrigin[1] = job.oldOrigin[1];
                res.newOrigin[0] = job.newOrigin[0];
                res.newOrigin[1] = job.newOrigin[1];
                res.maxH = tp.waterLevel;
                for (uint32_t iz = 0; iz < VOXEL_HORIZON_SIZE; ++iz) {
                    int32_t wcz = res.newOrigin[1] + int32_t(iz);
                    bool zNew = (wcz < res.oldOrigin[1] || wcz >= res.oldOrigin[1] + int32_t(VOXEL_HORIZON_SIZE));
                    for (uint32_t ix = 0; ix < VOXEL_HORIZON_SIZE; ++ix) {
                        int32_t wcx = res.newOrigin[0] + int32_t(ix);
                        if (!zNew && wcx >= res.oldOrigin[0] && wcx < res.oldOrigin[0] + int32_t(VOXEL_HORIZON_SIZE))
                            continue;
                        float h = 0.0f;
                        uint32_t word = sampleHorizonCell(tp, res.ring, job.size, wcx, wcz, h,
                                                          customGen.active ? &customGen : nullptr);
                        res.maxH = std::max(res.maxH, h);
                        res.writes.push_back({horizonToroidalIndex(wcx, wcz), word});
                    }
                }
                std::lock_guard<std::mutex> lk(mtx);
                if (res.gen == generation)
                    completedHorizons.push_back(std::move(res));
                if (--activeWorkers == 0 && jobQueue.empty())
                    cvIdle.notify_all();
            }
        }
    }

    void reclaimSlot(uint32_t slot) {
        if (!retiredBricks[slot].empty()) {
            freeBricks.insert(freeBricks.end(), retiredBricks[slot].begin(), retiredBricks[slot].end());
            retiredBricks[slot].clear();
        }
        if (!retiredMat34[slot].empty()) {
            freeMat34.insert(freeMat34.end(), retiredMat34[slot].begin(), retiredMat34[slot].end());
            retiredMat34[slot].clear();
        }
        if (!retiredMat128[slot].empty()) {
            freeMat128.insert(freeMat128.end(), retiredMat128[slot].begin(), retiredMat128[slot].end());
            retiredMat128[slot].clear();
        }
    }

    uint32_t allocBrick() {
        if (!freeBricks.empty()) {
            uint32_t idx = freeBricks.back();
            freeBricks.pop_back();
            return idx;
        }
        if (brickWatermark < brickCapacity)
            return brickWatermark++;
        return UINT32_MAX;
    }

    uint32_t allocMat(uint32_t words) {
        if (words == 34u && !freeMat34.empty()) {
            uint32_t off = freeMat34.back();
            freeMat34.pop_back();
            return off;
        }
        if (words == 128u && !freeMat128.empty()) {
            uint32_t off = freeMat128.back();
            freeMat128.pop_back();
            return off;
        }
        if (matWatermark + words <= matCapacity) {
            uint32_t off = matWatermark;
            matWatermark += words;
            return off;
        }
        return UINT32_MAX;
    }

    void setDirEntry(VoxelWorldData &cpu, uint32_t lvl, int32_t wx, int32_t wy, int32_t wz,
                     uint32_t newEntry, uint32_t slot) {
        uint32_t dIdx = cpu.uniforms.levels[lvl].dirOffset + toroidalDirIndex(wx, wy, wz);
        uint32_t oldEntry = cpu.directory[dIdx];
        if (oldEntry == newEntry)
            return;

        if (oldEntry != 0u && (oldEntry & VOXEL_SOLID_BIT) == 0u) {
            uint32_t bIdx = oldEntry - 1u;
            const auto &b = cpu.bricks[bIdx];
            uint32_t mode = (b.flags >> 8) & 3u;
            if (mode == 1u)
                retiredMat34[slot].push_back(b.matOffset);
            else if (mode == 2u)
                retiredMat128[slot].push_back(b.matOffset);
            retiredBricks[slot].push_back(bIdx);
            if (activeBricks > 0)
                --activeBricks;
        }

        cpu.directory[dIdx] = newEntry;

        uint32_t midx = toroidalMacroIndex(wx, wy, wz);
        uint32_t *macro = cpu.uniforms.macroOcc + lvl * VOXEL_MACRO_WORDS;
        if (oldEntry == 0u && newEntry != 0u) {
            if (++macroCount[lvl][midx] == 1u)
                macro[midx >> 5] |= 1u << (midx & 31u);
        } else if (oldEntry != 0u && newEntry == 0u) {
            if (macroCount[lvl][midx] > 0 && --macroCount[lvl][midx] == 0u)
                macro[midx >> 5] &= ~(1u << (midx & 31u));
        }
    }

    void evictSlab(VoxelWorldData &cpu, uint32_t lvl, const int32_t oldOrigin[3],
                   const int32_t newOrigin[3], uint32_t slot, bool evictAll = false) {
        for (uint32_t by = 0; by < VOXEL_GRID_Y; ++by) {
            int32_t wy = oldOrigin[1] + int32_t(by);
            bool yKeep = !evictAll && (wy >= newOrigin[1] && wy < newOrigin[1] + int32_t(VOXEL_GRID_Y));
            for (uint32_t bz = 0; bz < VOXEL_GRID_Z; ++bz) {
                int32_t wz = oldOrigin[2] + int32_t(bz);
                bool yzKeep = yKeep && (wz >= newOrigin[2] && wz < newOrigin[2] + int32_t(VOXEL_GRID_Z));
                for (uint32_t bx = 0; bx < VOXEL_GRID_X; ++bx) {
                    int32_t wx = oldOrigin[0] + int32_t(bx);
                    if (yzKeep && wx >= newOrigin[0] && wx < newOrigin[0] + int32_t(VOXEL_GRID_X))
                        continue;
                    setDirEntry(cpu, lvl, wx, wy, wz, 0u, slot);
                }
            }
        }
    }

    void installSlab(VoxelWorldData &cpu, uint32_t lvl, const int32_t oldOrigin[3],
                     const int32_t newOrigin[3], const SlabOut &slab, uint32_t slot, FrameStager &stager,
                     bool evictAll = false) {
        evictSlab(cpu, lvl, oldOrigin, newOrigin, slot, evictAll);

        for (const auto &w : slab.writes) {
            uint32_t entry = w.entry;
            if (entry != 0u && (entry & VOXEL_SOLID_BIT) == 0u) {
                VoxelBrick b = slab.bricks[entry - 1u];
                uint32_t mode = (b.flags >> 8) & 3u;
                if (mode == 1u || mode == 2u) {
                    uint32_t words = (mode == 1u) ? 34u : 128u;
                    uint32_t dstMat = allocMat(words);
                    if (dstMat != UINT32_MAX) {
                        std::memcpy(&cpu.matData[dstMat], &slab.matData[b.matOffset], words * sizeof(uint32_t));
                        stager.stage(&cpu.matData[dstMat], words * sizeof(uint32_t),
                                     VkDeviceSize(dstMat) * sizeof(uint32_t), stager.matCopies);
                        b.matOffset = dstMat;
                    } else {
                        ++poolOverflows;
                        uint16_t fallbackMat = (mode == 1u) ? uint16_t(slab.matData[b.matOffset] & 0x7fffu)
                                                            : uint16_t(slab.matData[b.matOffset] & 0xffu);
                        b.flags = (b.flags & 0xffu) | (0u << 8) | (uint32_t(fallbackMat) << 16);
                        b.matOffset = 0u;
                    }
                }
                uint32_t dstBrick = allocBrick();
                if (dstBrick != UINT32_MAX) {
                    cpu.bricks[dstBrick] = b;
                    stager.stage(&cpu.bricks[dstBrick], sizeof(VoxelBrick),
                                 VkDeviceSize(dstBrick) * sizeof(VoxelBrick), stager.brickCopies);
                    entry = dstBrick + 1u;
                    ++activeBricks;
                } else {
                    ++poolOverflows;
                    uint16_t fallbackMat = uint16_t((b.flags >> 16) & 0x7fffu);
                    entry = VOXEL_SOLID_BIT | uint32_t(fallbackMat);
                }
            }
            setDirEntry(cpu, lvl, w.wbx, w.wby, w.wbz, entry, slot);
        }

        auto &lv = cpu.uniforms.levels[lvl];
        lv.originBrick[0] = newOrigin[0];
        lv.originBrick[1] = newOrigin[1];
        lv.originBrick[2] = newOrigin[2];

        stager.stage(&cpu.directory[lv.dirOffset], VkDeviceSize(VOXEL_LEVEL_CELLS) * sizeof(uint32_t),
                     VkDeviceSize(lv.dirOffset) * sizeof(uint32_t), stager.dirCopies);
        ++slabsCompleted;
    }

    void installHorizon(VoxelWorldData &cpu, uint32_t r, const int32_t newOrigin[2],
                        const std::vector<std::pair<uint32_t, uint32_t>> &writes, float maxH,
                        FrameStager &stager) {
        auto &ring = cpu.uniforms.horizonRings[r];
        for (const auto &kv : writes)
            cpu.horizonBase[ring.baseOffset + kv.first] = kv.second;
        ring.originCell[0] = newOrigin[0];
        ring.originCell[1] = newOrigin[1];
        cpu.uniforms.horizonMaxHeight = std::max(cpu.uniforms.horizonMaxHeight, maxH + 4.0f);
        rebuildHorizonRingMips(cpu, r);

        stager.stage(&cpu.horizonBase[ring.baseOffset], VkDeviceSize(VOXEL_HORIZON_TEXELS) * sizeof(uint32_t),
                     VkDeviceSize(ring.baseOffset) * sizeof(uint32_t), stager.hBaseCopies);
        stager.stage(&cpu.horizonMips[ring.mipOffset], VkDeviceSize(VOXEL_HORIZON_MIP_CELLS) * sizeof(float),
                     VkDeviceSize(ring.mipOffset) * sizeof(float), stager.hMipCopies);
        ++horizonStripsCompleted;
    }
};

VoxelWorldGPU::VoxelWorldGPU() = default;
VoxelWorldGPU::~VoxelWorldGPU() = default;

void VoxelWorldGPU::init(Context &ctx, VoxelWorldData &&data) {
    cpu = std::move(data);
    stream = std::make_unique<VoxelStreamState>();
    const bool enableStream = (cpu.horizonBase.size() >= VOXEL_HORIZON_RINGS * VOXEL_HORIZON_TEXELS);
    stream->enabled = enableStream;

    uploadDeviceBuffer(ctx, directoryBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                       cpu.directory.data(), cpu.directory.size() * sizeof(uint32_t));

    if (cpu.bricks.empty())
        cpu.bricks.push_back(VoxelBrick{});
    if (cpu.matData.empty())
        cpu.matData.push_back(0u);

    if (enableStream) {
        stream->tp = makeTerrainParams(cpu.stats.seed);
        stream->brickWatermark = uint32_t(cpu.bricks.size());
        stream->activeBricks = stream->brickWatermark;
        stream->brickCapacity = std::max<uint32_t>((stream->brickWatermark * 5u) / 2u, 200000u);
        stream->matWatermark = uint32_t(cpu.matData.size());
        stream->matCapacity = std::max<uint32_t>((stream->matWatermark * 5u) / 2u, 6500000u);

        cpu.bricks.resize(stream->brickCapacity);
        cpu.matData.resize(stream->matCapacity);

        initDeviceBufferWithCapacity(ctx, brickBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                     cpu.bricks.data(), VkDeviceSize(stream->brickWatermark) * sizeof(VoxelBrick),
                                     VkDeviceSize(stream->brickCapacity) * sizeof(VoxelBrick));
        initDeviceBufferWithCapacity(ctx, matDataBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                     cpu.matData.data(), VkDeviceSize(stream->matWatermark) * sizeof(uint32_t),
                                     VkDeviceSize(stream->matCapacity) * sizeof(uint32_t));

        // Populate exact macro-cell occupancy counts from initial directory
        std::memset(stream->macroCount, 0, sizeof(stream->macroCount));
        for (uint32_t lvl = 0; lvl < cpu.uniforms.numLevels; ++lvl) {
            const auto &lv = cpu.uniforms.levels[lvl];
            for (int32_t by = 0; by < int32_t(VOXEL_GRID_Y); ++by) {
                for (int32_t bz = 0; bz < int32_t(VOXEL_GRID_Z); ++bz) {
                    for (int32_t bx = 0; bx < int32_t(VOXEL_GRID_X); ++bx) {
                        int32_t wx = lv.originBrick[0] + bx;
                        int32_t wy = lv.originBrick[1] + by;
                        int32_t wz = lv.originBrick[2] + bz;
                        if (cpu.directory[lv.dirOffset + toroidalDirIndex(wx, wy, wz)] != 0u) {
                            uint32_t midx = toroidalMacroIndex(wx, wy, wz);
                            ++stream->macroCount[lvl][midx];
                        }
                    }
                }
            }
        }

        for (auto &staging : stream->stagingBuf) {
            staging = std::make_unique<Buffer>();
            staging->init(ctx, VoxelStreamState::INITIAL_STAGING_BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        }
        stream->startWorkers();
    } else {
        uploadDeviceBuffer(ctx, brickBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                           cpu.bricks.data(), cpu.bricks.size() * sizeof(VoxelBrick));
        uploadDeviceBuffer(ctx, matDataBuf, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                           cpu.matData.data(), cpu.matData.size() * sizeof(uint32_t));
    }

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
    const VkDeviceSize palStageBytes =
        VkDeviceSize(cpu.palette.size() * sizeof(VoxelMaterial) + cpu.openpbr.size() * sizeof(assets::Material));
    for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i) {
        uniformBuf[i].init(ctx, sizeof(VoxelUniforms), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, &cpu.uniforms);
        paletteStagingBuf[i].init(ctx, palStageBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, true);
    }
    paletteDirty = false;

    vramBytes = directoryBuf.size + brickBuf.size + matDataBuf.size + paletteBuf.size + openpbrBuf.size +
                horizonBaseBuf.size + horizonMipBuf.size + sizeof(VoxelUniforms) * VERA_IN_FLIGHT;
    cpu.stats.vramBytes = vramBytes;
}

bool VoxelWorldGPU::updateStreaming(Context &ctx, VkCommandBuffer cmd, uint32_t slot, glm::dvec3 eye, bool cameraCut) {
    if (!stream || !stream->enabled)
        return false;

    auto &st = *stream;
    // 1. Frame slot is guaranteed GPU-idle here: reclaim retired brick & matData slots from VERA_IN_FLIGHT frames ago
    st.reclaimSlot(slot);

    // 2. Check if this is a large teleport / camera_cut that warrants synchronous recentering
    constexpr int32_t LEVEL_HYST = 4;
    constexpr int32_t HORIZON_HYST = 2;
    constexpr int32_t TELEPORT_BRICKS = 16;
    constexpr int32_t TELEPORT_CELLS = 16;

    const bool forceRebuild = st.forceRebuild;
    st.forceRebuild = false;

    int32_t idealBrick[VOXEL_LEVELS][3]{};
    int32_t idealHorizon[VOXEL_HORIZON_RINGS][2]{};
    bool isTeleport = forceRebuild;
    for (uint32_t lvl = 0; lvl < cpu.uniforms.numLevels; ++lvl) {
        const auto &lv = cpu.uniforms.levels[lvl];
        computeIdealOriginBrick(eye, lv.invBrickSize, idealBrick[lvl]);
        if (cameraCut) {
            for (int a = 0; a < 3; ++a) {
                if (std::abs(idealBrick[lvl][a] - lv.originBrick[a]) >= TELEPORT_BRICKS)
                    isTeleport = true;
            }
        }
    }
    for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
        const auto &rg = cpu.uniforms.horizonRings[r];
        computeIdealHorizonOrigin(eye, rg.invCellSize, idealHorizon[r]);
        if (cameraCut) {
            for (int a = 0; a < 2; ++a) {
                if (std::abs(idealHorizon[r][a] - rg.originCell[a]) >= TELEPORT_CELLS)
                    isTeleport = true;
            }
        }
    }

    VoxelStreamState::FrameStager stager{};
    auto &staging = st.stagingBuf[slot];
    stager.dst = static_cast<uint8_t *>(staging->mapped);
    stager.capacity = staging->size;

    if (isTeleport) {
        st.cancelAndDrainWorkers();
        ++st.teleports;

        const uint32_t numThreads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
        struct SyncLevelWork {
            bool active = false;
            int32_t oldOrigin[3]{};
            int32_t newOrigin[3]{};
            SlabOut combined;
        };
        SyncLevelWork lvlWork[VOXEL_LEVELS]{};
        VkDeviceSize neededBytes = 0;

        const CustomGeneratorState *customPtr = st.customGen.active ? &st.customGen : nullptr;
        for (uint32_t lvl = 0; lvl < cpu.uniforms.numLevels; ++lvl) {
            const auto &lv = cpu.uniforms.levels[lvl];
            bool shift = forceRebuild;
            for (int a = 0; a < 3; ++a) {
                if (std::abs(idealBrick[lvl][a] - lv.originBrick[a]) >= LEVEL_HYST)
                    shift = true;
            }
            if (!shift)
                continue;
            lvlWork[lvl].active = true;
            std::memcpy(lvlWork[lvl].oldOrigin, lv.originBrick, sizeof(lv.originBrick));
            std::memcpy(lvlWork[lvl].newOrigin, idealBrick[lvl], sizeof(idealBrick[lvl]));

            bool fullLevel = forceRebuild;
            for (int a = 0; a < 3; ++a) {
                int32_t dim = (a == 1) ? int32_t(VOXEL_GRID_Y) : int32_t(VOXEL_GRID_X);
                if (std::abs(lvlWork[lvl].newOrigin[a] - lvlWork[lvl].oldOrigin[a]) >= dim)
                    fullLevel = true;
            }

            std::vector<SlabOut> outs(numThreads);
            std::vector<std::thread> ths;
            ths.reserve(numThreads);
            for (uint32_t tid = 0; tid < numThreads; ++tid) {
                ths.emplace_back([&, tid]() {
                    uint32_t z0 = (VOXEL_GRID_Z * tid) / numThreads;
                    uint32_t z1 = (VOXEL_GRID_Z * (tid + 1)) / numThreads;
                    generateSlabRange(st.tp, lvl, lv.brickSize, lv.voxelSize, lv.dirOffset,
                                      lvlWork[lvl].oldOrigin, lvlWork[lvl].newOrigin, z0, z1, fullLevel, outs[tid],
                                      customPtr);
                });
            }
            for (auto &t : ths)
                t.join();

            auto &comb = lvlWork[lvl].combined;
            for (const auto &o : outs) {
                uint32_t bBase = uint32_t(comb.bricks.size());
                uint32_t mBase = uint32_t(comb.matData.size());
                comb.matData.insert(comb.matData.end(), o.matData.begin(), o.matData.end());
                for (auto b : o.bricks) {
                    if (((b.flags >> 8) & 3u) != 0u)
                        b.matOffset += mBase;
                    comb.bricks.push_back(b);
                }
                for (auto w : o.writes) {
                    if (w.entry != 0u && (w.entry & VOXEL_SOLID_BIT) == 0u)
                        w.entry += bBase;
                    comb.writes.push_back(w);
                }
            }
            neededBytes += VkDeviceSize(VOXEL_LEVEL_CELLS) * sizeof(uint32_t) +
                           VkDeviceSize(comb.bricks.size()) * sizeof(VoxelBrick) +
                           VkDeviceSize(comb.matData.size()) * sizeof(uint32_t) + 1024u;
        }

        struct SyncHorizonWork {
            bool active = false;
            int32_t oldOrigin[2]{};
            int32_t newOrigin[2]{};
            std::vector<std::pair<uint32_t, uint32_t>> writes;
            float maxH = -1024.0f;
        };
        SyncHorizonWork hWork[VOXEL_HORIZON_RINGS]{};
        for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
            const auto &rg = cpu.uniforms.horizonRings[r];
            if (!forceRebuild &&
                std::abs(idealHorizon[r][0] - rg.originCell[0]) < HORIZON_HYST &&
                std::abs(idealHorizon[r][1] - rg.originCell[1]) < HORIZON_HYST)
                continue;
            hWork[r].active = true;
            hWork[r].oldOrigin[0] = rg.originCell[0];
            hWork[r].oldOrigin[1] = rg.originCell[1];
            hWork[r].newOrigin[0] = idealHorizon[r][0];
            hWork[r].newOrigin[1] = idealHorizon[r][1];
            hWork[r].maxH = st.tp.waterLevel;
            if (forceRebuild) {
                hWork[r].writes.resize(VOXEL_HORIZON_TEXELS);
                std::vector<float> tMax(numThreads, st.tp.waterLevel);
                std::vector<std::thread> hths;
                hths.reserve(numThreads);
                for (uint32_t tid = 0; tid < numThreads; ++tid) {
                    hths.emplace_back([&, tid]() {
                        uint32_t z0 = (VOXEL_HORIZON_SIZE * tid) / numThreads;
                        uint32_t z1 = (VOXEL_HORIZON_SIZE * (tid + 1)) / numThreads;
                        float lm = st.tp.waterLevel;
                        for (uint32_t iz = z0; iz < z1; ++iz) {
                            int32_t wcz = hWork[r].newOrigin[1] + int32_t(iz);
                            for (uint32_t ix = 0; ix < VOXEL_HORIZON_SIZE; ++ix) {
                                int32_t wcx = hWork[r].newOrigin[0] + int32_t(ix);
                                float h = 0.0f;
                                uint32_t word = sampleHorizonCell(st.tp, r, rg.cellSize, wcx, wcz, h, customPtr);
                                lm = std::max(lm, h);
                                hWork[r].writes[iz * VOXEL_HORIZON_SIZE + ix] = {horizonToroidalIndex(wcx, wcz), word};
                            }
                        }
                        tMax[tid] = lm;
                    });
                }
                for (auto &t : hths)
                    t.join();
                for (float m : tMax)
                    hWork[r].maxH = std::max(hWork[r].maxH, m);
            } else {
                for (uint32_t iz = 0; iz < VOXEL_HORIZON_SIZE; ++iz) {
                    int32_t wcz = hWork[r].newOrigin[1] + int32_t(iz);
                    bool zNew = (wcz < hWork[r].oldOrigin[1] || wcz >= hWork[r].oldOrigin[1] + int32_t(VOXEL_HORIZON_SIZE));
                    for (uint32_t ix = 0; ix < VOXEL_HORIZON_SIZE; ++ix) {
                        int32_t wcx = hWork[r].newOrigin[0] + int32_t(ix);
                        if (!zNew && wcx >= hWork[r].oldOrigin[0] &&
                            wcx < hWork[r].oldOrigin[0] + int32_t(VOXEL_HORIZON_SIZE))
                            continue;
                        float h = 0.0f;
                        uint32_t word = sampleHorizonCell(st.tp, r, rg.cellSize, wcx, wcz, h, customPtr);
                        hWork[r].maxH = std::max(hWork[r].maxH, h);
                        hWork[r].writes.push_back({horizonToroidalIndex(wcx, wcz), word});
                    }
                }
            }
            neededBytes += VkDeviceSize(VOXEL_HORIZON_TEXELS) * sizeof(uint32_t) +
                           VkDeviceSize(VOXEL_HORIZON_MIP_CELLS) * sizeof(float) + 512u;
        }

        if (neededBytes > staging->size) {
            // This slot is idle. Release the old mapping and allocation only
            // once its replacement has been created successfully.
            auto larger = std::make_unique<Buffer>();
            larger->init(ctx, std::max(neededBytes, staging->size * 2u), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            staging = std::move(larger);
            stager.dst = static_cast<uint8_t *>(staging->mapped);
            stager.capacity = staging->size;
        }

        for (uint32_t lvl = 0; lvl < cpu.uniforms.numLevels; ++lvl) {
            if (lvlWork[lvl].active)
                st.installSlab(cpu, lvl, lvlWork[lvl].oldOrigin, lvlWork[lvl].newOrigin,
                               lvlWork[lvl].combined, slot, stager, forceRebuild);
        }
        if (forceRebuild) {
            cpu.uniforms.horizonWaterLevel = st.tp.waterLevel;
            cpu.uniforms.horizonMaxHeight = st.tp.waterLevel + 4.0f;
        }
        for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
            if (hWork[r].active)
                st.installHorizon(cpu, r, hWork[r].newOrigin, hWork[r].writes, hWork[r].maxH, stager);
        }
    } else {
        // 3. Smooth flight: drain completed async jobs within staging budget
        {
            std::lock_guard<std::mutex> lk(st.mtx);
            while (!st.completedSlabs.empty()) {
                auto &front = st.completedSlabs.front();
                VkDeviceSize estBytes = VkDeviceSize(VOXEL_LEVEL_CELLS) * sizeof(uint32_t) +
                                        VkDeviceSize(front.out.bricks.size()) * sizeof(VoxelBrick) +
                                        VkDeviceSize(front.out.matData.size()) * sizeof(uint32_t) + 1024u;
                if (stager.used > 0 && stager.used + estBytes > stager.capacity)
                    break;
                auto job = std::move(front);
                st.completedSlabs.pop_front();
                st.levelPending[job.lvl] = false;
                if (job.gen == st.generation &&
                    std::memcmp(job.oldOrigin, cpu.uniforms.levels[job.lvl].originBrick, sizeof(job.oldOrigin)) == 0) {
                    st.installSlab(cpu, job.lvl, job.oldOrigin, job.newOrigin, job.out, slot, stager);
                }
            }
            while (!st.completedHorizons.empty()) {
                auto &front = st.completedHorizons.front();
                VkDeviceSize estBytes = VkDeviceSize(VOXEL_HORIZON_TEXELS) * sizeof(uint32_t) +
                                        VkDeviceSize(VOXEL_HORIZON_MIP_CELLS) * sizeof(float) + 512u;
                if (stager.used > 0 && stager.used + estBytes > stager.capacity)
                    break;
                auto job = std::move(front);
                st.completedHorizons.pop_front();
                st.ringPending[job.ring] = false;
                if (job.gen == st.generation &&
                    job.oldOrigin[0] == cpu.uniforms.horizonRings[job.ring].originCell[0] &&
                    job.oldOrigin[1] == cpu.uniforms.horizonRings[job.ring].originCell[1]) {
                    st.installHorizon(cpu, job.ring, job.newOrigin, job.writes, job.maxH, stager);
                }
            }
        }

        // 4. Enqueue new async slab & horizon strip jobs with hysteresis
        bool pushedAny = false;
        {
            std::lock_guard<std::mutex> lk(st.mtx);
            for (uint32_t lvl = 0; lvl < cpu.uniforms.numLevels; ++lvl) {
                if (st.levelPending[lvl])
                    continue;
                const auto &lv = cpu.uniforms.levels[lvl];
                int32_t newOrg[3]{lv.originBrick[0], lv.originBrick[1], lv.originBrick[2]};
                bool moved = false;
                for (int a = 0; a < 3; ++a) {
                    int32_t d = idealBrick[lvl][a] - lv.originBrick[a];
                    if (std::abs(d) >= LEVEL_HYST) {
                        int32_t step = std::min(std::abs(d) & ~3, 8);
                        if (step < 4)
                            step = 4;
                        newOrg[a] += (d > 0) ? step : -step;
                        moved = true;
                    }
                }
                if (moved) {
                    VoxelStreamState::PendingJob pj{};
                    pj.isHorizon = false;
                    pj.gen = st.generation;
                    pj.index = lvl;
                    std::memcpy(pj.oldOrigin, lv.originBrick, sizeof(lv.originBrick));
                    std::memcpy(pj.newOrigin, newOrg, sizeof(newOrg));
                    pj.size = lv.brickSize;
                    pj.voxelSize = lv.voxelSize;
                    pj.dirOffset = lv.dirOffset;
                    st.jobQueue.push_back(pj);
                    st.levelPending[lvl] = true;
                    pushedAny = true;
                }
            }

            for (uint32_t r = 0; r < VOXEL_HORIZON_RINGS; ++r) {
                if (st.ringPending[r])
                    continue;
                const auto &rg = cpu.uniforms.horizonRings[r];
                int32_t newOrg[2]{rg.originCell[0], rg.originCell[1]};
                bool moved = false;
                for (int a = 0; a < 2; ++a) {
                    int32_t d = idealHorizon[r][a] - rg.originCell[a];
                    if (std::abs(d) >= HORIZON_HYST) {
                        newOrg[a] += std::clamp(d, -16, 16);
                        moved = true;
                    }
                }
                if (moved) {
                    VoxelStreamState::PendingJob pj{};
                    pj.isHorizon = true;
                    pj.gen = st.generation;
                    pj.index = r;
                    pj.oldOrigin[0] = rg.originCell[0];
                    pj.oldOrigin[1] = rg.originCell[1];
                    pj.newOrigin[0] = newOrg[0];
                    pj.newOrigin[1] = newOrg[1];
                    pj.size = rg.cellSize;
                    st.jobQueue.push_back(pj);
                    st.ringPending[r] = true;
                    pushedAny = true;
                }
            }
        }
        if (pushedAny)
            st.cvWork.notify_all();
    }

    // 5. Record GPU staging copies + pre/post barriers only if anything changed this frame
    const bool anyCopy = !stager.dirCopies.empty() || !stager.brickCopies.empty() || !stager.matCopies.empty() ||
                         !stager.hBaseCopies.empty() || !stager.hMipCopies.empty();
    if (!anyCopy)
        return false;

    st.stagedBytesTotal += stager.used;

    VkMemoryBarrier2 pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    pre.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    pre.srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    pre.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    pre.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo depPre{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    depPre.memoryBarrierCount = 1;
    depPre.pMemoryBarriers = &pre;
    vkCmdPipelineBarrier2(cmd, &depPre);

    VkBuffer srcBuf = staging->buffer;
    if (!stager.brickCopies.empty())
        vkCmdCopyBuffer(cmd, srcBuf, brickBuf.buffer, uint32_t(stager.brickCopies.size()), stager.brickCopies.data());
    if (!stager.matCopies.empty())
        vkCmdCopyBuffer(cmd, srcBuf, matDataBuf.buffer, uint32_t(stager.matCopies.size()), stager.matCopies.data());
    if (!stager.dirCopies.empty())
        vkCmdCopyBuffer(cmd, srcBuf, directoryBuf.buffer, uint32_t(stager.dirCopies.size()), stager.dirCopies.data());
    if (!stager.hBaseCopies.empty())
        vkCmdCopyBuffer(cmd, srcBuf, horizonBaseBuf.buffer, uint32_t(stager.hBaseCopies.size()),
                        stager.hBaseCopies.data());
    if (!stager.hMipCopies.empty())
        vkCmdCopyBuffer(cmd, srcBuf, horizonMipBuf.buffer, uint32_t(stager.hMipCopies.size()),
                        stager.hMipCopies.data());

    VkMemoryBarrier2 post{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    post.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    post.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    post.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    post.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    VkDependencyInfo depPost{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    depPost.memoryBarrierCount = 1;
    depPost.pMemoryBarriers = &post;
    vkCmdPipelineBarrier2(cmd, &depPost);

    return true;
}

void VoxelWorldGPU::updateUniforms(uint32_t slot, float pixelAngle, float lodScale, float farPlane,
                                   glm::dvec3 cameraOrigin, bool prepassEnabled, bool horizonEnabled,
                                   uint32_t lodFadeFlags) {
    cpu.uniforms.pixelAngle = pixelAngle;
    cpu.uniforms.lodScale = lodScale;
    cpu.uniforms.farPlane = farPlane;
    cpu.uniforms.levels[0].pad = prepassEnabled ? 1u : 0u;
    cpu.uniforms.levels[1].pad = lodFadeFlags;
    cpu.uniforms.horizonEnabled = (horizonEnabled && cpu.horizonBase.size() >= VOXEL_HORIZON_TEXELS) ? 1u : 0u;
    updateVoxelRelativeOrigins(cpu.uniforms, cameraOrigin);
    std::memcpy(uniformBuf[slot].mapped, &cpu.uniforms, sizeof(VoxelUniforms));
}

bool VoxelWorldGPU::setGenerator(const VeraVoxelGenerator *gen) {
    if (!stream || !stream->enabled)
        return false;
    stream->cancelAndDrainWorkers();
    if (gen && gen->eval_column) {
        stream->customGen.active = true;
        stream->customGen.gen = *gen;
        stream->tp.waterLevel = std::isfinite(gen->default_water_level) ? gen->default_water_level : -2.25f;
    } else {
        stream->customGen.active = false;
        stream->customGen.gen = {};
        stream->tp = makeTerrainParams(cpu.stats.seed);
    }
    cpu.uniforms.horizonWaterLevel = stream->tp.waterLevel;
    stream->forceRebuild = true;
    return true;
}

void VoxelWorldGPU::requestRebuild() {
    if (!stream || !stream->enabled)
        return;
    stream->cancelAndDrainWorkers();
    stream->forceRebuild = true;
}

uint32_t VoxelWorldGPU::getDefaultPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) noexcept {
    std::vector<assets::Material> tmpOpenPbr;
    std::vector<VoxelMaterial> tmpPalette;
    buildVoxelPalette(tmpOpenPbr, tmpPalette);
    const uint32_t n = uint32_t(tmpPalette.size());
    if (outMaterials && maxCount > 0) {
        const uint32_t copyN = std::min(n, maxCount);
        for (uint32_t i = 0; i < copyN; ++i) {
            VeraVoxelMaterial m{};
            m.base_color[0] = tmpPalette[i].baseRough[0];
            m.base_color[1] = tmpPalette[i].baseRough[1];
            m.base_color[2] = tmpPalette[i].baseRough[2];
            m.roughness = tmpPalette[i].baseRough[3];
            m.emissive[0] = tmpPalette[i].emitMetal[0];
            m.emissive[1] = tmpPalette[i].emitMetal[1];
            m.emissive[2] = tmpPalette[i].emitMetal[2];
            m.metallic = tmpPalette[i].emitMetal[3];
            m.flags = 0u;
            outMaterials[i] = m;
        }
    }
    return n;
}

void VoxelWorldGPU::setPalette(const VeraVoxelMaterial *materials, uint32_t count) {
    buildVoxelPalette(cpu.openpbr, cpu.palette);
    if (materials && count > 0) {
        const uint32_t n = std::min<uint32_t>(count, uint32_t(cpu.palette.size()));
        for (uint32_t i = 0; i < n; ++i) {
            const VeraVoxelMaterial &src = materials[i];
            auto cleanPos = [](float v) { return (std::isfinite(v) && v > 0.0f) ? v : 0.0f; };
            auto clean01 = [](float v) { return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f; };
            const float r = cleanPos(src.base_color[0]);
            const float g = cleanPos(src.base_color[1]);
            const float b = cleanPos(src.base_color[2]);
            const float rough = std::clamp(std::isfinite(src.roughness) ? src.roughness : 0.8f, 0.02f, 1.0f);
            const float metal = clean01(src.metallic);
            const float er = cleanPos(src.emissive[0]);
            const float eg = cleanPos(src.emissive[1]);
            const float eb = cleanPos(src.emissive[2]);

            VoxelMaterial &vm = cpu.palette[i];
            vm.baseRough[0] = r;
            vm.baseRough[1] = g;
            vm.baseRough[2] = b;
            vm.baseRough[3] = rough;
            vm.emitMetal[0] = er;
            vm.emitMetal[1] = eg;
            vm.emitMetal[2] = eb;
            vm.emitMetal[3] = metal;

            assets::Material m{};
            m.values[assets::Material::base_weight] = 1.0f;
            m.values[assets::Material::base_color + 0] = r;
            m.values[assets::Material::base_color + 1] = g;
            m.values[assets::Material::base_color + 2] = b;
            m.values[assets::Material::base_metalness] = metal;
            m.values[assets::Material::specular_weight] = 1.0f;
            m.values[assets::Material::specular_roughness] = rough;
            const float lum = std::max({er, eg, eb});
            if (lum > 1e-6f) {
                m.values[assets::Material::emission_luminance] = lum;
                m.values[assets::Material::emission_color + 0] = er / lum;
                m.values[assets::Material::emission_color + 1] = eg / lum;
                m.values[assets::Material::emission_color + 2] = eb / lum;
            }
            cpu.openpbr[i] = m;
        }
    }
    paletteDirty = true;
}

uint32_t VoxelWorldGPU::getPalette(VeraVoxelMaterial *outMaterials, uint32_t maxCount) const noexcept {
    const uint32_t n = uint32_t(cpu.palette.size());
    if (outMaterials && maxCount > 0) {
        const uint32_t copyN = std::min(n, maxCount);
        for (uint32_t i = 0; i < copyN; ++i) {
            VeraVoxelMaterial m{};
            m.base_color[0] = cpu.palette[i].baseRough[0];
            m.base_color[1] = cpu.palette[i].baseRough[1];
            m.base_color[2] = cpu.palette[i].baseRough[2];
            m.roughness = cpu.palette[i].baseRough[3];
            m.emissive[0] = cpu.palette[i].emitMetal[0];
            m.emissive[1] = cpu.palette[i].emitMetal[1];
            m.emissive[2] = cpu.palette[i].emitMetal[2];
            m.metallic = cpu.palette[i].emitMetal[3];
            m.flags = 0u;
            outMaterials[i] = m;
        }
    }
    return n;
}

bool VoxelWorldGPU::uploadPaletteIfDirty(VkCommandBuffer cmd, uint32_t slot) {
    if (!paletteDirty)
        return false;
    paletteDirty = false;

    const VkDeviceSize palBytes = cpu.palette.size() * sizeof(VoxelMaterial);
    const VkDeviceSize pbrBytes = cpu.openpbr.size() * sizeof(assets::Material);
    auto *dst = static_cast<uint8_t *>(paletteStagingBuf[slot].mapped);
    std::memcpy(dst, cpu.palette.data(), palBytes);
    std::memcpy(dst + palBytes, cpu.openpbr.data(), pbrBytes);

    VkMemoryBarrier2 pre{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    pre.srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    pre.srcAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    pre.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    pre.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkDependencyInfo depPre{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    depPre.memoryBarrierCount = 1;
    depPre.pMemoryBarriers = &pre;
    vkCmdPipelineBarrier2(cmd, &depPre);

    VkBufferCopy palCopy{0, 0, palBytes};
    vkCmdCopyBuffer(cmd, paletteStagingBuf[slot].buffer, paletteBuf.buffer, 1, &palCopy);
    VkBufferCopy pbrCopy{palBytes, 0, pbrBytes};
    vkCmdCopyBuffer(cmd, paletteStagingBuf[slot].buffer, openpbrBuf.buffer, 1, &pbrCopy);

    VkMemoryBarrier2 post{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    post.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    post.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    post.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    post.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
    VkDependencyInfo depPost{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    depPost.memoryBarrierCount = 1;
    depPost.pMemoryBarriers = &post;
    vkCmdPipelineBarrier2(cmd, &depPost);

    return true;
}

VoxelStreamStats VoxelWorldGPU::streamStats() const {
    VoxelStreamStats out{};
    if (!stream)
        return out;
    out.slabsCompleted = stream->slabsCompleted;
    out.horizonStripsCompleted = stream->horizonStripsCompleted;
    out.teleports = stream->teleports;
    out.stagedBytesTotal = stream->stagedBytesTotal;
    out.brickCapacity = stream->brickCapacity;
    out.brickWatermark = stream->brickWatermark;
    out.activeBricks = stream->activeBricks;
    out.freeBricks = uint32_t(stream->freeBricks.size());
    out.matCapacity = stream->matCapacity;
    out.matWatermark = stream->matWatermark;
    out.freeMat34 = uint32_t(stream->freeMat34.size());
    out.freeMat128 = uint32_t(stream->freeMat128.size());
    for (uint32_t i = 0; i < VERA_IN_FLIGHT; ++i) {
        out.retiredBricks += uint32_t(stream->retiredBricks[i].size());
        out.retiredMat34 += uint32_t(stream->retiredMat34[i].size());
        out.retiredMat128 += uint32_t(stream->retiredMat128[i].size());
    }
    out.poolOverflows = stream->poolOverflows;
    return out;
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
