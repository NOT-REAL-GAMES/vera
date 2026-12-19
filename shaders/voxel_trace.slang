// Hierarchical LOD voxel traversal (12.5 cm base scale, 8^3 leaf bricks, 5-level toroidal clipmap).
// Gated by VERA_VOXELS so non-voxel shader variants remain untouched.
#ifndef VERA_VOXELS_INCLUDED
#define VERA_VOXELS_INCLUDED

static const uint VOXEL_LEVELS = 5u;
static const uint VOXEL_GRID_X = 64u;
static const uint VOXEL_GRID_Y = 32u;
static const uint VOXEL_GRID_Z = 64u;
static const uint VOXEL_MACRO_X = 16u;
static const uint VOXEL_MACRO_Y = 8u;
static const uint VOXEL_MACRO_Z = 16u;
static const uint VOXEL_MACRO_WORDS = 64u;
static const float VOXEL_BASE_SIZE = 0.125;
static const uint VOXEL_VISIBILITY_ID = 0x40000000u;
static const uint VOXEL_HORIZON_VISIBILITY_ID = 0x40000001u;
static const uint VOXEL_SOLID_BIT = 0x80000000u;
static const uint VOXEL_HORIZON_RINGS = 6u;
static const uint VOXEL_HORIZON_SIZE = 256u;
static const uint VOXEL_HORIZON_MIPS = 6u;
static const float VOXEL_LOD_CONE_BAND = 0.22;    // 22% inward dither band on cone/distance LOD promotion
static const float VOXEL_BOX_SKIRT_XZ = 4.0;      // 4 bricks inward XZ dither skirt on L0..L3 boundaries
static const float VOXEL_BOX_SKIRT_Y = 2.0;       // 2 bricks inward Y dither skirt on L0..L3 boundaries
static const float VOXEL_L4_HORIZON_SKIRT = 48.0; // 48 m inward XZ dither skirt for L4 -> Ring 0 handoff
static const float VOXEL_L4_SHADE_SKIRT = 56.0;   // 56 m inward XZ smooth normal/albedo blend skirt on L4

struct VoxelBrick {
    uint occ[16];
    uint mip4[2];
    uint flags;
    uint matOffset;
};

struct VoxelLevelInfo {
    int3 originBrick;
    float brickSize;
    float voxelSize;
    float invBrickSize;
    uint dirOffset;
    uint pad;
    float3 originRel;
    float pad2;
};

struct VoxelHorizonRing {
    int2 originCell;
    float cellSize;
    float invCellSize;
    float halfExtent;
    uint baseOffset;
    uint mipOffset;
    uint pad;
    float2 originRelXZ;
    float2 pad2;
};

struct VoxelUniforms {
    VoxelLevelInfo levels[5];
    float pixelAngle;
    float lodScale;
    float farPlane;
    uint numLevels;
    uint4 macroOcc[80]; // 5 levels * 64 uints = 320 uints packed as 80 uint4s (std140-safe)
    VoxelHorizonRing horizonRings[6];
    float horizonMaxDist;
    float horizonMaxHeight;
    float horizonWaterLevel;
    uint horizonEnabled;
    float3 originMod;
    float originY;
#if defined(VERA_POINT_LIGHTS) && VERA_POINT_LIGHTS
    float3 lightShift; // camera origin relative to the point-light grid anchor
    float pad3;
#endif
};

struct VoxelMaterial {
    float4 baseRough; // rgb = linear base color, a = roughness
    float4 emitMetal; // rgb = linear emission * luminance, a = metalness
};

[[vk::binding(39,0)]] ConstantBuffer<VoxelUniforms> voxelUniforms;
[[vk::binding(40,0)]] StructuredBuffer<uint> voxelDirectory;
[[vk::binding(41,0)]] StructuredBuffer<VoxelBrick> voxelBricks;
[[vk::binding(42,0)]] StructuredBuffer<uint> voxelMatData;
[[vk::binding(43,0)]] StructuredBuffer<VoxelMaterial> voxelPalette;
#ifndef VERA_VOXEL_PRIMARY_PASS
[[vk::binding(44,0)]] Texture2D<uint4> voxelSurface;
#endif
#ifndef VERA_VOXEL_VERIFY_ONLY
[[vk::binding(47,0)]] StructuredBuffer<uint> voxelHorizonBase;
[[vk::binding(48,0)]] StructuredBuffer<float> voxelHorizonMips;
#endif

struct VoxelHit {
    float distance;
    uint face;
    uint material;
    uint lod;
};

bool voxelPrimitive(uint primitive) {
    return (primitive & 0xC0000000u) == VOXEL_VISIBILITY_ID;
}

uint packVoxelHitPrimitive(uint face, uint material) {
    return VOXEL_VISIBILITY_ID | ((face & 7u) << 16) | (material & 0x7fffu);
}

uint4 packVoxelSurface(float3 worldPos, uint face, uint material, uint lod) {
    return uint4(asuint(worldPos.x), asuint(worldPos.y), asuint(worldPos.z),
                 ((lod & 15u) << 20) | ((face & 7u) << 16) | (material & 0x7fffu));
}

float3 voxelFaceNormal(uint face) {
    static const float3 normals[6] = {
        float3( 1, 0, 0), float3(-1, 0, 0),
        float3( 0, 1, 0), float3( 0,-1, 0),
        float3( 0, 0, 1), float3( 0, 0,-1)
    };
    return normals[min(face, 5u)];
}

