// The visibility image indexes the original, unmodified scene index buffer.
// Cluster draws carry firstIndex / 3 as firstInstance, even after compaction.
#include "scene.slang"
#ifndef VERA_VOXELS
#define VERA_VOXELS 0
#endif
#if VERA_VOXELS
#include "voxel_trace.slang"
#endif

#ifndef VERA_CLUSTER_IDS
#define VERA_CLUSTER_IDS 0
#endif
#ifdef VERA_TILE_COVERAGE
// Page zero maps material IDs to one-based R8 layers. See AlphaTiles.
[[vk::binding(29,0)]] StructuredBuffer<uint> alphaTiles;
[[vk::binding(30,0)]] Sampler2DArray<float4> alphaLayers;
#endif
#if VERA_CLUSTER_IDS
struct VisibilityVarying {
    float4 clip : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint material : TEXCOORD1;
    [[vk::location(2)]] nointerpolation uint primitiveBase : TEXCOORD2;
};

[shader("vertex")]
VisibilityVarying vsVisibility(Vertex a, uint primitiveBase : SV_VulkanInstanceID) {
    VisibilityVarying o;
#if VERA_MIXED
    a.position -= scene.meshOrigin.xyz;
#endif
    o.clip = mul(camera.viewProjection,float4(a.position,1));
    o.uv = a.uv;
#ifdef VERA_TILE_COVERAGE
    o.material = alphaTiles[a.material];
#elif defined(VERA_GATHER_COVERAGE)
    // Zero means solid. Resolve the cutout layer once per vertex, before overdraw.
    o.material = parameter(a.material,67) != 0 ? a.material+1 : 0;
#else
    o.material = a.material;
#endif
    o.primitiveBase = primitiveBase;
    return o;
}
#else
typedef ShadowVarying VisibilityVarying;
#endif

[shader("fragment")]
uint fsVisibility(VisibilityVarying a, uint primitive : SV_PrimitiveID) : SV_Target0 {
#if defined(VERA_TILE_COVERAGE) || defined(VERA_GATHER_COVERAGE)
    // CompactHit::tags guarantees unit opacity and a 1024-square layer at
    // cutoff 0.5 for every cutout. Gather at the common corner of the four
    // texels so sampler coordinate rounding cannot change the footprint.
    if (a.material != 0) {
        float2 p = frac(a.uv)*1024.0 - 0.5;
#ifdef VERA_TILE_COVERAGE
        // A 4x4 group of bilinear cells has a 5x5 texel footprint.
        // Skip texture reads only when all 25 agree on the cutoff.
        uint2 tile = (uint2(int2(floor(p))) & 1023u) >> 2;
        uint word = alphaTiles[a.material*4096u + tile.y*16u + (tile.x>>4)];
        uint state = (word >> (2u*(tile.x & 15u))) & 3u;
        if (state == 0) discard;
        [branch] if (state == 2)
#endif
        {
            float2 f = frac(p);
            float3 uvw = float3((floor(p)+1.0)/1024.0, float(a.material-1));
#ifdef VERA_TILE_COVERAGE
            float4 alpha = alphaLayers.GatherRed(uvw).wzxy;
#else
            float4 alpha = baseArray.GatherAlpha(uvw).wzxy;
#endif
            if (lerp(lerp(alpha.x,alpha.y,f.x),lerp(alpha.z,alpha.w,f.x),f.y) < 0.5)
                discard;
        }
    }
#elif defined(VERA_FILTERED_COVERAGE)
    // CompactHit::tags proves opacity=1, no transmission, and either
    // complete coverage or an RGBA8 1024x1024 layer at cutoff 0.5.
    if (parameter(a.material,67) != 0) {
        float alpha = sampleBaseArray(a.material,a.uv).a;
        // Only enabled with >=8 subtexel precision bits. Leave a generous
        // margin for rounding on both axes and interpolation of byte alpha.
        [branch] if (abs(alpha - .5) <= 8.0/255.0)
#if VERA_ACTORS
            alpha = textureAlpha(actorMaterial(a.material) ? actorTextureRegion(a.material) : uint3(triple(a.material,68)), a.uv, actorMaterial(a.material));
#else
            alpha = textureAlpha(uint3(triple(a.material,68)), a.uv);
#endif
        if (alpha < .5) discard;
    }
#else
    if (parameter(a.material,13)>0.0 && parameter(a.material,5)<1.0) discard;
    if (!hasCoverage(a.material,a.uv,a.clip.xy)) discard;
#endif
#if VERA_CLUSTER_IDS
    primitive += a.primitiveBase;
#endif
    return primitive;
}

