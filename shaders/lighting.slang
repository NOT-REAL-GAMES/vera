#ifndef VERA_VOXELS
#define VERA_VOXELS 0
#endif
#ifndef VERA_VOXELS_ONLY
#define VERA_VOXELS_ONLY 0
#endif
#if VERA_VOXELS
#include "voxel_trace.slang"
#endif
#ifndef VERA_POINT_LIGHTS
#define VERA_POINT_LIGHTS 0
#endif
#ifndef VERA_COMPACT_HITS
#define VERA_COMPACT_HITS 0
#endif
// Fragment shaders take point lights through VERA_GRID_LIGHTS. Both kinds of
// point-light shader pick day or night at run time.
#ifndef VERA_GRID_LIGHTS
#define VERA_GRID_LIGHTS 0
#endif
#define VERA_LIT (VERA_POINT_LIGHTS || VERA_GRID_LIGHTS)
// Instrumented builds are for counting only. Use separate timing runs.
#if VERA_OPT_COUNTERS && VERA_POINT_LIGHTS && !VERA_VOXELS_ONLY
[[vk::binding(25,0)]] RWStructuredBuffer<uint> rayTotals;
#endif
void rayCount(uint slot) {
#if VERA_OPT_COUNTERS && VERA_POINT_LIGHTS && !VERA_VOXELS_ONLY
    InterlockedAdd(rayTotals[slot],1u);
#endif
}
float3 sunDirection() {
    return normalize(float3(camera.extras.y < 0 ? -0.48 : 0.48,0.83,0.29));
}
float gain(float x) { return x == 0 ? 1 : max(0.0,x); }
#if VERA_LIT
// Point-light kernels pick their environment at run time. The local-light
// term stays negative (no route lamps): -1 is night, -2 is daylight, which
// keeps the full sun and sky and adds the point lights to them.
bool daylit() { return camera.extras.y < -1.5; }
float3 skyTint() { return daylit() ? float3(1) : float3(.45,.69,1.0); }
// Display-encoded sky behind the scene.
float3 backdrop(float3 dir) {
    return daylit() ? float3(.63,.76,.89)
                    : lerp(float3(.085,.13,.22),float3(.018,.034,.096),saturate(dir.y*1.65));
}
#endif
float3 sunlight() {
#if VERA_LIT
    return daylit() ? float3(3.2,2.92,2.56)*gain(camera.extras.z) : float3(1.3,2.1,3.5)*camera.extras.z;
#else
    return float3(3.2,2.92,2.56)*gain(camera.extras.z);
#endif
}

uint hash32(uint x) {
    x ^= x >> 16; x *= 0x7feb352d;
    x ^= x >> 15; x *= 0x846ca68b;
    return x ^ (x >> 16);
}
uint pixelSeed(uint2 pixel) { return hash32(pixel.x + pixel.y * 65537u); }
float random(uint seed) { return float(hash32(seed) >> 8) * (1.0/16777216.0); }

float3 displayColor(float3 c) {
    c = max(0.0,c*gain(camera.extras.x));
    return pow(c/(1+c),1.0/2.2);
}
float3 sceneColor(float3 encoded) {
    float3 c = pow(saturate(encoded),2.2);
    return c / (max(0.002,1.0-c)*max(1e-5,gain(camera.extras.x)));
}

float3 sky(float3 d) {
    float3 top = lerp(float3(0.64,0.73,0.84),float3(0.12,0.32,0.66),saturate(d.y));
    float3 ambient = lerp(float3(0.13,0.105,0.09),top,saturate(3.0*d.y+0.5));
#if VERA_LIT
    ambient *= skyTint();
#endif
    return ambient * gain(camera.extras.w);
}

#if VERA_VOXELS && !defined(VERA_VOXEL_PRIMARY_PASS)
float3 voxelApplyHorizonHaze(float3 hitPos, float3 lit) {
#if VERA_MIXED
    if (!scene.meshOrigin.w) return lit;
#endif
    float3 toEye = camera.eyeTime.xyz - hitPos;
    float dist = length(toEye);
    if (dist <= 480.0)
        return lit;
    float3 v = toEye / max(dist, 1e-4);
    float3 sunDir = sunDirection();
#if VERA_LIT
    float3 horizonSky = sceneColor(backdrop(-v));
#else
    float3 horizonSky = sceneColor(float3(0.63, 0.76, 0.89));
#endif
    float dFog = dist - 480.0;
    float heightAtten = exp(-max(0.0, hitPos.y + voxelUniforms.originY + 10.0) * 0.008);
    float fog = 1.0 - exp(-dFog * 0.00022 * (0.55 + 0.45 * heightAtten));
    float edgeFade = smoothstep(voxelUniforms.horizonMaxDist * 0.50, voxelUniforms.horizonMaxDist * 0.90, dist);
    fog = saturate(max(fog, edgeFade));

    float sunScatter = pow(saturate(dot(-v, sunDir)), 6.0) * (1.0 - edgeFade);
    float3 hazeColor = lerp(horizonSky, horizonSky * float3(1.08, 1.04, 0.96) + sunlight() * 0.025, sunScatter);
    return lerp(lit, hazeColor, fog);
}

void voxelApplyL4SkirtAlbedo(float3 worldPos, float3 n, uint mat, inout float3 baseColor) {
#if VERA_MIXED
    if (!(mat & terrainMaterialBit)) return;
    mat &= ~terrainMaterialBit;
#endif
    float skirt = voxelL4SkirtBlend(worldPos);
    if (skirt > 0.0) {
        float3 horColor = voxelHorizonSampleColor(0u, worldPos.xz, n, mat);
        baseColor = lerp(baseColor, horColor, skirt * 0.65);
    }
}

