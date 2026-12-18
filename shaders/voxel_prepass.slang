#define VERA_VOXELS 1
#define VERA_VOXEL_PRIMARY_PASS 1
#include "scene.slang"
#include "voxel_trace.slang"

[[vk::binding(45,0)]] RWTexture2D<float> voxelPrepassOut;

[shader("compute")]
[numthreads(8, 8, 1)]
void csFull(uint3 id : SV_DispatchThreadID) {
    uint2 fullRes = camera.controls.zw;
    uint2 preRes = (fullRes + 3u) >> 2;
    if (id.x >= preRes.x || id.y >= preRes.y) return;

    float2 fRes = float2(fullRes);
    float2 centerPx = min(float2(id.xy * 4u) + 2.0, fRes - 0.5);
    float2 ndc = centerPx * (2.0 / fRes) - 1.0;
    float4 farClip = mul(scene.inverseVP, float4(ndc, 1.0, 1.0));
    float3 origin = camera.eyeTime.xyz;
    float3 dir = normalize(farClip.xyz / farClip.w - origin);

    float3 invDir = voxelSafeInvDir(dir);
    int3 step = int3(dir.x >= 0.0 ? 1 : -1, dir.y >= 0.0 ? 1 : -1, dir.z >= 0.0 ? 1 : -1);
    int3 stepPos = max(step, int3(0));

    VoxelLevelInfo outer = voxelUniforms.levels[voxelUniforms.numLevels - 1u];
    float3 outerMin = float3(outer.originBrick) * outer.brickSize;
    float3 outerMax = outerMin + float3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * outer.brickSize;
    float tOuter0, tOuter1;
    uint outerFace;
    if (!voxelIntersectAABB(origin, dir, invDir, outerMin, outerMax, tOuter0, tOuter1, outerFace)) {
        voxelPrepassOut[id.xy] = voxelUniforms.farPlane;
        return;
    }

    float t = max(0.06, tOuter0);
    float tEnd = min(voxelUniforms.farPlane, tOuter1);
    if (t >= tEnd) {
        voxelPrepassOut[id.xy] = voxelUniforms.farPlane;
        return;
    }

    const bool fade = voxelLodFadeEnabled();
    float coneSpread = voxelUniforms.pixelAngle * voxelUniforms.lodScale;
    uint lod = voxelFindContainingLod(origin + dir * (t + 1e-4), voxelDesiredLod(t, coneSpread));

    for (int lodIter = 0; lodIter < 8 && lod < voxelUniforms.numLevels && t < tEnd; ++lodIter) {
        bool promoted = false;
        VoxelLevelInfo lv = voxelUniforms.levels[lod];
        float3 lvMin = float3(lv.originBrick) * lv.brickSize;
        float3 tDelta = voxelDeltaT(lv.brickSize, dir, invDir);
        const bool hasNextLod = (lod + 1u < voxelUniforms.numLevels);
        float lodPromoteT = (coneSpread > 0.0 && hasNextLod)
                            ? (lv.voxelSize * 2.0 / coneSpread) : 1e30;
        float lodPromoteMinT = (fade && coneSpread > 0.0 && hasNextLod)
                               ? (lodPromoteT * (1.0 - VOXEL_LOD_CONE_BAND)) : 1e30;

        float3 pLocal = (origin + dir * (t + 1e-4) - lvMin) * lv.invBrickSize;
        int3 bc = clamp(int3(floor(pLocal)), int3(0),
                        int3(int(VOXEL_GRID_X) - 1, int(VOXEL_GRID_Y) - 1, int(VOXEL_GRID_Z) - 1));
        float3 tMaxB = voxelBoundaryT(origin, lvMin + float3(bc + stepPos) * lv.brickSize, dir, invDir);

        for (int iter = 0; iter < 160; ++iter) {
            int3 wb = lv.originBrick + bc;

            const bool inBoxSkirt = fade && hasNextLod && (
                bc.x < int(VOXEL_BOX_SKIRT_XZ) || bc.x >= int(VOXEL_GRID_X) - int(VOXEL_BOX_SKIRT_XZ) ||
                bc.y < int(VOXEL_BOX_SKIRT_Y)  || bc.y >= int(VOXEL_GRID_Y) - int(VOXEL_BOX_SKIRT_Y) ||
                bc.z < int(VOXEL_BOX_SKIRT_XZ) || bc.z >= int(VOXEL_GRID_Z) - int(VOXEL_BOX_SKIRT_XZ));

            // 1. Macro 4x4x4 brick skip (align to world brick wb so non-multiple-of-4 originBrick is exact).
            // When LOD fade is active inside a transition zone, also require lod+1's macro cell to be empty
            // so the prepass remains a guaranteed lower bound for pixels that dither early into lod+1.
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

                bool canSkip = true;
                if (fade && hasNextLod && (inBoxSkirt || tJump >= lodPromoteMinT)) {
                    if (voxelMacroOccupied(lod + 1u, wb >> 1))
                        canSkip = false;
                }

                if (canSkip) {
                    if (tJump >= tEnd) {
                        voxelPrepassOut[id.xy] = voxelUniforms.farPlane;
                        return;
                    }
                    t = tJump;
                    if (t >= lodPromoteT) {
                        lod = voxelFindContainingLod(origin + dir * (t + 1e-4), max(lod + 1u, voxelDesiredLod(t, coneSpread)));
                        promoted = true;
                        break;
                    }
                    int sa = a == 0u ? step.x : (a == 1u ? step.y : step.z);
                    float3 np = (origin + dir * (t + 1e-5) - lvMin) * lv.invBrickSize;
                    bc = clamp(int3(floor(np)), int3(0),
                               int3(int(VOXEL_GRID_X) - 1, int(VOXEL_GRID_Y) - 1, int(VOXEL_GRID_Z) - 1));
                    int nextB = sa > 0 ? (a == 0u ? bound.x : (a == 1u ? bound.y : bound.z))
                                       : ((a == 0u ? bound.x : (a == 1u ? bound.y : bound.z)) - 1);
                    if (a == 0u) bc.x = nextB; else if (a == 1u) bc.y = nextB; else bc.z = nextB;
                    if (bc.x < 0 || bc.x >= int(VOXEL_GRID_X) ||
                        bc.y < 0 || bc.y >= int(VOXEL_GRID_Y) ||
                        bc.z < 0 || bc.z >= int(VOXEL_GRID_Z)) {
                        lod = voxelFindContainingLod(origin + dir * (t + 1e-4), lod + 1u);
                        promoted = true;
                        break;
                    }
                    tMaxB = voxelBoundaryT(origin, lvMin + float3(bc + stepPos) * lv.brickSize, dir, invDir);
                    continue;
                }
            }

            // 2. Check brick occupancy (stop before entering any non-empty brick in lod, or lod+1 in transition zone)
            const bool inTransition = fade && hasNextLod && (inBoxSkirt || t >= lodPromoteMinT);
            uint entry = voxelDirectory[lv.dirOffset + voxelToroidalDirIndex(wb)];
            if (entry != 0u) {
                float backoff = inTransition ? (1.5 * voxelUniforms.levels[lod + 1u].brickSize) : (1.5 * lv.brickSize);
                voxelPrepassOut[id.xy] = max(0.06, t - backoff);
                return;
            }
            if (inTransition) {
                VoxelLevelInfo lvNext = voxelUniforms.levels[lod + 1u];
                int3 wbNext = wb >> 1;
                int3 bcNext = wbNext - lvNext.originBrick;
                if (all(bcNext >= int3(0)) &&
                    all(bcNext < int3(int(VOXEL_GRID_X), int(VOXEL_GRID_Y), int(VOXEL_GRID_Z)))) {
                    if (voxelDirectory[lvNext.dirOffset + voxelToroidalDirIndex(wbNext)] != 0u) {
                        voxelPrepassOut[id.xy] = max(0.06, t - 1.5 * lvNext.brickSize);
                        return;
                    }
                }
            }

            // 3. Step to next brick
            uint nextAxis = (tMaxB.x <= tMaxB.y && tMaxB.x <= tMaxB.z) ? 0u : (tMaxB.y <= tMaxB.z ? 1u : 2u);
            float tNext = nextAxis == 0u ? tMaxB.x : (nextAxis == 1u ? tMaxB.y : tMaxB.z);
            t = tNext;
            if (t >= tEnd) {
                voxelPrepassOut[id.xy] = voxelUniforms.farPlane;
                return;
            }
            if (nextAxis == 0u) {
                tMaxB.x += tDelta.x;
                bc.x += step.x;
            } else if (nextAxis == 1u) {
                tMaxB.y += tDelta.y;
                bc.y += step.y;
            } else {
                tMaxB.z += tDelta.z;
                bc.z += step.z;
            }

            if (t >= lodPromoteT ||
                bc.x < 0 || bc.x >= int(VOXEL_GRID_X) ||
                bc.y < 0 || bc.y >= int(VOXEL_GRID_Y) ||
                bc.z < 0 || bc.z >= int(VOXEL_GRID_Z)) {
                uint nextLod = t >= lodPromoteT ? max(lod + 1u, voxelDesiredLod(t, coneSpread)) : (lod + 1u);
                lod = voxelFindContainingLod(origin + dir * (t + 1e-4), nextLod);
                promoted = true;
                break;
            }
        }
        if (!promoted) {
            voxelPrepassOut[id.xy] = max(0.06, t - 1.5 * lv.brickSize);
            return;
        }
    }

    voxelPrepassOut[id.xy] = voxelUniforms.farPlane;
}