void voxelFaceBasis(uint face, float3 worldPos, out float3 t, out float3 b, out float2 uv) {
    float3 p = worldPos + voxelUniforms.originMod;
    if (face == 0u)      { t = float3(0,0,-1); b = float3(0,1,0); uv = p.zy; }
    else if (face == 1u) { t = float3(0,0, 1); b = float3(0,1,0); uv = p.zy; }
    else if (face == 2u) { t = float3(1,0, 0); b = float3(0,0,1); uv = p.xz; }
    else if (face == 3u) { t = float3(1,0, 0); b = float3(0,0,-1); uv = p.xz; }
    else if (face == 4u) { t = float3(1,0, 0); b = float3(0,1,0); uv = p.xy; }
    else                 { t = float3(-1,0,0); b = float3(0,1,0); uv = p.xy; }
}

float3 voxelSafeInvDir(float3 d) {
    return float3(
        abs(d.x) < 1e-7 ? 0.0 : (1.0 / d.x),
        abs(d.y) < 1e-7 ? 0.0 : (1.0 / d.y),
        abs(d.z) < 1e-7 ? 0.0 : (1.0 / d.z)
    );
}
float3 voxelBoundaryT(float3 origin, float3 target, float3 d, float3 invDir) {
    return float3(
        abs(d.x) < 1e-7 ? 1e30 : (target.x - origin.x) * invDir.x,
        abs(d.y) < 1e-7 ? 1e30 : (target.y - origin.y) * invDir.y,
        abs(d.z) < 1e-7 ? 1e30 : (target.z - origin.z) * invDir.z
    );
}
float3 voxelDeltaT(float size, float3 d, float3 invDir) {
    return float3(
        abs(d.x) < 1e-7 ? 1e30 : abs(size * invDir.x),
        abs(d.y) < 1e-7 ? 1e30 : abs(size * invDir.y),
        abs(d.z) < 1e-7 ? 1e30 : abs(size * invDir.z)
    );
}

uint voxelToroidalDirIndex(int3 w) {
    uint3 tc = uint3(w) & uint3(VOXEL_GRID_X - 1u, VOXEL_GRID_Y - 1u, VOXEL_GRID_Z - 1u);
    return (tc.y << 12) | (tc.z << 6) | tc.x;
}

bool voxelMacroOccupied(uint lod, int3 w) {
    uint3 mc = uint3(w >> 2) & uint3(VOXEL_MACRO_X - 1u, VOXEL_MACRO_Y - 1u, VOXEL_MACRO_Z - 1u);
    uint midx = (mc.y << 8) | (mc.z << 4) | mc.x;
    uint wordIdx = lod * VOXEL_MACRO_WORDS + (midx >> 5);
    uint4 vec = voxelUniforms.macroOcc[wordIdx >> 2];
    uint word = vec[wordIdx & 3u];
    return (word & (1u << (midx & 31u))) != 0u;
}

bool voxelLodFadeEnabled() {
    return (voxelUniforms.levels[1].pad & 1u) != 0u;
}

bool voxelLodFadeTemporal() {
    return (voxelUniforms.levels[1].pad & 2u) != 0u;
}

