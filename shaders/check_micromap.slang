[[vk::binding(3,0)]] RaytracingAccelerationStructure scene;
[[vk::binding(4,0)]] StructuredBuffer<uint> texels;
[[vk::binding(12,0)]] RWStructuredBuffer<uint> results;
[numthreads(8,8,1)]
void checkMicromap(uint3 pix : SV_DispatchThreadID) {
    RayDesc ray;
    ray.Origin = float3((pix.x + 0.5) / 1024.,0,(pix.y+0.5)/1024.);
    ray.TMin = .001;
    ray.TMax = 2.;
    ray.Direction = float3(0,1,0);
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(scene,RAY_FLAG_NONE,255,ray);
    uint count=0;
    uint sampleAddress = ((pix.x + (pix.x >= 2048 ? 768 : 0))%1024) + pix.y * 1024;
    while (q.Proceed()) {
        ++count;
        if (texels[sampleAddress]>=0x80000000u) q.CommitNonOpaqueTriangleHit();
    }
    results[pix.x + 3072 * pix.y] = count*2 + uint(q.CommittedStatus()==COMMITTED_TRIANGLE_HIT);
}