float3 shadeVoxelHorizonRadiance(int2 pixel) {
    uint4 rec = voxelSurface.Load(int3(pixel, 0));
    float3 hitPos = asfloat(rec.xyz);
    uint mat = rec.w & 255u;
    uint ring = min((rec.w >> 8) & 15u, VOXEL_HORIZON_RINGS - 1u);
    float3 n = voxelUnpackOct16(rec.w >> 16);

    float3 baseColor = voxelHorizonSampleColor(ring, hitPos.xz, n, mat);

    VoxelMaterial vm = voxelPalette[min(mat, 23u)];
    float3 emission = vm.emitMetal.rgb;

    float3 toEye = camera.eyeTime.xyz - hitPos;
    float dist = length(toEye);
    float3 v = toEye / max(dist, 1e-4);
    float3 sunDir = sunDirection();
    float ndl = saturate(dot(n, sunDir));
    float vis = (ndl > 0.0) ? voxelHorizonSunShadow(hitPos, sunDir, ring) : 0.0;

    float3 lit = emission + baseColor * (sky(n) + invPi * sunlight() * ndl * vis);

    // Fresnel sky reflection & sun glint on distant water (mat 20) and glacier ice (mat 10)
    if (mat == 20u || mat == 10u) {
        float nv = saturate(dot(n, v));
        float f0 = (mat == 20u) ? 0.025 : 0.04;
        float fresnel = f0 + (1.0 - f0) * pow(1.0 - nv, 5.0);
        float3 reflSky = sky(reflect(-v, n));
        lit = lerp(lit, reflSky, fresnel * 0.75);
        float3 h = normalize(sunDir + v);
        float ndh = saturate(dot(n, h));
        float specPow = (mat == 20u) ? 96.0 : 32.0;
        lit += sunlight() * (pow(ndh, specPow) * (mat == 20u ? 0.35 : 0.12) * vis);
    }

    return voxelApplyHorizonHaze(hitPos, lit);
}
#endif

float3 environment(float3 p, float3 d) {
#if VERA_PROBE && !VERA_DAY_FULL
    // Parallax correction inside an axis-aligned probe box.
    float3 delta = p - scene.probe.xyz;
    float3 lookup = d;
    if (all(abs(delta) < scene.probe.w)) {
        float3 distance = (scene.probe.w - sign(d)*delta) / max(abs(d),1e-6);
        lookup = delta + d * min(distance.x,min(distance.y,distance.z));
    }
    float4 sample = worldProbe.SampleLevel(lookup,0);
    // Probe alpha distinguishes empty directions from actual geometry.
    if (sample.a < 1.0)
        return lerp(sky(d),sceneColor(sample.rgb/max(sample.a,1e-5)),sample.a);
    return sceneColor(sample.rgb);
#else
    return sky(d);
#endif
}

float sunVisibility(float3 p) {
#if VERA_VOXELS
    return 1.0;
#elif VERA_SHADOW_MAP
    float4 clip = mul(scene.shadowVP,float4(p,1));
    float3 ndc = clip.xyz / max(clip.w,1e-5);
    float2 uv = ndc.xy*0.5+0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || ndc.z <= 0 || ndc.z >= 1) return 1;
    uint width, height;
    shadowDepth.GetDimensions(width,height);
    float result = 0;
    [unroll] for (int i=0; i<4; ++i) {
        float2 offset = (float2(i&1,i>>1)-0.5)/float2(width,height);
        result += shadowDepth.SampleLevel(uv + offset,0) + 0.00045 >= ndc.z ? 0.25 : 0;
    }
    return result;
#else
    return 1;
#endif
}

[[vk::binding(1,0)]] ByteAddressBuffer vertices;
[[vk::binding(2,0)]] StructuredBuffer<uint> indices;

#if VERA_ACTORS
[[vk::binding(34,0)]] ByteAddressBuffer actorVertices;
[[vk::binding(35,0)]] StructuredBuffer<uint> actorIndices;
bool actorPrimitive(uint primitive) { return (primitive & 0x80000000u) != 0; }
static const uint actorInstanceBit = 0x800000u;
static const uint actorInstanceMask = 0x7fffffu;
#endif
uint3 triangleOffsets(uint primitive) {
#if VERA_ACTORS
    if (actorPrimitive(primitive)) {
        uint i = 3u * (primitive & 0x7fffffffu);
        return uint3(actorIndices[i],actorIndices[i+1],actorIndices[i+2]) * 36u;
    }
#endif
    uint i = 3 * primitive;
    return uint3(indices[i],indices[i+1],indices[i+2]) * 36;
}
#if VERA_RT
#if !VERA_VOXELS_ONLY
[[vk::binding(3,0)]] RaytracingAccelerationStructure world;
#endif