#if VERA_CLUSTER_IDS
// For draws limited to materials that never reject a sample. With no discard
// the depth test and write can complete before this shader runs.
[shader("fragment")]
uint fsSolidVisibility(VisibilityVarying a, uint primitive : SV_PrimitiveID) : SV_Target0 {
    return primitive + a.primitiveBase;
}
#endif

[shader("vertex")]
float4 vsFull(uint vertex : SV_VulkanVertexID) : SV_Position {
    float2 uv = float2((vertex<<1)&2u, vertex&2u);
    return float4(uv*2.0-1.0,0,1);
}

[[vk::binding(12,0)]] Texture2D<uint> visibilityBuffer;

float determinant2(float2 a, float2 b) { return a.x*b.y - a.y*b.x; }

// Solve sum(b_i * (clip_i.xy - pixelNDC * clip_i.w)) = 0, sum(b_i)=1.
// This gives perspective-correct weights without dividing by endpoint w.
// It also handles triangles whose original vertices straddle the near plane.
float3 weights(float3 a, float3 b, float3 c, float2 ndc, out float areaPerPixel) {
    float4 ca = mul(camera.viewProjection,float4(a,1));
    float4 cb = mul(camera.viewProjection,float4(b,1));
    float4 cc = mul(camera.viewProjection,float4(c,1));
    float2 u = ca.xy - ca.w*ndc;
    float2 v = cb.xy - cb.w*ndc;
    float2 w = cc.xy - cc.w*ndc;
    float3 areas = float3(determinant2(v,w),determinant2(w,u),determinant2(u,v));
    float sum = areas.x+areas.y+areas.z;
    areaPerPixel = 0;
    if (abs(sum)<1e-20) return float3(1,0,0);
    float3 bary = areas/sum;
    float clipW = dot(bary,float3(ca.w,cb.w,cc.w));
    // Determinant of d(bary.yz) / d(pixel.xy). Match the magnitude of
    // forward derivatives, including the near-degenerate tangent fallback
    // on large close-up cards. Its sign records the screen-space winding.
    float2 extent = float2(camera.controls.zw);
    areaPerPixel = 4.0*clipW*clipW / (extent.x*extent.y*sum);
    return bary;
}

