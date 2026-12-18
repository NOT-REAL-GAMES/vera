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

[shader("fragment")]
VoxelPrimaryOut fsVoxelPrimary(float4 coord : SV_Position) {
    VoxelPrimaryOut o;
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
            o.visibility = 0xffffffffu;
            o.surface = uint4(0u, 0u, 0u, 0u);
            o.depth = 1.0;
            return o;
        }
    }

    float2 ndc = coord.xy * (2.0 / float2(camera.controls.zw)) - 1.0;
    float4 farClip = mul(scene.inverseVP, float4(ndc, 1.0, 1.0));
    float3 farWorld = farClip.xyz / farClip.w;
    float3 origin = camera.eyeTime.xyz;
    float3 dir = normalize(farWorld - origin);

    uint minLod = (tStart > 0.06) ? voxelFindContainingLod(origin + dir * 0.0601, 0u) : 0u;
    VoxelHit hit = voxelTracePrimary(origin, dir, tStart, voxelUniforms.farPlane, minLod);
    if (hit.distance < 0.0) {
        o.visibility = 0xffffffffu;
        o.surface = uint4(0u, 0u, 0u, 0u);
        o.depth = 1.0;
        return o;
    }

    float3 hitPos = origin + dir * hit.distance;
    float4 clip = mul(camera.viewProjection, float4(hitPos, 1.0));
    o.visibility = VOXEL_VISIBILITY_ID;
    o.surface = packVoxelSurface(hitPos, hit.face, hit.material, hit.lod);
    o.depth = saturate(clip.z / clip.w);
    return o;
}
