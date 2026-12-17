#define VERA_VOXELS 1
#define VERA_VOXEL_PRIMARY_PASS 1
#include "scene.slang"
#include "voxel_trace.slang"

struct VoxelPrimaryOut {
    uint visibility : SV_Target0;
    uint4 surface : SV_Target1;
    float depth : SV_Depth;
};

[shader("fragment")]
VoxelPrimaryOut fsVoxelPrimary(float4 coord : SV_Position) {
    VoxelPrimaryOut o;
    float2 ndc = coord.xy * (2.0 / float2(camera.controls.zw)) - 1.0;
    float4 farClip = mul(scene.inverseVP, float4(ndc, 1.0, 1.0));
    float3 farWorld = farClip.xyz / farClip.w;
    float3 origin = camera.eyeTime.xyz;
    float3 dir = normalize(farWorld - origin);

    VoxelHit hit = voxelTracePrimary(origin, dir, 0.06, voxelUniforms.farPlane);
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