// Cluster ID stores the first word of this cluster's source primitive map.
// The primitive index is local to the cluster. Resolve it before any material,
// opacity, geometric-normal or GI lookup. In mixed mode only the cutout
// instance produces non-opaque candidates. Opaque IDs already address the prefix.
#ifndef VERA_OPT_CLAS
#define VERA_OPT_CLAS 0
#endif
#ifndef VERA_CLUSTER_AUDIT
#define VERA_CLUSTER_AUDIT 0
#endif
#ifndef VERA_OPT_HITORDER
#define VERA_OPT_HITORDER 0
#endif
#ifndef VERA_OPT_HITSPLIT
#define VERA_OPT_HITSPLIT 0
#endif
#ifndef VERA_OPT_CLASMIX
#define VERA_OPT_CLASMIX 0
#endif
#ifndef VERA_OPT_CLASLOCAL
#define VERA_OPT_CLASLOCAL 0
#endif
#ifndef VERA_OPT_CLASFAST
#define VERA_OPT_CLASFAST 0
#endif
#if VERA_OPT_CLAS && (!VERA_OPT_CLASLOCAL || VERA_CLUSTER_AUDIT)
[[vk::binding(27,0)]] StructuredBuffer<uint> clusterSources;
#endif
uint candidateSource<let flags:uint>(inout RayQuery<flags> q) {
#if VERA_ACTORS
    // instanceCustomIndex has 24 bits. Bit 23 tags actor instances and the
    // low 23 bits carry the actor triangle base; hits keep bit 31 as the tag.
    uint instance = q.CandidateInstanceID();
    if (instance & actorInstanceBit)
        return 0x80000000u | ((instance & actorInstanceMask) + q.CandidatePrimitiveIndex());
#endif
#if VERA_OPT_HITORDER
    // The first geometry is opaque. Only the meshlet-ordered cutout suffix
    // can generate candidates, with the first hit record in the custom index.
    return q.CandidateInstanceID() + q.CandidatePrimitiveIndex();
#elif VERA_OPT_CLASLOCAL
#if VERA_OPT_CLASMIX && VERA_OPT_CLASFAST
    // Mixed clusters store the cutout hit-record base minus one.
    return (uint(q.CandidateClusterID()) + 1u) + q.CandidatePrimitiveIndex();
#else
    return uint(q.CandidateClusterID()) + q.CandidatePrimitiveIndex();
#endif
#elif VERA_OPT_CLAS
    return clusterSources[uint(q.CandidateClusterID()) + q.CandidatePrimitiveIndex()];
#else
    return q.CandidateGeometryIndex() * q.CandidateInstanceID() + q.CandidatePrimitiveIndex();
#endif
}
uint committedSource<let flags:uint>(inout RayQuery<flags> q) {
#if VERA_ACTORS
    uint instance = q.CommittedInstanceID();
    if (instance & actorInstanceBit)
        return 0x80000000u | ((instance & actorInstanceMask) + q.CommittedPrimitiveIndex());
#endif
#if VERA_OPT_HITSPLIT
    // Each instance has one geometry and carries its first compact hit index.
    return q.CommittedInstanceID() + q.CommittedPrimitiveIndex();
#elif VERA_OPT_CLASMIX
#if VERA_OPT_CLASFAST
    // OpRayQueryGetIntersectionClusterIdNV yields -1 for a non-cluster hit.
    // Unsigned wrap reconstructs base zero for the ordinary opaque BLAS.
    return (uint(q.CommittedClusterID()) + 1u) + q.CommittedPrimitiveIndex();
#else
    // The traditional instance has no cluster ID. Its primitive base is zero.
    uint base = q.CommittedInstanceID() == 0u ? 0u : uint(q.CommittedClusterID());
    return base + q.CommittedPrimitiveIndex();
#endif
#elif VERA_OPT_CLASLOCAL
    return uint(q.CommittedClusterID()) + q.CommittedPrimitiveIndex();
#elif VERA_OPT_CLAS
    return clusterSources[uint(q.CommittedClusterID()) + q.CommittedPrimitiveIndex()];
#else
    return q.CommittedGeometryIndex() * q.CommittedInstanceID() + q.CommittedPrimitiveIndex();
#endif
}

float2 hitUV(uint3 tri, float2 bary) {
    return asfloat(vertices.Load2(tri.x+24)) * (1.0-bary.x-bary.y)
         + asfloat(vertices.Load2(tri.y+24)) * bary.x + asfloat(vertices.Load2(tri.z+24)) * bary.y;
}
#if VERA_ACTORS
float2 hitUVFor(uint primitive, uint3 tri, float2 bary) {
    if (actorPrimitive(primitive)) {
        return asfloat(actorVertices.Load2(tri.x+24)) * (1.0-bary.x-bary.y)
             + asfloat(actorVertices.Load2(tri.y+24)) * bary.x
             + asfloat(actorVertices.Load2(tri.z+24)) * bary.y;
    }
    return hitUV(tri, bary);
}
uint hitMaterialFor(uint primitive, uint3 tri) {
    return actorPrimitive(primitive) ? actorVertices.Load(tri.x+32) : vertices.Load(tri.x+32);
}
float3 hitNormalFor(uint primitive, uint3 tri, float2 bary) {
    if (actorPrimitive(primitive)) {
        return asfloat(actorVertices.Load3(tri.x+12)) * (1.0-bary.x-bary.y)
             + asfloat(actorVertices.Load3(tri.y+12)) * bary.x
             + asfloat(actorVertices.Load3(tri.z+12)) * bary.y;
    }
    return asfloat(vertices.Load3(tri.x+12)) * (1.0-bary.x-bary.y)
         + asfloat(vertices.Load3(tri.y+12)) * bary.x + asfloat(vertices.Load3(tri.z+12)) * bary.y;
}
#endif