#if VERA_VOXELS
Varying reconstructVoxelSurface(float4 coord, out float3 n, out float3 t, out float3 bitangent) {
    uint4 rec = voxelSurface.Load(int3(int2(coord.xy), 0));
    Varying o;
    o.clip = coord;
    o.world = asfloat(rec.xyz);
    uint faceIdx = (rec.w >> 16) & 7u;
    uint lod = (rec.w >> 20) & 15u;
    o.material = rec.w & 0x7fffu;
    n = voxelFaceNormal(faceIdx);
    voxelFaceBasis(faceIdx, o.world, t, bitangent, o.uv);
    if (lod == voxelUniforms.numLevels - 1u) {
        float skirt = voxelL4SkirtBlend(o.world);
        if (skirt > 0.0) {
            float3 horN = voxelHorizonComputeNormal(0u, o.world.xz, o.material);
            n = normalize(lerp(n, horN, skirt * 0.85));
            float3 up = abs(n.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
            t = normalize(cross(up, n));
            bitangent = cross(n, t);
        }
    }
#if VERA_MIXED
    o.material |= terrainMaterialBit;
#endif
    o.normal = n;
    return o;
}
#endif

#if VERA_ACTORS
Varying reconstructSurface(uint primitive, float4 coord, out float3 n, out float3 t, out float3 bitangent) {
#if VERA_VOXELS
    if (primitive == VOXEL_VISIBILITY_ID)
        return reconstructVoxelSurface(coord, n, t, bitangent);
#endif
    float3 a, b, c, na, nb, nc;
    float2 ua, ub, uc;
    uint material;
    if ((primitive & 0x80000000u) != 0) {
        uint first = 3u * (primitive & 0x7fffffffu);
        uint3 vi = uint3(actorIndices[first], actorIndices[first+1], actorIndices[first+2]);
        uint3 offset = vi * 36u;
        a = asfloat(actorVertices.Load3(offset.x));
        b = asfloat(actorVertices.Load3(offset.y));
        c = asfloat(actorVertices.Load3(offset.z));
        na = asfloat(actorVertices.Load3(offset.x+12));
        nb = asfloat(actorVertices.Load3(offset.y+12));
        nc = asfloat(actorVertices.Load3(offset.z+12));
        ua = asfloat(actorVertices.Load2(offset.x+24));
        ub = asfloat(actorVertices.Load2(offset.y+24));
        uc = asfloat(actorVertices.Load2(offset.z+24));
        material = actorVertices.Load(offset.x+32);
    } else {
        uint3 offset = triangleOffsets(primitive);
        a = asfloat(vertices.Load3(offset.x));
        b = asfloat(vertices.Load3(offset.y));
        c = asfloat(vertices.Load3(offset.z));
        na = asfloat(vertices.Load3(offset.x+12));
        nb = asfloat(vertices.Load3(offset.y+12));
        nc = asfloat(vertices.Load3(offset.z+12));
        ua = asfloat(vertices.Load2(offset.x+24));
        ub = asfloat(vertices.Load2(offset.y+24));
        uc = asfloat(vertices.Load2(offset.z+24));
        material = vertices.Load(offset.x+32);
    }
    float2 ndc = coord.xy*(2.0/float2(camera.controls.zw))-1.0;
    float areaPerPixel;
    float3 bary = weights(a,b,c,ndc,areaPerPixel);
    Varying o;
    o.clip = coord;
    o.world = a*bary.x+b*bary.y+c*bary.z;
    o.uv = ua*bary.x+ub*bary.y+uc*bary.z;
    o.material = material;
    o.normal = na*bary.x + nb*bary.y + nc*bary.z;
    // Analytic per-triangle tangent remains stable at depth discontinuities.
    float3 e1 = b-a, e2 = c-a;
    float2 du = ub-ua, dv = uc-ua;
    // The forward tangent cancels the winding sign in the UV determinant,
    // whereas the geometric normal retains it on back-facing triangles.
    t = (e1*dv.y-e2*du.y)*(abs(areaPerPixel)*sign(determinant2(du,dv)));
    n = safeNormal(o.normal,safeNormal(cross(e1,e2)*areaPerPixel,float3(0,1,0)));
    bitangent = (e2*du.x-e1*dv.x)*sign(determinant2(du,dv));
    return o;
}
#else
Varying reconstructSurface(uint primitive, float4 coord, out float3 n, out float3 t, out float3 bitangent) {
#if VERA_VOXELS
    if (primitive == VOXEL_VISIBILITY_ID)
        return reconstructVoxelSurface(coord, n, t, bitangent);
#endif
    uint3 offset = triangleOffsets(primitive);
    float3 a = asfloat(vertices.Load3(offset.x));
    float3 b = asfloat(vertices.Load3(offset.y));
    float3 c = asfloat(vertices.Load3(offset.z));
#if VERA_MIXED
    a -= scene.meshOrigin.xyz;
    b -= scene.meshOrigin.xyz;
    c -= scene.meshOrigin.xyz;
#endif
    float2 ndc = coord.xy*(2.0/float2(camera.controls.zw))-1.0;
    float areaPerPixel;
    float3 bary = weights(a,b,c,ndc,areaPerPixel);
    float2 ua = asfloat(vertices.Load2(offset.x+24));
    float2 ub = asfloat(vertices.Load2(offset.y+24));
    float2 uc = asfloat(vertices.Load2(offset.z+24));
    Varying o;
    o.clip = coord;
    o.world = a*bary.x+b*bary.y+c*bary.z;
    o.uv = ua*bary.x+ub*bary.y+uc*bary.z;
    o.material = vertices.Load(offset.x+32);
    o.normal = asfloat(vertices.Load3(offset.x+12))*bary.x
             + asfloat(vertices.Load3(offset.y+12))*bary.y
             + asfloat(vertices.Load3(offset.z+12))*bary.z;
    // Analytic per-triangle tangent remains stable at depth discontinuities.
    float3 e1 = b-a, e2 = c-a;
    float2 du = ub-ua, dv = uc-ua;
    // The forward tangent cancels the winding sign in the UV determinant,
    // whereas the geometric normal retains it on back-facing triangles.
    t = (e1*dv.y-e2*du.y)*(abs(areaPerPixel)*sign(determinant2(du,dv)));
    n = safeNormal(o.normal,safeNormal(cross(e1,e2)*areaPerPixel,float3(0,1,0)));
    bitangent = (e2*du.x-e1*dv.x)*sign(determinant2(du,dv));
    return o;
}
#endif

[shader("fragment")]
float4 fsDeferred(float4 coord : SV_Position) : SV_Target0 {
    uint primitive = visibilityBuffer.Load(int3(int2(coord.xy),0));
    if (primitive == 0xffffffffu) { discard; return 0; }
#if VERA_VOXELS
    if (primitive == VOXEL_HORIZON_VISIBILITY_ID) {
        float3 radiance = shadeVoxelHorizonRadiance(int2(coord.xy));
#if VERA_SHADOW_MAP || VERA_PROBE
        if (scene.indirect.w != 0)
            return kruSource(radiance, 0, 0);
#endif
        return float4(displayColor(radiance), 1);
    }
#endif
    float3 n,t,bitangent;
    Varying o = reconstructSurface(primitive,coord,n,t,bitangent);
    return shadeSurface(o,n,t,bitangent,false,false,true);
}