// High-frequency Interleaved Gradient Noise (IGN) in [0, 1).
// Deterministic per pixel when temporalJitter == false; golden-ratio frame-jittered when true.
float voxelIGN(float2 pixel, uint frame, bool temporalJitter) {
    float2 p = pixel;
    if (temporalJitter)
        p += float(frame & 63u) * 5.588238;
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

uint voxelDesiredLod(float t, float coneSpread) {
    if (coneSpread <= 0.0) return 0u;
    float target = t * coneSpread;
    if (target <= VOXEL_BASE_SIZE) return 0u;
    int l = int(floor(log2(target / VOXEL_BASE_SIZE)));
    return uint(clamp(l, 0, int(voxelUniforms.numLevels) - 1));
}

uint voxelDesiredLodDithered(float t, float coneSpread, float coneFactor) {
    if (coneSpread <= 0.0) return 0u;
    float target = (t * coneSpread) / coneFactor;
    if (target <= VOXEL_BASE_SIZE) return 0u;
    int l = int(floor(log2(target / VOXEL_BASE_SIZE)));
    return uint(clamp(l, 0, int(voxelUniforms.numLevels) - 1));
}

uint voxelFindContainingLod(float3 p, uint minLod) {
    for (uint l = minLod; l < voxelUniforms.numLevels; ++l) {
        VoxelLevelInfo lv = voxelUniforms.levels[l];
        float3 bmin = lv.originRel;
        float3 bmax = bmin + float3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * lv.brickSize;
        if (all(p >= bmin) && all(p < bmax)) return l;
    }
    return voxelUniforms.numLevels;
}

uint voxelFindContainingLodDithered(float3 p, uint minLod, float uBox) {
    for (uint l = minLod; l < voxelUniforms.numLevels; ++l) {
        VoxelLevelInfo lv = voxelUniforms.levels[l];
        float3 bmin = lv.originRel;
        float3 bmax = bmin + float3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * lv.brickSize;
        if (l + 1u < voxelUniforms.numLevels && uBox > 0.0) {
            float3 margin = float3(VOXEL_BOX_SKIRT_XZ, VOXEL_BOX_SKIRT_Y, VOXEL_BOX_SKIRT_XZ) * (uBox * lv.brickSize);
            bmin += margin;
            bmax -= margin;
        }
        if (all(p >= bmin) && all(p < bmax)) return l;
    }
    return voxelUniforms.numLevels;
}

bool voxelIntersectAABB(float3 origin, float3 dir, float3 invDir, float3 bmin, float3 bmax,
                        out float t0, out float t1, out uint entryFace) {
    float3 tSmall, tBig;
    [unroll] for (uint a = 0u; a < 3u; ++a) {
        float da = a == 0u ? dir.x : (a == 1u ? dir.y : dir.z);
        float oa = a == 0u ? origin.x : (a == 1u ? origin.y : origin.z);
        float lo = a == 0u ? bmin.x : (a == 1u ? bmin.y : bmin.z);
        float hi = a == 0u ? bmax.x : (a == 1u ? bmax.y : bmax.z);
        float invA = a == 0u ? invDir.x : (a == 1u ? invDir.y : invDir.z);
        float s, b;
        if (abs(da) < 1e-7) {
            if (oa < lo || oa >= hi) { t0 = 1.0; t1 = -1.0; entryFace = 0u; return false; }
            s = -1e30; b = 1e30;
        } else {
            float ta = (lo - oa) * invA;
            float tb = (hi - oa) * invA;
            s = min(ta, tb); b = max(ta, tb);
        }
        if (a == 0u) { tSmall.x = s; tBig.x = b; }
        else if (a == 1u) { tSmall.y = s; tBig.y = b; }
        else { tSmall.z = s; tBig.z = b; }
    }
    t0 = max(tSmall.x, max(tSmall.y, tSmall.z));
    t1 = min(tBig.x, min(tBig.y, tBig.z));
    uint axis = (tSmall.x >= tSmall.y && tSmall.x >= tSmall.z) ? 0u : (tSmall.y >= tSmall.z ? 1u : 2u);
    float dAxis = axis == 0u ? dir.x : (axis == 1u ? dir.y : dir.z);
    entryFace = axis * 2u + (dAxis >= 0.0 ? 1u : 0u);
    return t1 >= max(t0, 0.0);
}

uint voxelSampleBrickMaterial(uint brickIndex, uint flags, uint3 cell) {
    uint mode = (flags >> 8) & 3u;
    if (mode == 0u) return (flags >> 16) & 0x7fffu;
    uint matOffset = voxelBricks[brickIndex].matOffset;
    uint idx = (cell.y << 6) | (cell.z << 3) | cell.x;
    if (mode == 1u) {
        uint word = voxelMatData[matOffset + 2u + (idx >> 4)];
        uint code = (word >> ((idx & 15u) * 2u)) & 3u;
        uint palWord = voxelMatData[matOffset + (code >> 1)];
        return (palWord >> ((code & 1u) * 16u)) & 0x7fffu;
    }
    uint word = voxelMatData[matOffset + (idx >> 2)];
    return (word >> ((idx & 3u) * 8u)) & 0xffu;
}

bool voxelTraceBrick(uint brickIndex, float3 brickOrigin, float voxelSize,
                     float3 origin, float3 dir, float3 invDir, int3 step,
                     float tEnter, float tExit, uint entryFace, bool visibilityOnly,
                     out float hitT, out uint hitFace, out uint hitMat) {
    hitT = -1.0;
    hitFace = entryFace;
    hitMat = 0u;

    uint bFlags = voxelBricks[brickIndex].flags;
    float invVoxel = 1.0 / voxelSize;
    float3 pEnter = (origin + dir * tEnter - brickOrigin) * invVoxel;
    int3 cell = clamp(int3(floor(pEnter)), int3(0), int3(7));
    int3 stepPos = max(step, int3(0));
    float3 tMax = voxelBoundaryT(origin, brickOrigin + float3(cell + stepPos) * voxelSize, dir, invDir);
    float3 tDelta = voxelDeltaT(voxelSize, dir, invDir);

    float tCur = tEnter;
    uint face = entryFace;
    uint mip2 = bFlags & 0xffu;

    for (int iter = 0; iter < 32; ++iter) {
        // 1. Check 2x2x2 mip2 octant
        uint m2Bit = ((uint(cell.y) >> 2) << 2) | ((uint(cell.z) >> 2) << 1) | (uint(cell.x) >> 2);
        if ((mip2 & (1u << m2Bit)) == 0u) {
            int3 bound = int3(
                step.x > 0 ? ((cell.x | 3) + 1) : (cell.x & ~3),
                step.y > 0 ? ((cell.y | 3) + 1) : (cell.y & ~3),
                step.z > 0 ? ((cell.z | 3) + 1) : (cell.z & ~3)
            );
            float3 tb = voxelBoundaryT(origin, brickOrigin + float3(bound) * voxelSize, dir, invDir);
            uint a = (tb.x <= tb.y && tb.x <= tb.z) ? 0u : (tb.y <= tb.z ? 1u : 2u);
            float tJump = a == 0u ? tb.x : (a == 1u ? tb.y : tb.z);
            if (tJump >= tExit) return false;
            tCur = tJump;
            int sa = a == 0u ? step.x : (a == 1u ? step.y : step.z);
            face = a * 2u + (sa > 0 ? 1u : 0u);
            float3 np = (origin + dir * tJump - brickOrigin) * invVoxel;
            cell = clamp(int3(floor(np)), int3(0), int3(7));
            int nextC = sa > 0 ? (a == 0u ? bound.x : (a == 1u ? bound.y : bound.z))
                               : ((a == 0u ? bound.x : (a == 1u ? bound.y : bound.z)) - 1);
            if (nextC < 0 || nextC > 7) return false;
            if (a == 0u) cell.x = nextC; else if (a == 1u) cell.y = nextC; else cell.z = nextC;
            tMax = voxelBoundaryT(origin, brickOrigin + float3(cell + stepPos) * voxelSize, dir, invDir);
            continue;
        }

        // 2. Check 4x4x4 mip4 sub-block
        uint m4Bit = ((uint(cell.y) >> 1) << 4) | ((uint(cell.z) >> 1) << 2) | (uint(cell.x) >> 1);
        if ((voxelBricks[brickIndex].mip4[m4Bit >> 5] & (1u << (m4Bit & 31u))) == 0u) {
            int3 bound = int3(
                step.x > 0 ? ((cell.x | 1) + 1) : (cell.x & ~1),
                step.y > 0 ? ((cell.y | 1) + 1) : (cell.y & ~1),
                step.z > 0 ? ((cell.z | 1) + 1) : (cell.z & ~1)
            );
            float3 tb = voxelBoundaryT(origin, brickOrigin + float3(bound) * voxelSize, dir, invDir);
            uint a = (tb.x <= tb.y && tb.x <= tb.z) ? 0u : (tb.y <= tb.z ? 1u : 2u);
            float tJump = a == 0u ? tb.x : (a == 1u ? tb.y : tb.z);
            if (tJump >= tExit) return false;
            tCur = tJump;
            int sa = a == 0u ? step.x : (a == 1u ? step.y : step.z);
            face = a * 2u + (sa > 0 ? 1u : 0u);
            float3 np = (origin + dir * tJump - brickOrigin) * invVoxel;
            cell = clamp(int3(floor(np)), int3(0), int3(7));
            int nextC = sa > 0 ? (a == 0u ? bound.x : (a == 1u ? bound.y : bound.z))
                               : ((a == 0u ? bound.x : (a == 1u ? bound.y : bound.z)) - 1);
            if (nextC < 0 || nextC > 7) return false;
            if (a == 0u) cell.x = nextC; else if (a == 1u) cell.y = nextC; else cell.z = nextC;
            tMax = voxelBoundaryT(origin, brickOrigin + float3(cell + stepPos) * voxelSize, dir, invDir);
            continue;
        }

        // 3. Check 8x8x8 leaf occupancy bit
        uint bit = (uint(cell.y) << 6) | (uint(cell.z) << 3) | uint(cell.x);
        if ((voxelBricks[brickIndex].occ[bit >> 5] & (1u << (bit & 31u))) != 0u) {
            hitT = tCur;
            hitFace = face;
            hitMat = visibilityOnly ? 0u : voxelSampleBrickMaterial(brickIndex, bFlags, uint3(cell));
            return true;
        }

        // 4. Advance one voxel
        if (tMax.x <= tMax.y && tMax.x <= tMax.z) {
            tCur = tMax.x;
            if (tCur >= tExit) return false;
            tMax.x += tDelta.x;
            cell.x += step.x;
            face = step.x > 0 ? 1u : 0u;
            if (cell.x < 0 || cell.x > 7) return false;
        } else if (tMax.y <= tMax.z) {
            tCur = tMax.y;
            if (tCur >= tExit) return false;
            tMax.y += tDelta.y;
            cell.y += step.y;
            face = 2u + (step.y > 0 ? 1u : 0u);
            if (cell.y < 0 || cell.y > 7) return false;
        } else {
            tCur = tMax.z;
            if (tCur >= tExit) return false;
            tMax.z += tDelta.z;
            cell.z += step.z;
            face = 4u + (step.z > 0 ? 1u : 0u);
            if (cell.z < 0 || cell.z > 7) return false;
        }
    }
    return false;
}

VoxelHit voxelTrace(float3 origin, float3 dir, float tMin, float tMax, float coneSpread, bool visibilityOnly,
                    uint minLod = 0u, float lodDither = -1.0) {
    VoxelHit res;
    res.distance = -1.0;
    res.face = 0u;
    res.material = 0u;
    res.lod = 0u;

    float3 invDir = voxelSafeInvDir(dir);
    int3 step = int3(dir.x >= 0.0 ? 1 : -1, dir.y >= 0.0 ? 1 : -1, dir.z >= 0.0 ? 1 : -1);
    int3 stepPos = max(step, int3(0));

    VoxelLevelInfo outer = voxelUniforms.levels[voxelUniforms.numLevels - 1u];
    float3 outerMin = outer.originRel;
    float3 outerMax = outerMin + float3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * outer.brickSize;
    float tOuter0, tOuter1;
    uint outerFace;
    if (!voxelIntersectAABB(origin, dir, invDir, outerMin, outerMax, tOuter0, tOuter1, outerFace))
        return res;

    float t = max(tMin, tOuter0);
    float tEnd = min(tMax, tOuter1);
    if (t >= tEnd) return res;

    const bool useDither = lodDither >= 0.0;
    const float uCone = useDither ? lodDither : 0.0;
    const float uBox = useDither ? frac(lodDither + 0.38196601) : 0.0;
    const float coneFactor = useDither ? (1.0 - VOXEL_LOD_CONE_BAND * uCone) : 1.0;

    uint face = (tOuter0 > tMin) ? outerFace : 0u;
    uint wantLod = useDither ? voxelDesiredLodDithered(t, coneSpread, coneFactor) : voxelDesiredLod(t, coneSpread);
    uint lod = useDither ? voxelFindContainingLodDithered(origin + dir * (t + 1e-4), max(minLod, wantLod), uBox)
                         : voxelFindContainingLod(origin + dir * (t + 1e-4), max(minLod, wantLod));

    for (int lodIter = 0; lodIter < 8 && lod < voxelUniforms.numLevels && t < tEnd; ++lodIter) {
        bool promoted = false;
        VoxelLevelInfo lv = voxelUniforms.levels[lod];
        float3 lvMin = lv.originRel;
        float3 tDelta = voxelDeltaT(lv.brickSize, dir, invDir);
        float lodPromoteT = (coneSpread > 0.0 && lod + 1u < voxelUniforms.numLevels)
                            ? (lv.voxelSize * 2.0 * coneFactor / coneSpread) : 1e30;
        if (useDither && lod + 1u < voxelUniforms.numLevels) {
            float3 lvMax = lvMin + float3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * lv.brickSize;
            float3 margin = float3(VOXEL_BOX_SKIRT_XZ, VOXEL_BOX_SKIRT_Y, VOXEL_BOX_SKIRT_XZ) * (uBox * lv.brickSize);
            float3 dMin = lvMin + margin;
            float3 dMax = lvMax - margin;
            float3 exitPlane = float3(dir.x >= 0.0 ? dMax.x : dMin.x,
                                      dir.y >= 0.0 ? dMax.y : dMin.y,
                                      dir.z >= 0.0 ? dMax.z : dMin.z);
            float3 tExit3 = voxelBoundaryT(origin, exitPlane, dir, invDir);
            float tBoxExit = min(tExit3.x, min(tExit3.y, tExit3.z));
            lodPromoteT = min(lodPromoteT, tBoxExit);
            if (t >= lodPromoteT) {
                uint nextLod = max(lod + 1u, voxelDesiredLodDithered(t, coneSpread, coneFactor));
                lod = voxelFindContainingLodDithered(origin + dir * (t + 1e-4), nextLod, uBox);
                continue;
            }
        }

        float3 pLocal = (origin + dir * (t + 1e-4) - lvMin) * lv.invBrickSize;
        int3 bc = clamp(int3(floor(pLocal)), int3(0), int3(VOXEL_GRID_X - 1u, VOXEL_GRID_Y - 1u, VOXEL_GRID_Z - 1u));
        float3 tMaxB = voxelBoundaryT(origin, lvMin + float3(bc + stepPos) * lv.brickSize, dir, invDir);

        for (int iter = 0; iter < 160; ++iter) {
            int3 wb = lv.originBrick + bc;

            // 1. Macro 4x4x4 brick skip (align to world brick wb so non-multiple-of-4 originBrick is exact)
            if (!voxelMacroOccupied(lod, wb)) {
                int3 wbBound = int3(
                    step.x > 0 ? ((wb.x | 3) + 1) : (wb.x & ~3),
                    step.y > 0 ? ((wb.y | 3) + 1) : (wb.y & ~3),
                    step.z > 0 ? ((wb.z | 3) + 1) : (wb.z & ~3)
                );
                int3 bound = clamp(wbBound - lv.originBrick, int3(0),
                                   int3(int(VOXEL_GRID_X), int(VOXEL_GRID_Y), int(VOXEL_GRID_Z)));
                float3 tb = voxelBoundaryT(origin, lvMin + float3(bound) * lv.brickSize, dir, invDir);
                uint a = (tb.x <= tb.y && tb.x <= tb.z) ? 0u : (tb.y <= tb.z ? 1u : 2u);
                float tJump = a == 0u ? tb.x : (a == 1u ? tb.y : tb.z);
                if (tJump >= tEnd) return res;
                t = tJump;
                int sa = a == 0u ? step.x : (a == 1u ? step.y : step.z);
                face = a * 2u + (sa > 0 ? 1u : 0u);
                if (t >= lodPromoteT) {
                    if (useDither && t > lodPromoteT) t = lodPromoteT;
                    uint nextLod = max(lod + 1u, useDither ? voxelDesiredLodDithered(t, coneSpread, coneFactor)
                                                           : voxelDesiredLod(t, coneSpread));
                    lod = useDither ? voxelFindContainingLodDithered(origin + dir * (t + 1e-4), nextLod, uBox)
                                    : voxelFindContainingLod(origin + dir * (t + 1e-4), nextLod);
                    promoted = true;
                    break;
                }
                float3 np = (origin + dir * (t + 1e-5) - lvMin) * lv.invBrickSize;
                bc = clamp(int3(floor(np)), int3(0), int3(VOXEL_GRID_X - 1u, VOXEL_GRID_Y - 1u, VOXEL_GRID_Z - 1u));
                int nextB = sa > 0 ? (a == 0u ? bound.x : (a == 1u ? bound.y : bound.z))
                                   : ((a == 0u ? bound.x : (a == 1u ? bound.y : bound.z)) - 1);
                if (a == 0u) bc.x = nextB; else if (a == 1u) bc.y = nextB; else bc.z = nextB;
                if (bc.x < 0 || bc.x >= int(VOXEL_GRID_X) ||
                    bc.y < 0 || bc.y >= int(VOXEL_GRID_Y) ||
                    bc.z < 0 || bc.z >= int(VOXEL_GRID_Z)) {
                    lod = useDither ? voxelFindContainingLodDithered(origin + dir * (t + 1e-4), lod + 1u, uBox)
                                    : voxelFindContainingLod(origin + dir * (t + 1e-4), lod + 1u);
                    promoted = true;
                    break;
                }
                tMaxB = voxelBoundaryT(origin, lvMin + float3(bc + stepPos) * lv.brickSize, dir, invDir);
                continue;
            }

            // 2. Determine brick exit axis & time
            uint nextAxis = (tMaxB.x <= tMaxB.y && tMaxB.x <= tMaxB.z) ? 0u : (tMaxB.y <= tMaxB.z ? 1u : 2u);
            float tNext = nextAxis == 0u ? tMaxB.x : (nextAxis == 1u ? tMaxB.y : tMaxB.z);
            float tBrickExit = min(tNext, tEnd);

            uint entry = voxelDirectory[lv.dirOffset + voxelToroidalDirIndex(wb)];
            if (entry != 0u) {
                if ((entry & VOXEL_SOLID_BIT) != 0u) {
                    res.distance = t;
                    res.face = face;
                    res.material = entry & 0x7fffu;
                    res.lod = lod;
                    return res;
                }
                float3 brickOrigin = lvMin + float3(bc) * lv.brickSize;
                float hitT;
                uint hitFace, hitMat;
                if (voxelTraceBrick(entry - 1u, brickOrigin, lv.voxelSize,
                                    origin, dir, invDir, step, t, tBrickExit, face, visibilityOnly,
                                    hitT, hitFace, hitMat) && hitT < lodPromoteT) {
                    res.distance = hitT;
                    res.face = hitFace;
                    res.material = hitMat;
                    res.lod = lod;
                    return res;
                }
            }

            // 3. Step to next brick
            t = tNext;
            if (t >= tEnd) return res;
            if (nextAxis == 0u) {
                tMaxB.x += tDelta.x;
                bc.x += step.x;
                face = step.x > 0 ? 1u : 0u;
            } else if (nextAxis == 1u) {
                tMaxB.y += tDelta.y;
                bc.y += step.y;
                face = 2u + (step.y > 0 ? 1u : 0u);
            } else {
                tMaxB.z += tDelta.z;
                bc.z += step.z;
                face = 4u + (step.z > 0 ? 1u : 0u);
            }

            if (t >= lodPromoteT ||
                bc.x < 0 || bc.x >= int(VOXEL_GRID_X) ||
                bc.y < 0 || bc.y >= int(VOXEL_GRID_Y) ||
                bc.z < 0 || bc.z >= int(VOXEL_GRID_Z)) {
                if (useDither && t > lodPromoteT) t = lodPromoteT;
                uint nextLod = t >= lodPromoteT ? max(lod + 1u, useDither ? voxelDesiredLodDithered(t, coneSpread, coneFactor)
                                                                          : voxelDesiredLod(t, coneSpread))
                                                : (lod + 1u);
                lod = useDither ? voxelFindContainingLodDithered(origin + dir * (t + 1e-4), nextLod, uBox)
                                : voxelFindContainingLod(origin + dir * (t + 1e-4), nextLod);
                promoted = true;
                break;
            }
        }
        if (!promoted) break;
    }
    return res;
}

VoxelHit voxelTracePrimary(float3 origin, float3 dir, float tMin, float tMax, uint minLod = 0u, float lodDither = -1.0) {
    return voxelTrace(origin, dir, tMin, tMax, voxelUniforms.pixelAngle * voxelUniforms.lodScale, false, minLod, lodDither);
}


#ifndef VERA_VOXEL_VERIFY_ONLY
struct VoxelHorizonHit {
    float distance;
    float3 normal;
    uint material;
    uint ring;
};

uint voxelPackOct16(float3 n) {
    float invL1 = 1.0 / max(abs(n.x) + abs(n.y) + abs(n.z), 1e-6);
    float2 p = n.xz * invL1;
    if (n.y < 0.0) {
        float2 s = float2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
        p = (1.0 - abs(p.yx)) * s;
    }
    uint ux = uint(clamp(round((p.x * 0.5 + 0.5) * 255.0), 0.0, 255.0));
    uint uz = uint(clamp(round((p.y * 0.5 + 0.5) * 255.0), 0.0, 255.0));
    return ux | (uz << 8);
}

float3 voxelUnpackOct16(uint bits) {
    float2 p = float2(float(bits & 255u), float((bits >> 8) & 255u)) * (2.0 / 255.0) - 1.0;
    float3 n = float3(p.x, 1.0 - abs(p.x) - abs(p.y), p.y);
    if (n.y < 0.0) {
        float2 s = float2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
        float2 folded = (1.0 - abs(n.zx)) * s;
        n.x = folded.x;
        n.z = folded.y;
    }
    return normalize(n);
}

uint4 packVoxelHorizonSurface(float3 worldPos, float3 normal, uint material, uint ring) {
    uint oct16 = voxelPackOct16(normal);
    return uint4(asuint(worldPos.x), asuint(worldPos.y), asuint(worldPos.z),
                 (oct16 << 16) | ((ring & 15u) << 8) | (material & 255u));
}

float voxelHorizonUnpackHeight(uint word) {
    return float(int(word << 16) >> 16) * (1.0 / 32.0);
}

uint voxelHorizonToroidalIdx(int2 wc) {
    uint tx = uint(wc.x) & (VOXEL_HORIZON_SIZE - 1u);
    uint tz = uint(wc.y) & (VOXEL_HORIZON_SIZE - 1u);
    return (tz << 8) | tx;
}

uint voxelHorizonFetchWord(uint ring, int2 wc) {
    return voxelHorizonBase[voxelUniforms.horizonRings[ring].baseOffset + voxelHorizonToroidalIdx(wc)];
}

uint voxelHorizonMipOffset(uint mip) {
    static const uint offsets[6] = {0u, 16384u, 20480u, 21504u, 21760u, 21824u};
    return offsets[clamp(mip - 1u, 0u, 5u)];
}

uint voxelHorizonSelectRing(float2 xz) {
    [unroll] for (uint r = 0u; r < VOXEL_HORIZON_RINGS; ++r) {
        VoxelHorizonRing rg = voxelUniforms.horizonRings[r];
        float2 center = rg.originRelXZ + float(VOXEL_HORIZON_SIZE / 2u) * rg.cellSize;
        float2 d = abs(xz - center);
        if (max(d.x, d.y) < rg.halfExtent)
            return r;
    }
    return VOXEL_HORIZON_RINGS;
}

float voxelHorizonSampleHeight(uint ring, float2 xz, out uint outMat) {
    VoxelHorizonRing rg = voxelUniforms.horizonRings[ring];
    float2 f = (xz - rg.originRelXZ) * rg.invCellSize;
    f = clamp(f, float2(0.0), float2(float(VOXEL_HORIZON_SIZE - 2) + 0.999));
    int2 c = int2(floor(f));
    float2 uv = f - float2(c);
    int2 wc = rg.originCell + c;
    uint w00 = voxelHorizonFetchWord(ring, wc);
    uint w10 = voxelHorizonFetchWord(ring, wc + int2(1, 0));
    uint w01 = voxelHorizonFetchWord(ring, wc + int2(0, 1));
    uint w11 = voxelHorizonFetchWord(ring, wc + int2(1, 1));
    float h00 = voxelHorizonUnpackHeight(w00);
    float h10 = voxelHorizonUnpackHeight(w10);
    float h01 = voxelHorizonUnpackHeight(w01);
    float h11 = voxelHorizonUnpackHeight(w11);
    uint nearW = (uv.x < 0.5) ? ((uv.y < 0.5) ? w00 : w01) : ((uv.y < 0.5) ? w10 : w11);
    outMat = (nearW >> 16) & 255u;
    return lerp(lerp(h00, h10, uv.x), lerp(h01, h11, uv.x), uv.y);
}

float3 voxelHorizonComputeNormal(uint ring, float2 xz, uint mat) {
    if (mat == 20u)
        return float3(0.0, 1.0, 0.0);
    VoxelHorizonRing rg = voxelUniforms.horizonRings[ring];
    float eps = rg.cellSize * 0.5;
    uint mDummy;
    float hL = voxelHorizonSampleHeight(ring, xz - float2(eps, 0.0), mDummy);
    float hR = voxelHorizonSampleHeight(ring, xz + float2(eps, 0.0), mDummy);
    float hD = voxelHorizonSampleHeight(ring, xz - float2(0.0, eps), mDummy);
    float hU = voxelHorizonSampleHeight(ring, xz + float2(0.0, eps), mDummy);
    return normalize(float3(hL - hR, 2.0 * eps, hD - hU));
}

VoxelHorizonHit voxelTraceHorizon(float3 origin, float3 dir, float tMin, float tMax) {
    VoxelHorizonHit miss;
    miss.distance = -1.0;
    miss.normal = float3(0.0, 1.0, 0.0);
    miss.material = 0u;
    miss.ring = 0u;

    if (voxelUniforms.horizonEnabled == 0u || tMin >= tMax)
        return miss;

    float originY = voxelUniforms.originY;
    float maxHRel = voxelUniforms.horizonMaxHeight - originY;
    float t = tMin;
    float yStart = origin.y + dir.y * t;
    if (yStart > maxHRel) {
        if (dir.y >= -1e-6)
            return miss; // Above all terrain and heading up/flat -> instant sky!
        t = max(t, (maxHRel - origin.y) / dir.y);
        if (t >= tMax)
            return miss;
    }

    float2 invDirXZ = float2(
        abs(dir.x) < 1e-7 ? 0.0 : (1.0 / dir.x),
        abs(dir.z) < 1e-7 ? 0.0 : (1.0 / dir.z)
    );

    uint mip = 3u;
    uint prevRing = 99u;

    for (uint iter = 0u; iter < 160u; ++iter) {
        if (t >= tMax)
            break;
        float3 p = origin + dir * t;
        if (p.y > maxHRel && dir.y >= 0.0)
            break;

        uint r = voxelHorizonSelectRing(p.xz);
        if (r >= VOXEL_HORIZON_RINGS)
            break;
        if (r != prevRing) {
            mip = 3u;
            prevRing = r;
        }

        VoxelHorizonRing rg = voxelUniforms.horizonRings[r];
        float s = rg.cellSize;
        float2 f = (p.xz - rg.originRelXZ) * rg.invCellSize;
        int2 c = clamp(int2(floor(f)), int2(0), int2(int(VOXEL_HORIZON_SIZE) - 2));

        uint mipCells = 1u << mip;
        int2 mc = c >> int(mip);
        float2 cellMin = rg.originRelXZ + float2(mc << int(mip)) * s;
        float2 cellMax = cellMin + float(mipCells) * s;

        float tx = (dir.x > 1e-7) ? ((cellMax.x - origin.x) * invDirXZ.x)
                 : ((dir.x < -1e-7) ? ((cellMin.x - origin.x) * invDirXZ.x) : 1e30);
        float tz = (dir.z > 1e-7) ? ((cellMax.y - origin.z) * invDirXZ.y)
                 : ((dir.z < -1e-7) ? ((cellMin.y - origin.z) * invDirXZ.y) : 1e30);
        float tExit = min(min(tx, tz), tMax);
        float tNext = max(tExit, t + max(1e-3, s * 1e-4));

        float y0 = origin.y + dir.y * t + originY;
        float y1 = origin.y + dir.y * tNext + originY;
        float yMin = min(y0, y1);

        if (mip > 0u) {
            uint dim = VOXEL_HORIZON_SIZE >> mip;
            float maxH = voxelHorizonMips[rg.mipOffset + voxelHorizonMipOffset(mip) + uint(mc.y) * dim + uint(mc.x)];
            if (yMin > maxH) {
                t = tNext + max(1e-3, s * 2e-4);
                mip = min(mip + 1u, 5u);
            } else {
                mip -= 1u;
            }
        } else {
            int2 wc = rg.originCell + c;
            uint w00 = voxelHorizonFetchWord(r, wc);
            uint w10 = voxelHorizonFetchWord(r, wc + int2(1, 0));
            uint w01 = voxelHorizonFetchWord(r, wc + int2(0, 1));
            uint w11 = voxelHorizonFetchWord(r, wc + int2(1, 1));
            float h00 = voxelHorizonUnpackHeight(w00);
            float h10 = voxelHorizonUnpackHeight(w10);
            float h01 = voxelHorizonUnpackHeight(w01);
            float h11 = voxelHorizonUnpackHeight(w11);
            float cellMaxH = max(max(h00, h10), max(h01, h11));
            if (yMin > cellMaxH) {
                t = tNext + max(1e-3, s * 2e-4);
                mip = 1u;
                continue;
            }

            float2 uv0 = saturate((p.xz - cellMin) * rg.invCellSize);
            float f0 = y0 - lerp(lerp(h00, h10, uv0.x), lerp(h01, h11, uv0.x), uv0.y);
            if (f0 <= 0.0) {
                uint nearW = (uv0.x < 0.5) ? ((uv0.y < 0.5) ? w00 : w01) : ((uv0.y < 0.5) ? w10 : w11);
                uint mat = (nearW >> 16) & 255u;
                VoxelHorizonHit h;
                h.distance = t;
                h.material = mat;
                h.ring = r;
                h.normal = voxelHorizonComputeNormal(r, p.xz, mat);
                return h;
            }

            float tMid = 0.5 * (t + tNext);
            float3 pMid = origin + dir * tMid;
            float2 uvM = saturate((pMid.xz - cellMin) * rg.invCellSize);
            float fM = (pMid.y + originY) - lerp(lerp(h00, h10, uvM.x), lerp(h01, h11, uvM.x), uvM.y);

            float3 p1 = origin + dir * tNext;
            float2 uv1 = saturate((p1.xz - cellMin) * rg.invCellSize);
            float f1 = (p1.y + originY) - lerp(lerp(h00, h10, uv1.x), lerp(h01, h11, uv1.x), uv1.y);

            if (fM <= 0.0 || f1 <= 0.0) {
                float ta = (fM <= 0.0) ? t : tMid;
                float tb = (fM <= 0.0) ? tMid : tNext;
                [unroll] for (uint b = 0u; b < 5u; ++b) {
                    float tc = 0.5 * (ta + tb);
                    float3 pc = origin + dir * tc;
                    float2 uvc = saturate((pc.xz - cellMin) * rg.invCellSize);
                    float fc = (pc.y + originY) - lerp(lerp(h00, h10, uvc.x), lerp(h01, h11, uvc.x), uvc.y);
                    if (fc <= 0.0) tb = tc; else ta = tc;
                }
                float tHit = 0.5 * (ta + tb);
                float3 pHit = origin + dir * tHit;
                float2 uvH = saturate((pHit.xz - cellMin) * rg.invCellSize);
                uint nearW = (uvH.x < 0.5) ? ((uvH.y < 0.5) ? w00 : w01) : ((uvH.y < 0.5) ? w10 : w11);
                uint mat = (nearW >> 16) & 255u;
                VoxelHorizonHit h;
                h.distance = tHit;
                h.material = mat;
                h.ring = r;
                h.normal = voxelHorizonComputeNormal(r, pHit.xz, mat);
                return h;
            }

            t = tNext + max(1e-3, s * 2e-4);
        }
    }
    return miss;
}

float voxelHorizonSunShadow(float3 hitPos, float3 sunDir, uint startRing) {
    if (sunDir.y <= 0.01)
        return 0.0;
    float baseStep = max(12.0, voxelUniforms.horizonRings[min(startRing, VOXEL_HORIZON_RINGS - 1u)].cellSize * 1.5);
    float vis = 1.0;
    float t = baseStep;
    [unroll] for (uint i = 0u; i < 10u; ++i) {
        float3 sp = hitPos + sunDir * t;
        float spWorldY = sp.y + voxelUniforms.originY;
        if (spWorldY > voxelUniforms.horizonMaxHeight)
            break;
        uint r = voxelHorizonSelectRing(sp.xz);
        if (r >= VOXEL_HORIZON_RINGS)
            break;
        uint mDummy;
        float h = voxelHorizonSampleHeight(r, sp.xz, mDummy);
        float diff = spWorldY - h;
        vis = min(vis, saturate(0.5 + diff / max(t * 0.08, 1.0)));
        if (vis <= 0.02)
            return 0.0;
        t *= 1.65;
    }
    return vis;
}

float voxelL4SkirtBlend(float3 worldPos) {
    if (!voxelLodFadeEnabled() || voxelUniforms.horizonEnabled == 0u)
        return 0.0;
    VoxelLevelInfo outer = voxelUniforms.levels[voxelUniforms.numLevels - 1u];
    float2 outerMinXZ = outer.originRel.xz;
    float2 outerMaxXZ = outerMinXZ + float2(VOXEL_GRID_X, VOXEL_GRID_Z) * outer.brickSize;
    float2 dEdge = min(worldPos.xz - outerMinXZ, outerMaxXZ - worldPos.xz);
    float edgeDist = min(dEdge.x, dEdge.y);
    return smoothstep(VOXEL_L4_SHADE_SKIRT, 0.0, edgeDist);
}

float3 voxelHorizonSampleColor(uint ring, float2 xz, float3 n, uint mat) {
    VoxelHorizonRing rg = voxelUniforms.horizonRings[ring];
    float2 f = (xz - rg.originRelXZ) * rg.invCellSize;
    f = clamp(f, float2(0.0), float2(float(VOXEL_HORIZON_SIZE - 2) + 0.999));
    int2 c = int2(floor(f));
    float2 uv = f - float2(c);
    int2 wc = rg.originCell + c;
    uint m00 = min((voxelHorizonFetchWord(ring, wc) >> 16) & 255u, 23u);
    uint m10 = min((voxelHorizonFetchWord(ring, wc + int2(1, 0)) >> 16) & 255u, 23u);
    uint m01 = min((voxelHorizonFetchWord(ring, wc + int2(0, 1)) >> 16) & 255u, 23u);
    uint m11 = min((voxelHorizonFetchWord(ring, wc + int2(1, 1)) >> 16) & 255u, 23u);

    float3 c00 = voxelPalette[m00].baseRough.rgb;
    float3 c10 = voxelPalette[m10].baseRough.rgb;
    float3 c01 = voxelPalette[m01].baseRough.rgb;
    float3 c11 = voxelPalette[m11].baseRough.rgb;
    float3 baseColor = lerp(lerp(c00, c10, uv.x), lerp(c01, c11, uv.x), uv.y);

    if (mat != 20u) {
        float cliff = smoothstep(0.55, 0.85, 1.0 - n.y);
        baseColor = lerp(baseColor, voxelPalette[4].baseRough.rgb, cliff * 0.65);
    }
    return baseColor;
}
#endif

#endif // VERA_VOXELS_INCLUDED