#if VERA_TEXTURE_ARRAY
#if VERA_COMPACT_HITS
#include "hit_cache.slang"
bool compactCoverage(uint prim, float2 bary) {
    rayCount(13);
    uint4 rec = coveragePrefix(prim);
    if ((rec.w & cutoutBit) != 0) {
        float2 uv = recordUV(rec,bary);
        if (sampleBaseArray(rec.w & materialMask,uv).a < 0.5) {
            rayCount(14);
            return false;
        }
    }
    return true;
}
#else
struct HitRecord {
    float4 a, b, c, d;
};
[[vk::binding(16,0)]] StructuredBuffer<HitRecord> attributes;
float2 recordUV(HitRecord rec,float2 bary) {
    return rec.a.xy*(1-bary.x-bary.y) + rec.a.zw*bary.x + rec.b.xy*bary.y;
}
#endif
#endif
#if VERA_ACTORS
bool actorCandidateCoverage(uint prim, float2 bary, uint seed) {
    uint3 tri = triangleOffsets(prim);
    uint id = hitMaterialFor(prim, tri);
    float cutoff = parameter(id,67);
    float alpha = parameter(id,53);
    if (cutoff == 0 && alpha >= 0 && parameter(id,13) == 0) return true;
    uint3 region = actorTextureRegion(id);
    if (all(region.yz > 0))
        alpha *= textureAlpha(region,hitUVFor(prim,tri,bary),true);
    if (cutoff >= 0) {
        if (alpha < cutoff) return false;
    } else if (alpha < 1 && alpha <= random(seed ^ prim)) return false;
    float transmission = parameter(id,13);
    if (transmission > 0 && transmission*(1.0-parameter(id,5)) > random(seed+prim+13u)) return false;
    return true;
}
#if VERA_COMPACT_HITS
uint encodeNormalOct(float3 n) {
    float2 xy = n.xy / max(dot(abs(n),float3(1)),1e-12);
    if (n.z < 0)
        xy = float2((1.0-abs(xy.y))*(xy.x<0 ? -1.0 : 1.0),
                    (1.0-abs(xy.x))*(xy.y<0 ? -1.0 : 1.0));
    return spirv_asm { result:$$uint = OpExtInst glsl450 57 $xy };
}
uint actorGeometricNormalWord(uint prim) {
    uint3 tri = triangleOffsets(prim);
    float3 p0 = asfloat(actorVertices.Load3(tri.x));
    float3 p1 = asfloat(actorVertices.Load3(tri.y));
    float3 p2 = asfloat(actorVertices.Load3(tri.z));
    float3 e = cross(p1-p0,p2-p0);
    return dot(e,e) > 0 ? encodeNormalOct(e) : 0u;
}
uint hitGeometricNormalWordFor(uint prim) {
    return actorPrimitive(prim) ? actorGeometricNormalWord(prim) : attributes[prim].normals.w;
}
float3 hitGeometricNormalFor(uint prim) { return unpackOct(hitGeometricNormalWordFor(prim)); }
uint hitMaterialTagFor(uint prim) {
    if (actorPrimitive(prim))
        return hitMaterialFor(prim,triangleOffsets(prim));
    return attributes[prim].prefix.w & materialMask;
}
bool hitPlainBaseFor(uint prim) {
    return !actorPrimitive(prim) && (attributes[prim].prefix.w & plainBaseBit) != 0;
}
#endif
#endif
struct Hit { float distance; uint primitive; float2 bary; };
#if VERA_VOXELS
float3 shadeVoxelRay(float3 origin, float3 direction, Hit hit, out float3 normal, out float3 diffuse) {
    uint faceIdx = (hit.primitive >> 16) & 7u;
    uint matId = hit.primitive & 0x7fffu;
    float3 n = voxelFaceNormal(faceIdx);
    if (dot(n, direction) > 0.0) n = -n;
    VoxelMaterial m = voxelPalette[matId];
    float3 c = m.baseRough.rgb;
    float3 emission = m.emitMetal.rgb;
    diffuse = c * (1.0 - saturate(m.emitMetal.w));
    normal = n;
    float ndl = saturate(dot(n, sunDirection()));
    float vis = 0.0;
    if (ndl > 0.0) {
        float3 hitPos = origin + direction * hit.distance;
        vis = voxelTrace(hitPos + n * 0.005, sunDirection(), 0.001, 500.0, 0.004, true).distance < 0.0 ? 1.0 : 0.0;
    }
    return emission + c * (sky(n) + invPi * sunlight() * ndl * vis);
}
#endif
Hit traceScene(float3 p, float3 direction, float limit, bool visibilityOnly, uint seed) {
#if VERA_VOXELS
    float cone = visibilityOnly ? 0.003 : 0.012;
#if VERA_MIXED
    VoxelHit vh = { -1, 0, 0, 0 };
    if (scene.meshOrigin.w)
        vh = voxelTrace(p, direction, 0.001, max(0.002, limit), cone, visibilityOnly);
#else
    VoxelHit vh = voxelTrace(p, direction, 0.001, max(0.002, limit), cone, visibilityOnly);
#endif
    Hit vhit = { vh.distance, vh.distance >= 0.0 ? packVoxelHitPrimitive(vh.face, vh.material) : 0u, float2(float(vh.lod), 0.0) };
#if VERA_VOXELS_ONLY
    return vhit;
#else
    if (visibilityOnly && vhit.distance >= 0.0) return vhit;
    if (vhit.distance >= 0.0) limit = min(limit, vhit.distance);
#endif
#endif
#if !VERA_VOXELS_ONLY
    RayDesc ray;
    ray.Origin = p;
#if VERA_MIXED
    ray.Origin += scene.meshOrigin.xyz;
#endif
    ray.Direction = direction;
    ray.TMin = 0.001;
    ray.TMax = max(0.002,limit);
    RayQuery<RAY_FLAG_NONE> q;
    // Shadow rays only need a blocker. GI, AO and reflected radiance all
    // need the closest accepted triangle, including its exact hit distance.
    uint flags = visibilityOnly ? RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH : RAY_FLAG_NONE;
    q.TraceRayInline(world,flags,0xff,ray);
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        uint prim = candidateSource(q);
#if VERA_COMPACT_HITS
#if VERA_ACTORS
        if (actorPrimitive(prim)) {
            if (!actorCandidateCoverage(prim,q.CandidateTriangleBarycentrics(),seed)) continue;
            q.CommitNonOpaqueTriangleHit();
            continue;
        }
#endif
        if (!compactCoverage(prim,q.CandidateTriangleBarycentrics())) continue;
#else
#if VERA_TEXTURE_ARRAY
        HitRecord rec = attributes[prim];
        uint id = asuint(rec.d.w);
#else
        uint3 tri = triangleOffsets(prim);
#if VERA_ACTORS
        uint id = hitMaterialFor(prim, tri);
#else
        uint id = vertices.Load(tri.x+32);
#endif
#endif
        float cutoff = parameter(id,67);
        float alpha = parameter(id,53);
        if (cutoff == 0 && alpha >= 0 && parameter(id,13) == 0) {
            q.CommitNonOpaqueTriangleHit();
            continue;
        }
#if VERA_ACTORS
        uint3 textureRegion = actorMaterial(id) ? actorTextureRegion(id) : uint3(triple(id,68));
#else
        uint3 textureRegion = uint3(triple(id,68));
#endif
        if (all(textureRegion.yz > 0))
#if VERA_TEXTURE_ARRAY
            alpha *= textureAlpha(textureRegion,recordUV(rec,q.CandidateTriangleBarycentrics()));
#else
#if VERA_ACTORS
            alpha *= textureAlpha(textureRegion,hitUVFor(prim,tri,q.CandidateTriangleBarycentrics()),
                                  actorMaterial(id));
#else
            alpha *= textureAlpha(textureRegion,hitUV(tri,q.CandidateTriangleBarycentrics()));
#endif
#endif
        if (cutoff >= 0) {
            if (alpha < cutoff) continue;
        } else if (alpha < 1 && alpha <= random(seed ^ prim)) continue;
        float transmission = parameter(id,13);
        if (transmission > 0 && transmission*(1.0-parameter(id,5)) > random(seed+prim+13u)) continue;
#endif
        q.CommitNonOpaqueTriangleHit();
    }
    Hit hit = { -1.0, 0u, float2(0) };
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {
        hit.distance = q.CommittedRayT();
        hit.primitive = committedSource(q);
        hit.bary = q.CommittedTriangleBarycentrics();
    }
