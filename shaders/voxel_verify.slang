#define VERA_VOXELS 1
#define VERA_VOXEL_PRIMARY_PASS 1
#define VERA_VOXEL_VERIFY_ONLY 1
#include "voxel_trace.slang"

struct VerifyRay {
    float4 originTMin; // xyz = origin, w = tMin
    float4 dirTMax;    // xyz = dir, w = tMax
    float4 params;     // x = coneSpread, y = visibilityOnly
};

struct VerifyResult {
    float4 posDist;    // xyz = hitPos, w = distance (< 0 on miss)
    uint4 meta;        // x = hit(0/1), y = face, z = material, w = lod
};

[[vk::binding(0,0)]] StructuredBuffer<VerifyRay> rays;
[[vk::binding(1,0)]] RWStructuredBuffer<VerifyResult> results;

struct VerifyPC {
    uint count;
};
[[vk::push_constant]] ConstantBuffer<VerifyPC> pc;

[shader("compute")]
[numthreads(64, 1, 1)]
void csVoxelVerify(uint3 tid : SV_DispatchThreadID) {
    uint i = tid.x;
    if (i >= pc.count) return;
    VerifyRay r = rays[i];
    VoxelHit h = voxelTrace(r.originTMin.xyz, r.dirTMax.xyz, r.originTMin.w, r.dirTMax.w,
                            r.params.x, r.params.y > 0.5);
    VerifyResult outR;
    if (h.distance >= 0.0) {
        outR.posDist = float4(r.originTMin.xyz + r.dirTMax.xyz * h.distance, h.distance);
        outR.meta = uint4(1u, h.face, h.material, h.lod);
    } else {
        outR.posDist = float4(0.0, 0.0, 0.0, -1.0);
        outR.meta = uint4(0u, 0u, 0u, 0u);
    }
    results[i] = outR;
}
