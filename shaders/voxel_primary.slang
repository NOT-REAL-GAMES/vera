#define VERA_VOXELS 1
#define VERA_VOXEL_PRIMARY_PASS 1
#include "scene.slang"
#include "voxel_trace.slang"

[[vk::binding(46,0)]] Texture2D<float> voxelPrepass;

struct VoxelPrimaryOut {
    uint visibility : SV_Target0;
    uint4 surface : SV_Target1;
    float depth : SV_Depth;
};

VoxelPrimaryOut emitHorizonOrSky(float3 origin, float3 dir, float tStart, float tMax) {
    VoxelPrimaryOut o;
    if (voxelUniforms.horizonEnabled != 0u && tStart < tMax) {
        VoxelHorizonHit hh = voxelTraceHorizon(origin, dir, tStart, tMax);
        if (hh.distance >= 0.0) {
            float3 hitPos = origin + dir * hh.distance;
            float4 clip = mul(camera.viewProjection, float4(hitPos, 1.0));
            o.visibility = VOXEL_HORIZON_VISIBILITY_ID;
            o.surface = packVoxelHorizonSurface(hitPos, hh.normal, hh.material, hh.ring);
            o.depth = min(0.999999, saturate(clip.z / clip.w));
            return o;
        }
    }
    o.visibility = 0xffffffffu;
    o.surface = uint4(0u, 0u, 0u, 0u);
    o.depth = 1.0;
    return o;
}

[shader("fragment")]
VoxelPrimaryOut fsVoxelPrimary(float4 coord : SV_Position) {
    float2 ndc = coord.xy * (2.0 / float2(camera.controls.zw)) - 1.0;
    float4 farClip = mul(scene.inverseVP, float4(ndc, 1.0, 1.0));
    float3 farWorld = farClip.xyz / farClip.w;
    float3 origin = camera.eyeTime.xyz;
    float3 dir = normalize(farWorld - origin);

    // Compute L4 clipmap AABB entry/exit for seamless horizon handoff
    VoxelLevelInfo outer = voxelUniforms.levels[voxelUniforms.numLevels - 1u];
    float3 outerMin = float3(outer.originBrick) * outer.brickSize;
    float3 outerMax = outerMin + float3(VOXEL_GRID_X, VOXEL_GRID_Y, VOXEL_GRID_Z) * outer.brickSize;
    float tOuter0 = 0.0, tOuter1 = 0.0;
    uint outerFace = 0u;
    bool hitsL4Box = voxelIntersectAABB(origin, dir, voxelSafeInvDir(dir), outerMin, outerMax, tOuter0, tOuter1, outerFace);

    // If camera is outside L4 and ray travels through horizon before entering L4, test that front span first
    if (voxelUniforms.horizonEnabled != 0u && hitsL4Box && tOuter0 > 0.06) {
        VoxelHorizonHit frontHit = voxelTraceHorizon(origin, dir, 0.06, min(tOuter0, voxelUniforms.horizonMaxDist));
        if (frontHit.distance >= 0.0) {
            float3 hitPos = origin + dir * frontHit.distance;
            float4 clip = mul(camera.viewProjection, float4(hitPos, 1.0));
            VoxelPrimaryOut o;
            o.visibility = VOXEL_HORIZON_VISIBILITY_ID;
            o.surface = packVoxelHorizonSurface(hitPos, frontHit.normal, frontHit.material, frontHit.ring);
            o.depth = min(0.999999, saturate(clip.z / clip.w));
            return o;
        }
    }

    float tHorizonStart = hitsL4Box ? max(0.06, tOuter1) : 0.06;

    float tStart = 0.06;
    if (voxelUniforms.levels[0].pad != 0u) {
        int2 preMax = int2((camera.controls.zw + 3u) >> 2) - 1;
        int2 tile = int2(uint2(coord.xy) >> 2);
        float tMin = voxelUniforms.farPlane;
        [unroll] for (int dy = -1; dy <= 1; ++dy) {
            int y = clamp(tile.y + dy, 0, preMax.y);
            [unroll] for (int dx = -1; dx <= 1; ++dx) {
                int x = clamp(tile.x + dx, 0, preMax.x);
                tMin = min(tMin, voxelPrepass.Load(int3(x, y, 0)));
            }
        }
        tStart = tMin;
        if (tStart >= voxelUniforms.farPlane) {
            return emitHorizonOrSky(origin, dir, tHorizonStart, voxelUniforms.horizonMaxDist);
        }
    }

    uint minLod = (tStart > 0.06) ? voxelFindContainingLod(origin + dir * 0.0601, 0u) : 0u;
    VoxelHit hit = voxelTracePrimary(origin, dir, tStart, voxelUniforms.farPlane, minLod);
    if (hit.distance < 0.0) {
        return emitHorizonOrSky(origin, dir, tHorizonStart, voxelUniforms.horizonMaxDist);
    }

    VoxelPrimaryOut o;
    float3 hitPos = origin + dir * hit.distance;
    float4 clip = mul(camera.viewProjection, float4(hitPos, 1.0));
    o.visibility = VOXEL_VISIBILITY_ID;
    o.surface = packVoxelSurface(hitPos, hit.face, hit.material, hit.lod);
    o.depth = saturate(clip.z / clip.w);
    return o;
}