#if VERA_VOXELS
    if (hit.distance < 0.0) return vhit;
#endif
    return hit;
#endif
}

// The diffuse bounce can reuse the decoded surface without another texture fetch.
#if VERA_OPT_MATERIALS && VERA_POINT_LIGHTS
// Full precision constant factors, two adjacent 16-byte loads per hit.
struct SecondaryMaterial { float4 base; float4 emission; };
[[vk::binding(24,0)]] StructuredBuffer<SecondaryMaterial> secondaryMaterials;
#endif
#if VERA_ACTORS && VERA_COMPACT_HITS
float3 shadeRay(float3 origin, float3 direction, Hit hit, out float3 normal, out float3 diffuse) {
    normal = diffuse = 0;
    if (hit.distance < 0) return sky(direction);
#if VERA_VOXELS
    if (voxelPrimitive(hit.primitive))
        return shadeVoxelRay(origin, direction, hit, normal, diffuse);
#endif
    uint id;
    float2 uv;
    float3 n;
    bool packedBase = false;
    if (actorPrimitive(hit.primitive)) {
        uint3 tri = triangleOffsets(hit.primitive);
        uv = hitUVFor(hit.primitive,tri,hit.bary);
        id = hitMaterialFor(hit.primitive,tri);
        n = hitNormalFor(hit.primitive,tri,hit.bary);
    } else {
        HitRecord rec = attributes[hit.primitive];
        id = rec.prefix.w & materialMask;
        uv = recordUV(rec.prefix,hit.bary);
        n = unpackOct(rec.normals.x)*(1-hit.bary.x-hit.bary.y) +
            unpackOct(rec.normals.y)*hit.bary.x + unpackOct(rec.normals.z)*hit.bary.y;
        packedBase = (rec.prefix.w & plainBaseBit) != 0;
    }
    n = safeNormal(n,-direction);
    if (dot(n,direction)>0) n = -n;
    float3 c, emission;
#if VERA_OPT_MATERIALS && VERA_POINT_LIGHTS
    if (!actorMaterial(id)) {
        SecondaryMaterial m = secondaryMaterials[id];
        float3 tex;
        [branch] if (packedBase)
            tex = sampleBaseArray(id,uv).rgb;
        else
            tex = baseTexture(id,uv).rgb;
        c = m.base.xyz * tex;
        emission = m.emission.xyz;
        diffuse = c * (1-saturate(m.base.w));
    } else
#endif
    {
        c = triple(id,1)*parameter(id,0)*baseTexture(id,uv).rgb;
        emission = triple(id,50) * parameter(id,49);
        diffuse = c * (1-saturate(parameter(id,5)));
    }
    normal = n;
#if VERA_OPT_ZERO && VERA_POINT_LIGHTS
    if (dot(n,sunDirection()) <= 0) return emission + c*sky(n);
#endif
    float vis = sunVisibility(origin + direction * hit.distance);
    return emission + c*(sky(n) + invPi*sunlight()*saturate(dot(n,sunDirection()))*vis);
}
#else
float3 shadeRay(float3 origin, float3 direction, Hit hit, out float3 normal, out float3 diffuse) {
    normal = diffuse = 0;
    if (hit.distance < 0) return sky(direction);
#if VERA_VOXELS
    if (voxelPrimitive(hit.primitive))
        return shadeVoxelRay(origin, direction, hit, normal, diffuse);
#endif
#if VERA_COMPACT_HITS
    HitRecord rec = attributes[hit.primitive];
    uint id = rec.prefix.w & materialMask;
    float2 uv = recordUV(rec.prefix,hit.bary);
    float3 n = unpackOct(rec.normals.x)*(1-hit.bary.x-hit.bary.y) +
               unpackOct(rec.normals.y)*hit.bary.x + unpackOct(rec.normals.z)*hit.bary.y;
#elif VERA_TEXTURE_ARRAY
    HitRecord rec = attributes[hit.primitive];
    uint id = asuint(rec.d.w);
    float2 uv = recordUV(rec, hit.bary);
    float3 n = float3(rec.b.zw,rec.c.x)*(1-hit.bary.x-hit.bary.y) +
               rec.c.yzw*hit.bary.x + rec.d.xyz*hit.bary.y;
#else
    uint3 tri = triangleOffsets(hit.primitive);
#if VERA_ACTORS
    float2 uv = hitUVFor(hit.primitive,tri,hit.bary);
    uint id = hitMaterialFor(hit.primitive,tri);
    float3 n = hitNormalFor(hit.primitive,tri,hit.bary);
#else
    float2 uv = hitUV(tri,hit.bary);
    uint id = vertices.Load(tri.x + 32);
    float3 n = asfloat(vertices.Load3(tri.x+12)) * (1-hit.bary.x-hit.bary.y)
             + asfloat(vertices.Load3(tri.y+12)) * hit.bary.x + asfloat(vertices.Load3(tri.z+12)) * hit.bary.y;
#endif
#endif
    n = safeNormal(n,-direction);
    if (dot(n,direction)>0) n = -n;
    float3 c, emission;
#if VERA_OPT_MATERIALS && VERA_POINT_LIGHTS
    SecondaryMaterial m = secondaryMaterials[id];
    float3 tex;
    [branch] if ((rec.prefix.w & plainBaseBit) != 0)
        tex = sampleBaseArray(id,uv).rgb;
    else
        tex = baseTexture(id,uv).rgb;
    c = m.base.xyz * tex;
    emission = m.emission.xyz;
    diffuse = c * (1-saturate(m.base.w));
#else
#if VERA_COMPACT_HITS
    [branch] if ((rec.prefix.w & plainBaseBit) != 0) {
        c = sampleBaseArray(id,uv).rgb;
        emission = 0;
    } else
#endif
    {
        c = triple(id,1)*parameter(id,0)*baseTexture(id,uv).rgb;
        emission = triple(id,50) * parameter(id,49);
    }
    // Use the scalar metalness (material mean for a packed detail map).
    diffuse = c * (1-saturate(parameter(id,5)));
#endif
    normal = n;
#if VERA_OPT_ZERO && VERA_POINT_LIGHTS
    if (dot(n,sunDirection()) <= 0) return emission + c*sky(n);
#endif
    float vis = sunVisibility(origin + direction * hit.distance);
    return emission + c*(sky(n) + invPi*sunlight()*saturate(dot(n,sunDirection()))*vis);
}
#endif

