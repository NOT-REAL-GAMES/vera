// Visibility needs only the first accepted blocker. Specialize the query
// flags and avoid materializing a closest-hit payload, even for cutouts.
bool occludedGI(float3 origin, float3 dir, float limit) {
#if !VERA_COMPACT_HITS && !VERA_VOXELS_ONLY
    // The raw mesh hit path also applies the mesh's alpha coverage.
    return traceScene(origin,dir,limit,true,0).distance >= 0;
#elif VERA_VOXELS_ONLY
    return voxelTrace(origin, dir, 0.001, max(0.002, limit), 0.004, true).distance >= 0.0;
#else
    RayDesc ray = {origin,0.001,dir,max(0.002,limit)};
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(world,RAY_FLAG_NONE,0xff,ray);
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint prim = candidateSource(q);
        if (compactCoverage(prim,q.CandidateTriangleBarycentrics())) return true;
    }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
#endif
}

// A randomized lattice rotation advances in fixed point, avoiding loss
// of precision on long runs. Each pixel gets independent within-stratum
// jitter. Each 2x2 quad covers all four azimuth and radial strata.
float3 packetCosine(float3 n, float3 t, uint2 base, uint2 pixel, uint stratum, uint effect) {
    uint k = pixelSeed(base) ^ (0xb5026f5du*effect);
    uint2 rot = uint2(hash32(k),hash32(k^0xa23da21du));
    rot += camera.controls.y*uint2(0xc13fa9a9u,0x91e10da5u);
    uint h = pixelSeed(pixel)+effect*311u+camera.controls.y*337u;
    uint2 jitter = uint2(hash32(h),hash32(h+1u));
    uint2 bits = rot+(uint2(stratum*3u,stratum)<<30u)+(jitter>>5u);
    float2 u = float2(bits>>8u)*(1.0/16777216.0);
    float phi = 6.28318530718*u.y;
    return sqrt(u.x)*(cos(phi)*t+sin(phi)*cross(n,t))+sqrt(1.0-u.x)*n;
}
