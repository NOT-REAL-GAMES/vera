// Intersect a refracted direction with the opaque depth buffer. The main view
// and samples have positive-height Vulkan viewports and [0,1] clip depth.
float3 refractedView(float3 p, float3 d, out float travel) {
    travel = 0.1;
#if VERA_REFRACTION
    float4 start = mul(camera.viewProjection,float4(p,1));
    float4 stepClip = mul(camera.viewProjection,float4(d,0));
    float last = 0, dist = 0.01;
    [loop] for (int i=0; i<22; ++i) {
        float4 q = start + stepClip*dist;
        if (q.w <= 0 || q.z < 0 || q.z > q.w) break;
        float2 uv = q.xy * (0.5/q.w) + 0.5;
        if (any(uv<0) || any(uv>1)) break;
        float depth = opaqueDepth.SampleLevel(uv,0);
        if (q.z >= depth*q.w && depth<1.0) {
            // Refine the first crossing to avoid visible bands on oblique views.
            [unroll] for (int j=0; j<3; ++j) {
                float middle = (last+dist)*0.5;
                float4 mid = start + stepClip*middle;
                float2 sampleUV = mid.xy * (0.5/max(1e-6,mid.w)) + 0.5;
                float testDepth = opaqueDepth.SampleLevel(sampleUV,0);
                if (mid.z >= testDepth*mid.w && testDepth<1.0) {
                    uv = sampleUV;
                    dist = middle;
                } else last = middle;
            }
            travel = dist;
            float3 source = opaqueColor.SampleLevel(uv,0).rgb;
            float3 screen = scene.indirect.w != 0 ? source/max(1e-5,gain(camera.extras.x)) : sceneColor(source);
            float2 margin = min(uv,1-uv);
            float weight = saturate(32.0*min(margin.x,margin.y));
            if (weight<1) return lerp(environment(p,d),screen,weight);
            return screen;
        }
        last = dist;
        dist *= 1.5;
    }
#endif
    return environment(p,d);
}

#if VERA_RT && !VERA_VOXELS_ONLY
// Ordinary visibility rays stochastically skip clear materials. An exit
// query instead needs the next boundary of the same material. Disable
// automatic opaque commits so unrelated solid objects cannot end the ray.
float glassBoundary(uint material, float3 p, float3 d, out float3 normal) {
    RayDesc ray;
    ray.Origin = p;
    ray.Direction = d;
    ray.TMin = 0.0002;
    ray.TMax = 250;
    RayQuery<RAY_FLAG_NONE> q;
    q.TraceRayInline(world,RAY_FLAG_FORCE_NON_OPAQUE,0xff,ray);
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint prim = candidateSource(q);
        uint3 tri = triangleOffsets(prim);
#if VERA_ACTORS
        if (hitMaterialFor(prim, tri) == material) q.CommitNonOpaqueTriangleHit();
#else
        if (vertices.Load(tri.x+32) == material) q.CommitNonOpaqueTriangleHit();
#endif
    }
    normal = -d;
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT) return 0;
    uint prim = committedSource(q);
    uint3 tri = triangleOffsets(prim);
    float2 b = q.CommittedTriangleBarycentrics();
#if VERA_ACTORS
    float3 n = hitNormalFor(prim, tri, b);
#else
    float3 n = (1.0-b.x-b.y)*asfloat(vertices.Load3(tri.x+12))
             + b.x*asfloat(vertices.Load3(tri.y+12)) + b.y*asfloat(vertices.Load3(tri.z+12));
#endif
    normal = safeNormal(n,-d);
    if (dot(normal,d)>0) normal = -normal;
    return q.CommittedRayT();
}
#endif

float3 exitDirection(float3 d, float3 normal, float eta) {
    float3 transmitted = refract(d,normal,eta);
    // Bound internal reflection to a single bounce.
    return dot(transmitted,transmitted)>1e-5 ? transmitted : reflect(d,normal);
}

float3 transmission(Surface s, float3 p, float3 v, uint2 pixel, uint seed) {
    float3 n = s.geometry_normal;
    float eta = s.specular_ior;
    float3 d = s.geometry_thin_walled ? -v : refract(-v,n,s.inside?eta:1.0/eta);
    if (dot(d,d)<1e-5) return environment(p,reflect(-v,n));
    float2 jitter = float2(random(seed+71u),random(seed+44u))*2.0-1.0;
    float3 offset = jitter.x*s.geometry_tangent + jitter.y*cross(n,s.geometry_tangent);
    float3 blur = offset*sq(s.specular_roughness)*0.3;
    d = safeNormal(d+blur,d);
    float path = 0;
    float3 exitNormal = 0;
#if VERA_RT && !VERA_VOXELS_ONLY
    if (!s.geometry_thin_walled && !s.inside && schedule(pixel,1,2)) {
        path = glassBoundary(s.materialId,p,d,exitNormal);
        if (path>0) {
            p += d*path;
            d = exitDirection(d,exitNormal,eta);
        }
    }
#endif
    float travel;
    float3 view = refractedView(p,d,travel);
    if (s.transmission_dispersion_scale > 0 && !s.geometry_thin_walled) {
        float spread = (eta-1.0)*s.transmission_dispersion_scale / max(1.0,s.transmission_dispersion_abbe_number);
        float redEta = max(0.001,eta-0.5*spread);
        float blueEta = max(0.001,eta+0.5*spread);
        float3 red = safeNormal(refract(-v,n,s.inside?redEta:1.0/redEta)+blur,d);
        float3 blue = safeNormal(refract(-v,n,s.inside?blueEta:1.0/blueEta)+blur,d);
        // Reuse the green ray's boundary for the other wavelengths.
        if (path>0) {
            red = exitDirection(red,exitNormal,redEta);
            blue = exitDirection(blue,exitNormal,blueEta);
        }
        float tmp;
        view.r = refractedView(p,red,tmp).r;
        view.b = refractedView(p,blue,tmp).b;
    }
    // Fallback for rasterization, unsampled pixels and open meshes.
    if (path <= 0) path = min(travel,0.1/max(0.05,abs(dot(d,n))));
    float3 trans = transmittance(s,path);
    float phase = saturate(0.5 + 0.5*s.transmission_scatter_anisotropy*dot(d,sunDirection()));
    float3 scattered = s.transmission_scatter*(sky(n)+invPi*sunlight()*phase);
    return view*trans + scattered*(1.0-trans);
}