float3 shadeRay(float3 origin, float3 direction, Hit hit) {
    float3 n, diffuse;
    return shadeRay(origin,direction,hit,n,diffuse);
}

float3 bounce(float3 origin,float3 direction,uint seed) {
    return shadeRay(origin,direction,traceScene(origin,direction,250.0,false,seed));
}

float3 cosineSample(float3 n, float3 t, uint seed) {
    float r2 = random(seed);
    float phi = 6.28318531*random(seed+17u);
    return sqrt(r2)*(cos(phi)*t+sin(phi)*cross(n,t)) + sqrt(1.0-r2)*n;
}
// Per-effect RT quality tiers packed into camera.controls.x bits 4..11 (bit 12 marks packed):
// 0 = Off, 1 = Low, 2 = Medium (default), 3 = High.
uint rtQuality(uint effect) {
    if ((camera.controls.x & 0x1000u) == 0u) return 2u;
    return (camera.controls.x >> (4u + effect * 2u)) & 3u;
}
float3 jitterSunDirection(float3 sunDir, uint seed) {
    float3 up = abs(sunDir.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 sx = normalize(cross(up, sunDir));
    float3 sy = cross(sunDir, sx);
    float rad = 0.014 * sqrt(random(seed));
    float ang = 6.28318531 * random(seed + 13u);
    return normalize(sunDir + rad * (cos(ang) * sx + sin(ang) * sy));
}

// Rotate a permutation of lanes in each screen tile. The requested fraction
// rounds up to whole fresh samples, with no duplication inside a tile.
bool schedule(uint2 pixel, uint effect, uint side) {
#if VERA_DAY_FULL
    return true;
#else
    if ((camera.controls.x & (1u << effect)) == 0) return false;
    uint count = side*side;
    uint lane = (pixel.y % side) * side + (pixel.x % side);
    uint phase = pixelSeed(pixel / side) + camera.controls.y + effect*7u;
    return ((lane * 5u + phase) % count) < saturate(camera.rates[effect])*float(count);
#endif
}
#endif

// Select one candidate in proportion to an estimate of incident irradiance.
// The same estimator drives both visibility paths.
struct Light { float3 direction; float distance; float3 radiance; uint slot; };

// Weighted reservoir update shared by the procedural route and clustered point lights.
bool selectLocal(inout float total, float weight, uint seed) {
    total += weight;
    return random(seed) * total < weight;
}

#if VERA_GRID_LIGHTS
#include "light_grid.slang"
// One lamp of the receiver's cell, chosen in proportion to its unshadowed
// contribution. The caller traces its shadow ray. Short lists are enumerated
// as strata, longer ones draw from the cell's alias table.
Light gridLamp(float3 p, float3 n, uint seed) {
    Light choice = {float3(0,1,0),1.0,float3(0),0};
    uint2 cell = lightCell(p);
    if (cell.y == 0) return choice;
    const uint taps = 4;
    uint count = min(taps,cell.y);
    float total = 0, selected = 0;
    [unroll] for (uint j=0;j<taps;++j) {
        if (j>=count) break;
        uint id;
        float invPdf;
        if (cell.y<=taps) {
            id = lampAt(cell,j);
            invPdf = float(cell.y);
        } else {
            id = sampleLamp(cell,seed+j*2u+401u,invPdf);
        }
        float target;
        Light lamp = evaluateLamp(p,n,id,target);
        if (selectLocal(total,target*invPdf,seed+j*2u+402u)) {
            choice = lamp;
            selected = target;
        }
    }
    choice.radiance *= selected>0 ? total/(selected*float(count)) : 0;
    return choice;
}
#endif

Light sampleLocal(float3 p, float3 n, uint seed) {
    Light choice = {float3(0,1,0),1.0,float3(0),0};
    if (camera.extras.y < 0) return choice;
    float total = 0, selected = 1;
    float row = floor(p.z / 6.0);
    [unroll] for (int i=0; i<4; ++i) {
        float3 location = float3((i&1)!=0 ? 4.0 : -4.0,3.0,(row+float(i>>1))*6.0);
        float3 delta = location-p;
        float d2 = max(0.001,dot(delta,delta));
        float3 l = delta * rsqrt(d2);
        // Radius equals row spacing, so discarded rows have zero support.
        float attenuation = sq(saturate(1.0-d2/36.0)) / (0.4+d2);
        float weight = attenuation * max(0.02,dot(n,l));
        if (selectLocal(total,weight,seed + uint(i)*97u)) {
            selected = weight;
            choice.direction = l;
            choice.distance = sqrt(d2);
            choice.radiance = attenuation * ((i&1)!=0 ? float3(18,9,3.6) : float3(5,9,17));
            choice.slot = (uint(int(row)+(i>>1)) & 7u)*2u + uint(i&1);
        }
    }
    choice.radiance *= total/selected * gain(camera.extras.y);
    return choice;
}

#if VERA_VIRTUAL_SHADOWS
// The page table and depth cube projections must match src/atlas.cpp.
struct LightTable { float4 positions[16]; };
[[vk::binding(10,0)]] Sampler2D<float> lightAtlas;
[[vk::binding(11,0)]] ConstantBuffer<LightTable> lightPages;
float localShadow(Light lamp, float3 p, float3 n) {
    float3 center = lightPages.positions[lamp.slot].xyz;
    // A missing page must never sample the shadow of an unrelated light.
    if (any(abs(center - (p + lamp.direction*lamp.distance)) > 0.01)) return 1;
    float3 d = p-center;
    float3 a = abs(d);
    float major = max(a.x,max(a.y,a.z));
    if (major <= 0.08 || major > 9.5) return 1;
    float2 face;
    uint column;
    if (major == a.x) {
        column = d.x > 0 ? 0 : 1;
        face = float2(d.x > 0 ? -d.z : d.z,-d.y);
    } else if (major == a.y) {
        column = d.y > 0 ? 2 : 3;
        face = float2(d.x,d.y > 0 ? d.z : -d.z);
    } else {
        column = d.z > 0 ? 4 : 5;
        face = float2(d.z > 0 ? d.x : -d.x,-d.y);
    }
    float2 uv = face*(0.5/major) + 0.5;
    float bias = major * (0.004 + 0.02 * (1.0 - abs(dot(n,lamp.direction))));
    float compare = (9.5 / (9.5 - 0.08)) * (1.0 - 0.08 / (major-bias));
    float visibility = 0;
    [unroll] for (int i=0; i<4; ++i) {
        float2 offset = (float2(i&1,i>>1) - 0.5) / 128.0;
        float2 local = clamp(uv + offset,0.5/128.0,1.0-0.5/128.0);
        float2 address = (float2(column,lamp.slot)+local) / float2(6,16);
        visibility += lightAtlas.SampleLevel(address,0) >= compare ? 0.25 : 0;
    }
    return visibility;
}
#endif

#include "lighting_glass.slang"

#if VERA_PROBE && !VERA_DAY_FULL
[[vk::binding(14,0)]] Texture2D<uint2> incidentField;

float4 gatherIncident(uint2 pixel, float3 p, float3 n, out float contact) {
    float visibility = 0.0;
    float depth = dot(camera.viewProjection[3],float4(p,1));
    float2 grid = (float2(pixel)-2.0)*0.25;
    int2 start = int2(floor(grid));
    float2 f = frac(grid);
    float4 sum = 0;
    float weight = 0;
    [unroll] for(int i=0;i<4;++i) {
        int2 delta = int2(i&1,i>>1);
        int2 coord = clamp(start+delta,int2(0),int2(scene.indirect.yz)-1);
        uint2 encoded = incidentField.Load(int3(coord,0));
        float z = asfloat(encoded.y & 0xffffff00u);
        float4 s = float4((uint4(encoded.x)>>uint4(0,8,16,24)) & 255u)/255.0;
        float dz = (z-depth)/max(0.03,0.025*depth);
        float2 l = lerp(1.0-f,f,float2(delta));
        float w = z>0 ? (l.x*l.y)/(1+dz*dz) : 0;
        sum += float4(2*s.rgb*s.rgb,s.a)*w;
        weight += w;
        visibility += w*float(encoded.y & 255u)/255.0;
    }
    // When all four taps belong to another depth layer retain a conservative
    // probe estimate, avoiding light leaking from a distant wall.
    float fallback = max(0,0.04-weight);
    contact = (visibility+fallback)/max(weight,0.04);
    return (sum+fallback*float4(sky(n)*0.35,1.0))/max(weight,0.04);
}
#endif

float3 indirectFresnel(Surface s, float nv) {
    float3 f = fresnel(s,nv);
    // Rough surfaces integrate a wide range of incoming angles. A perfect
    // mirror Fresnel term at grazing incidence exaggerates normal-map sparkle.
    if (parameter(s.materialId,71) == -1.0)
        f = lerp(fresnel(s,1.0),f,sq(1.0-s.specular_roughness));
    return f;
}

float3 illuminate(Surface s, float3 p, float3 v, uint2 pixel, uint seed) {
    float3 n = s.geometry_normal;
    float3 r = reflect(-v,n);
    float nv = saturate(dot(n,v));
    uint frameSeed = hash32(seed + camera.controls.y);
#if VERA_GRID_LIGHTS
    Light lamp = gridLamp(p,n,frameSeed);
#elif VERA_DAY_FULL
    Light lamp = {float3(0,1,0),1.0,float3(0),0};
#else
    Light lamp = sampleLocal(p,n,frameSeed);
#endif
    float contact = 1.0;
    float visibility;
    float localVisibility = 1.0;
    float occlusion = 1.0;
    float3 diffuse = sky(n);
#if VERA_PROBE && !VERA_DAY_FULL
    if (scene.indirect.x > 0) {
        float4 field = gatherIncident(pixel,p,s.offsetNormal,contact);
        diffuse = field.rgb;
        occlusion = field.a;
    }
#endif
    float3 reflection = lerp(environment(p,r),diffuse,s.specular_roughness*s.specular_roughness);
#if VERA_RT
    uint shQ = rtQuality(0), rfQ = rtQuality(1), aoQ = rtQuality(2), giQ = rtQuality(3);
    float3 origin = p + s.offsetNormal * 0.003;
    if (shQ > 0u && schedule(pixel,0,2)) {
        if (shQ == 3u) {
            float3 s0 = jitterSunDirection(sunDirection(), frameSeed + 101u);
            float3 s1 = jitterSunDirection(sunDirection(), frameSeed + 211u);
            float v0 = traceScene(origin, s0, 500.0, true, seed).distance < 0 ? 1.0 : 0.0;
            float v1 = traceScene(origin, s1, 500.0, true, seed + 1u).distance < 0 ? 1.0 : 0.0;
            visibility = 0.5 * (v0 + v1);
        } else {
            float shDist = shQ == 1u ? 64.0 : 500.0;
            visibility = traceScene(origin,sunDirection(),shDist,true,seed).distance < 0 ? 1 : 0;
        }
        if (any(lamp.radiance>0)) {
            localVisibility = traceScene(origin,lamp.direction,lamp.distance,true,seed+3).distance < 0 ? 1 : 0;
        }
    }
    else
#endif
    {
        visibility = sunVisibility(p)*contact;
#if VERA_VIRTUAL_SHADOWS && !VERA_GRID_LIGHTS
        if (any(lamp.radiance > 0)) localVisibility = localShadow(lamp,p,n);
#endif
    }
#if VERA_RT
    if (rfQ > 0u && schedule(pixel,1,2)) {
        if (rfQ > 1u || s.specular_roughness < 0.45) {
            float rfDist = rfQ == 1u ? 48.0 : (rfQ == 3u ? 500.0 : 250.0);
            float3 rough = cosineSample(n,s.geometry_tangent,frameSeed+7u);
            float3 direction = safeNormal(lerp(r,rough,sq(s.specular_roughness)),r);
            reflection = shadeRay(origin,direction,traceScene(origin,direction,rfDist,false,seed));
            if (rfQ == 3u && s.specular_roughness > 0.08) {
                float3 rough2 = cosineSample(n,s.geometry_tangent,frameSeed+47u);
                float3 dir2 = safeNormal(lerp(r,rough2,sq(s.specular_roughness)),r);
                reflection = 0.5 * (reflection + shadeRay(origin,dir2,traceScene(origin,dir2,rfDist,false,seed+5u)));
            }
        }
    }
    if (aoQ > 0u && schedule(pixel,2,4)) {
        if (aoQ == 3u) {
            float3 d0 = cosineSample(n,s.geometry_tangent,frameSeed+31u);
            float3 d1 = cosineSample(n,s.geometry_tangent,frameSeed+71u);
            Hit h0 = traceScene(origin,d0,2.0,false,seed);
            Hit h1 = traceScene(origin,d1,2.0,false,seed+7u);
            float a0 = h0.distance < 0 ? 1.0 : lerp(0.18,1.0,h0.distance/2.0);
            float a1 = h1.distance < 0 ? 1.0 : lerp(0.18,1.0,h1.distance/2.0);
            occlusion = 0.5 * (a0 + a1);
        } else {
            float aoDist = aoQ == 1u ? 0.8 : 1.3;
            float aoMin = aoQ == 1u ? 0.35 : 0.22;
            float3 direction = cosineSample(n,s.geometry_tangent,frameSeed+31u);
            Hit h = traceScene(origin,direction,aoDist,false,seed);
            occlusion = h.distance < 0 ? 1.0 : lerp(aoMin,1.0,h.distance/aoDist);
        }
    }
    if (giQ > 0u && schedule(pixel,3,4)) {
        float giDist = giQ == 1u ? 32.0 : 250.0;
        float3 direction = cosineSample(n,s.geometry_tangent,frameSeed+83u);
        diffuse = shadeRay(origin,direction,traceScene(origin,direction,giDist,false,seed));
        if (giQ == 3u) {
            float3 dir2 = cosineSample(n,s.geometry_tangent,frameSeed+131u);
            diffuse = 0.5 * (diffuse + shadeRay(origin,dir2,traceScene(origin,dir2,giDist,false,seed+11u)));
        }
    }
#endif
    float3 f = indirectFresnel(s,nv);
    float3 albedo = lerp(s.base_weight*s.base_color,s.subsurface_color,s.subsurface_weight);
    float3 ambient = diffuse * albedo * (1.0-s.transmission_weight);
    if (s.transmission_weight>0 && s.base_metalness<1.0) {
        ambient += transmission(s,p,v,pixel,frameSeed)*s.transmission_weight;
    }
    float3 color = (1.0-f) * ambient * occlusion * (1.0-s.base_metalness) + reflection*f;
    color += direct(s,v,sunDirection())*sunlight()*visibility;
    color += direct(s,v,lamp.direction)*lamp.radiance*localVisibility;
    return color + s.emission_color * s.emission_luminance;
}
