#ifndef VERA_OPT_SHUFFLE
#define VERA_OPT_SHUFFLE 0
#endif
#ifndef VERA_CLUSTER_AUDIT
#define VERA_CLUSTER_AUDIT 0
#endif
#include "deferred.slang"
#include "ray_surface.slang"
#ifndef VERA_INDEPENDENT_AO
#define VERA_INDEPENDENT_AO 0
#endif
#ifndef VERA_RESTIR_FAST
#define VERA_RESTIR_FAST 0
#endif
#ifndef VERA_RAYGEN
#define VERA_RAYGEN 0
#endif
#ifndef VERA_DI_PASS
#define VERA_DI_PASS 0
#endif
#ifndef VERA_SER_MODE
#define VERA_SER_MODE 0
#endif

// The experimental schedules only apply to the fused night compute kernel.
#if VERA_POINT_LIGHTS && VERA_RESTIR_FAST && VERA_DI_MODE == 1 && !VERA_RAYGEN && !VERA_DI_PASS
#define VERA_NIGHT_COMPUTE 1
#else
#define VERA_NIGHT_COMPUTE 0
#endif

// The quad filter must finish in compute before tracing independent rays.
// A byte address keeps unfiltered RGB32 tightly packed at 12 bytes/pixel.
// KRU appends the uncertainty from DI as the fourth float.
#if VERA_DI_PASS
[[vk::binding(23,0)]] RWByteAddressBuffer resolvedDI;
#elif VERA_RAYGEN
[[vk::binding(23,0)]] ByteAddressBuffer resolvedDI;
#endif

#if VERA_KRU
[[vk::binding(17,0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> targetColor;
#else
[[vk::binding(17,0)]] RWTexture2D<unorm float4> targetColor;
#endif

#if VERA_KRU && !VERA_DI_PASS
[[vk::binding(28,0)]] [[vk::image_format("rgba32ui")]] RWTexture2D<uint4> rayGuide;

// GLSL.std.450 PackHalf2x16. Store the stochastic part separately so the
// filter cannot soften emission, the moon shadow or sharp mirror reflections.
uint packRayPair(float2 value) {
    return spirv_asm { result:$$uint = OpExtInst glsl450 58 $value };
}
void storeRayGuide(uint2 pixel, float3 lighting, float3 reflectance, float3 normal,
                   uint material, float3 world) {
    if (scene.indirect.w < 2) return;
#if VERA_ACTORS
    // The filter only mixes neighbors with the same 16-bit surface key.
    // Like the DI history, actor surfaces use 0x8000 | ID so they never
    // blend with static geometry. IDs outside 15 bits stay unfiltered.
    if (actorMaterial(material))
        material = (material & 0x7fffffffu) < 0x8000u ? (0x8000u | material) & 0xffffu : 0x10000u;
    else if (material >= 0x8000u)
        material = 0x10000u;
#endif
    if (material > 65535u) {
        rayGuide[pixel] = 0;
        return;
    }
    uint3 bytes = uint3(round(clamp(reflectance,.06,1)*255));
    float3 tint = float3(bytes)*(1.0/255);
    float3 light = clamp(lighting*gain(camera.extras.x)/tint,0,65504);
    float z = mul(camera.viewProjection,float4(world,1)).w;
    rayGuide[pixel] = uint4(packRayPair(light.rg),packRayPair(float2(light.b,z)),
                            packDI(normal,material),bytes.x|(bytes.y<<8)|(bytes.z<<16));
}
#endif

float4 encodeSky(uint2 pixel, float3 encoded) {
#if VERA_KRU
#if !VERA_DI_PASS
    if (scene.indirect.w >= 2) rayGuide[pixel] = 0;
#endif
    return kruSource(sceneColor(encoded),0,0);
#else
    return float4(encoded,1);
#endif
}

#include "ray_sampling.slang"
#if VERA_POINT_LIGHTS
#include "direct_lights.slang"
#endif
#if VERA_RESTIR_GI
#include "restir.slang"
#endif

#if VERA_NIGHT_COMPUTE && (VERA_OPT_ROUGH || VERA_OPT_MOON)
#include "adaptive.slang"
#endif

#if VERA_RAYGEN
[shader("raygeneration")]
void rgNight() {
    uint2 pixel = DispatchRaysIndex().xy;
    uint2 base = pixel & ~uint2(7,3);
    uint2 corner = pixel & ~1u;
    // Invert the compute lane permutation. No subgroup ordering assumptions.
    uint stratum = (pixelSeed(corner) ^ (pixel.x&1u) ^ ((pixel.y&1u)<<1u)) & 3u;
#else
// Full sampling, no transmissive surfaces or live material graphs.
// Schedule eight nearby lanes per angular stratum without a shared queue.
// Each stratum owns a different pixel of every quad, including edge tiles.
[shader("compute")]
#if VERA_OPT_SHUFFLE && VERA_NIGHT_COMPUTE
[numthreads(32,1,1)]
void csFull(uint3 group : SV_GroupID) {
    // One complete 32-lane subgroup. Keep tid and the subgroup lane identical
    // even if the implementation assigns local invocation IDs differently.
    uint tid = WaveGetLaneIndex();
#else
[numthreads(8,4,1)]
void csFull(uint3 group : SV_GroupID, uint tid : SV_GroupIndex) {
#endif
    uint2 base = group.xy*uint2(8,4);
    uint stratum = tid/8u;
    uint quad = tid%8u;
    uint2 corner = base+2u*uint2(quad%4u,quad/4u);
    uint key = stratum ^ pixelSeed(corner);
    uint2 pixel = corner+uint2(key&1u,(key>>1u)&1u);
#endif
#if VERA_CLUSTER_AUDIT && VERA_POINT_LIGHTS && !VERA_RAYGEN && !VERA_DI_PASS
    // Raw RGB8 source-ID comparison, no reconstruction or jitter in the host.
    // Reserve black for misses and white for sky (max 16,777,214 triangles).
    if (any(pixel >= camera.controls.zw)) return;
    uint primitive = visibilityBuffer.Load(int3(pixel,0));
    uint code = 0xffffffu;
    if (primitive != 0xffffffffu) {
        float3 n,t,b;
        Varying a = reconstructSurface(primitive,float4(float2(pixel)+0.5,0,1),n,t,b);
        float3 v = safeNormal(camera.eyeTime.xyz-a.world,float3(0,0,1));
        Surface s = shadedMaterial(a,baseTexture(a.material,a.uv),n,t,b,v);
        n = s.geometry_normal;
        t = s.geometry_tangent;
        bool giRay = ((pixel.x^pixel.y)&1u)!=0;
        float3 dir = packetCosine(n,t,base,pixel,stratum,giRay ? 3u : 1u);
        if (!giRay) {
            float3 r = reflect(-v,n);
            dir = safeNormal(lerp(r,dir,sq(s.specular_roughness)),r);
        }
        Hit hit = traceScene(a.world+s.offsetNormal*.003,dir,250,false,pixelSeed(pixel));
        code = 0;
        if (hit.distance >= 0) {
#if VERA_OPT_CLASLOCAL
            code = clusterSources[hit.primitive]+1u;
#else
            code = hit.primitive+1u;
#endif
        }
    }
    targetColor[pixel] = float4(float3(uint3(code,code>>8u,code>>16u)&255u)/255.0,1);
#else
#if VERA_POINT_LIGHTS
    bool inside = all(pixel < camera.controls.zw);
    uint primitive = inside ? visibilityBuffer.Load(int3(min(pixel,camera.controls.zw-1),0)) : 0xffffffffu;
#if VERA_VOXELS
    // The far heightfield is shaded on its own and takes no part in the tile exchange.
    bool horizonPixel = primitive == VOXEL_HORIZON_VISIBILITY_ID;
    if (horizonPixel) primitive = 0xffffffffu;
#endif
    uint seed = pixelSeed(pixel);
    float3 n = 0, t = 0, b = 0, v = 0, origin = 0;
    Varying a = (Varying)0;
    Surface s = (Surface)0;
    float3 local = 0;
    bool filterLight = false;
    float directNoise;
#if VERA_KRU || VERA_DI_PASS
    directNoise = 0;
#endif
    if (primitive != 0xffffffffu) {
#if VERA_SER_MODE == 6
        // Only the visibility ID and the sample assignment exist at this point.
        ReorderThread(stratum,2u);
#endif
        a = reconstructSurface(primitive,float4(float2(pixel)+0.5,0,1),n,t,b);
        v = safeNormal(camera.eyeTime.xyz-a.world,float3(0,0,1));
        s = shadedMaterial(a,baseTexture(a.material,a.uv),n,t,b,v);
#if VERA_VOXELS
        voxelApplyL4SkirtAlbedo(a.world, s.geometry_normal, a.material, s.base_color);
#endif
        n = s.geometry_normal;
        t = s.geometry_tangent;
        origin = a.world+s.offsetNormal*0.003;
#if VERA_RAYGEN
#if VERA_KRU
        float4 directSample = asfloat(resolvedDI.Load4((pixel.y*camera.controls.z+pixel.x)*16u));
        local = directSample.rgb;
        directNoise = directSample.w;
#else
        local = asfloat(resolvedDI.Load3((pixel.y*camera.controls.z+pixel.x)*12u));
#endif
#else
        local = localLighting(pixel,a.world,origin,s,v,a.material,seed,filterLight,directNoise);
#endif
    }
#if VERA_DI_MODE != 2 && !VERA_RAYGEN
    float3 unfiltered = local;
    local = filterLocal(local,a.world,s.base_color,n,a.material,tid,filterLight);
#if VERA_KRU || VERA_DI_PASS
    // Estimate stochastic error from the same surface-aware quad filter.
    // No second reservoir lookup or additional shared-memory exchange.
    directNoise = max(directNoise,kruLuma(abs(unfiltered-local))/(.01+kruLuma(unfiltered+local)));
#endif
#endif
#if VERA_NIGHT_COMPUTE && (VERA_OPT_ROUGH || VERA_OPT_MOON)
    // All 32 invocations must finish tile exchanges before the sky/edge exits.
    bool surfacePixel = primitive != 0xffffffffu;
    float3 f = 0;
    if (surfacePixel) f = indirectFresnel(s,saturate(dot(n,v)));
    uint share = shareMask(tid,pixel,primitive,a.world,n,s,f);
#if VERA_OPT_MOON
    bool moonBlocked = adaptiveMoon(tid,share,origin,a.world,surfacePixel && dot(n,sunDirection())>0);
#endif
#if VERA_OPT_ROUGH
    float3 reflection = adaptiveReflection(tid,share,origin,n,t,v,s.specular_roughness,
                                            base,pixel,stratum,seed,f,surfacePixel);
#endif
#endif
    if (!inside) return;
#if VERA_DI_PASS
    uint index = pixel.y*camera.controls.z+pixel.x;
    if (primitive == 0xffffffffu) nextDI[index] = 0;
    else if (scene.indirect.w != 0) resolvedDI.Store4(index*16u,asuint(float4(local,directNoise)));
    else resolvedDI.Store3(index*12u,asuint(local));
#else
    if (primitive == 0xffffffffu) {
#if VERA_RESTIR_GI
        if (writesGI(pixel)) nextGI[giIndex(pixel)] = (PackedGI)0;
#endif
#if VERA_DI_MODE == 1 && !VERA_RAYGEN
        nextDI[pixel.y*camera.controls.z+pixel.x] = 0;
#endif
#if VERA_VOXELS
        if (horizonPixel) {
            float3 radiance = shadeVoxelHorizonRadiance(int2(pixel));
#if VERA_KRU
            if (scene.indirect.w >= 2) rayGuide[pixel] = 0;
            targetColor[pixel] = kruSource(radiance, 0, 0);
#else
            targetColor[pixel] = float4(displayColor(radiance), 1);
#endif
            return;
        }
#endif
        float2 ndc = (float2(pixel)+.5)*2/float2(camera.controls.zw)-1;
        float4 farPoint = mul(scene.inverseVP,float4(ndc,1,1));
        float3 dir = normalize(farPoint.xyz - camera.eyeTime.xyz * farPoint.w);
        targetColor[pixel] = encodeSky(pixel,backdrop(dir));

        return;
    }
#endif
#else
    if (any(pixel >= camera.controls.zw)) return;
    uint primitive = visibilityBuffer.Load(int3(pixel,0));
    if (primitive == 0xffffffffu) {
#if VERA_RESTIR_GI
        if (writesGI(pixel)) nextGI[giIndex(pixel)] = (PackedGI)0;
#endif
#if VERA_KRU
        targetColor[pixel] = encodeSky(pixel,float3(.63,.76,.89));
#else
        targetColor[pixel] = float4(.63,.76,.89,1);
#endif
        return;
    }
#if VERA_VOXELS
    if (primitive == VOXEL_HORIZON_VISIBILITY_ID) {
#if VERA_RESTIR_GI
        if (writesGI(pixel)) nextGI[giIndex(pixel)] = (PackedGI)0;
#endif
        float3 radiance = shadeVoxelHorizonRadiance(int2(pixel));
#if VERA_KRU
        targetColor[pixel] = kruSource(radiance, 0, 0);
#else
        targetColor[pixel] = float4(displayColor(radiance), 1);
#endif
        return;
    }
#endif
    float3 n,t,b;
    Varying a = reconstructSurface(primitive,float4(float2(pixel)+0.5,0,1),n,t,b);
    float3 v = safeNormal(camera.eyeTime.xyz-a.world,float3(0,0,1));
    Surface s = shadedMaterial(a,baseTexture(a.material,a.uv),n,t,b,v);
#if VERA_VOXELS
    voxelApplyL4SkirtAlbedo(a.world, s.geometry_normal, a.material, s.base_color);
#endif
    n = s.geometry_normal;
    t = s.geometry_tangent;
    float3 origin = a.world+s.offsetNormal*0.003;
#endif
#if !VERA_DI_PASS
#if !(VERA_NIGHT_COMPUTE && VERA_OPT_ROUGH)
    float3 r = reflect(-v,n);
    float3 rough = packetCosine(n,t,base,pixel,stratum,1);
    float3 reflDir = safeNormal(lerp(r,rough,sq(s.specular_roughness)),r);
#endif
    float3 giDir = packetCosine(n,t,base,pixel,stratum,3);
#if !VERA_POINT_LIGHTS
    uint seed = pixelSeed(pixel);
#endif
#if VERA_INDEPENDENT_AO
    float3 aoDir = cosineSample(n,t,hash32(seed+camera.controls.y)+31u);
#endif

    // Reduce the material to three weights before traversal. For this
    // variant the direct BRDF is exactly zero on the unlit hemisphere.
#if !(VERA_NIGHT_COMPUTE && (VERA_OPT_ROUGH || VERA_OPT_MOON))
    float3 f = indirectFresnel(s,saturate(dot(n,v)));
#endif
#if VERA_KRU
    float reactive = kruReactivity(s,f);
    // Preserve deterministic local illumination in the exhaustive reference.
    float3 stochasticLocal = 0;
#if VERA_POINT_LIGHTS && VERA_DI_MODE != 2
    stochasticLocal = local;
#endif
    float roughWeight = saturate((s.specular_roughness-.18)*2.5);
#if !VERA_POINT_LIGHTS
    float directNoise = 0;
#endif
#endif
    uint shQ = rtQuality(0), rfQ = rtQuality(1), aoQ = rtQuality(2), giQ = rtQuality(3);
    float3 diffuse = (1-f)*(s.base_weight*s.base_color)*(1-s.base_metalness);
    float3 lit = direct(s,v,sunDirection())*sunlight();
    float3 emission = s.emission_color*s.emission_luminance;
#if VERA_NIGHT_COMPUTE && VERA_OPT_MOON
    if (shQ > 0u && moonBlocked) lit = 0;
#else
    if (shQ > 0u && dot(n,sunDirection())>0) {
#if VERA_NIGHT_COMPUTE
        rayCount(2);
#endif
        if (shQ == 3u) {
            uint shSeed = hash32(seed + camera.controls.y * 0x9e3779b9u);
            float3 s0 = jitterSunDirection(sunDirection(), shSeed + 101u);
            float3 s1 = jitterSunDirection(sunDirection(), shSeed + 211u);
#if VERA_RESTIR_FAST || VERA_POINT_LIGHTS
            float v0 = occludedGI(origin,s0,500) ? 0.0 : 1.0;
            float v1 = occludedGI(origin,s1,500) ? 0.0 : 1.0;
#else
            float v0 = traceScene(origin,s0,500,true,seed).distance >= 0 ? 0.0 : 1.0;
            float v1 = traceScene(origin,s1,500,true,seed+1u).distance >= 0 ? 0.0 : 1.0;
#endif
            lit *= 0.5 * (v0 + v1);
        } else {
            float shDist = shQ == 1u ? 64.0 : 500.0;
#if VERA_RESTIR_FAST || VERA_POINT_LIGHTS
            if (occludedGI(origin,sunDirection(),shDist))
#else
            if (traceScene(origin,sunDirection(),shDist,true,seed).distance>=0)
#endif
                lit = 0;
        }
    }
#endif
    lit += emission;
#if VERA_POINT_LIGHTS
    lit += local;
#endif
#if VERA_INDEPENDENT_AO
    if (aoQ == 2u) {
        Hit ao = traceScene(origin,aoDir,1.3,false,seed);
        diffuse *= ao.distance<0 ? 1 : lerp(0.22,1.0,ao.distance/1.3);
    } else if (aoQ == 1u) {
        Hit ao = traceScene(origin,aoDir,0.8,false,seed);
        diffuse *= ao.distance<0 ? 1 : lerp(0.35,1.0,ao.distance/0.8);
    } else if (aoQ == 3u) {
        Hit a0 = traceScene(origin,aoDir,2.0,false,seed);
        Hit a1 = traceScene(origin,cosineSample(n,t,hash32(seed+camera.controls.y*0x85ebca6bu)+71u),2.0,false,seed+7u);
        float v0 = a0.distance<0 ? 1.0 : lerp(0.18,1.0,a0.distance/2.0);
        float v1 = a1.distance<0 ? 1.0 : lerp(0.18,1.0,a1.distance/2.0);
        diffuse *= 0.5 * (v0 + v1);
    }
#endif

    // Finish both closest-hit queries before fetching either hit's materials.
#if VERA_SER_MODE == 1
    // Group by octant before the first secondary traversal.
    ReorderThread(uint(reflDir.x<0) | (uint(reflDir.y<0)<<1) | (uint(reflDir.z<0)<<2),3u);
#endif
    float3 ambientFallback = lerp(float3(.037,.031,.026),float3(.145,.171,.221),saturate(n.y*.5+.5))*gain(camera.extras.w);
#if !(VERA_NIGHT_COMPUTE && VERA_OPT_ROUGH)
    Hit reflHit = {-1.0,0u,float2(0)};
    bool tracedRefl = false;
#if VERA_NIGHT_COMPUTE && VERA_OPT_ZERO
    if (rfQ > 0u && any(f != 0) && (rfQ > 1u || s.specular_roughness < 0.45)) {
        rayCount(0);
        float rfDist = rfQ == 1u ? 48.0 : (rfQ == 3u ? 500.0 : 250.0);
        reflHit = traceScene(origin,reflDir,rfDist,false,seed);
        tracedRefl = true;
    } else rayCount(5);
#else
    if (rfQ > 0u && (rfQ > 1u || s.specular_roughness < 0.45)) {
#if VERA_NIGHT_COMPUTE
        rayCount(0);
#endif
        float rfDist = rfQ == 1u ? 48.0 : (rfQ == 3u ? 500.0 : 250.0);
        reflHit = traceScene(origin,reflDir,rfDist,false,seed);
        tracedRefl = true;
    }
#endif
#endif
    Hit giHit = {-1.0,0u,float2(0)};
#if VERA_NIGHT_COMPUTE && VERA_OPT_ZERO
    // Skipped pixels still contribute to DI but cannot affect GI history.
    bool traceDiffuse = (giQ > 0u) && (writesGI(pixel) || any(diffuse != 0));
    if (traceDiffuse) {
        rayCount(1);
        giHit = traceScene(origin,giDir,giQ == 1u ? 32.0 : 250.0,false,seed);
    } else rayCount(6);
#else
    if (giQ > 0u) {
#if VERA_NIGHT_COMPUTE
        rayCount(1);
#endif
        giHit = traceScene(origin,giDir,giQ == 1u ? 32.0 : 250.0,false,seed);
    }
#endif
#if VERA_SER_MODE == 2
#if VERA_ACTORS
    uint matKey = giHit.distance<0 ? 0 : 1u+(hitMaterialTagFor(giHit.primitive) & 15u);
#else
    uint matKey = giHit.distance<0 ? 0 : 1u+(attributes[giHit.primitive].prefix.w & 15u);
#endif
    ReorderThread(matKey,5u);
#elif VERA_SER_MODE == 5
    ReorderThread(uint(reflHit.distance>=0) | (uint(giHit.distance>=0)<<1),2u);
#endif
#if !(VERA_NIGHT_COMPUTE && VERA_OPT_ROUGH)
    float3 reflection;
    if (tracedRefl) {
        reflection = shadeRay(origin,reflDir,reflHit);
        if (rfQ == 3u && s.specular_roughness > 0.08) {
            float3 reflDir2 = safeNormal(lerp(r,cosineSample(n,t,hash32(seed+camera.controls.y*0x45d9f3bu)+19u),sq(s.specular_roughness)),r);
            Hit refl2 = traceScene(origin,reflDir2,500,false,seed+5u);
            reflection = 0.5 * (reflection + shadeRay(origin,reflDir2,refl2));
        }
    } else {
        reflection = lerp(.42*sky(r),ambientFallback,s.specular_roughness);
    }
#endif
#if VERA_NIGHT_COMPUTE && VERA_OPT_ZERO
    if (!traceDiffuse && giQ > 0u) {
#if VERA_KRU
        storeRayGuide(pixel,stochasticLocal+roughWeight*reflection*f,s.base_color,n,a.material,a.world);
        targetColor[pixel] = kruSource(reflection*f+lit,reactive,directNoise);
#else
        targetColor[pixel] = float4(displayColor(reflection*f+lit),1);
#endif
        return;
    }
#endif
    float3 gi;
#if VERA_POINT_LIGHTS
#if VERA_SER_MODE == 7
    // Finish reflection first. Only the combined base crosses the GI reorder.
    float3 primary = reflection*f+lit;
#if VERA_ACTORS
    uint giClass = giHit.distance<0 ? 0u : 1u+uint(hitPlainBaseFor(giHit.primitive));
#else
    uint giClass = giHit.distance<0 ? 0u : 1u+uint((attributes[giHit.primitive].prefix.w & plainBaseBit)!=0);
#endif
    ReorderThread(giClass,2u);
#endif
    float3 bounced = 0;
#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
    DeferredShadow shadow = (DeferredShadow)0;
#endif
    if (giQ > 0u) {
        float3 hitNormal, hitDiffuse;
        gi = shadeRay(origin,giDir,giHit,hitNormal,hitDiffuse);
        // Connect only a finite diffuse hit to a lamp. Store the resulting
        // incident radiance in the ordinary GI path, before AO or tone mapping.
        if (giHit.distance>=0 && any(diffuse*hitDiffuse>0)) {
#if VERA_VOXELS_ONLY
            float3 geometric = hitNormal;
#elif VERA_ACTORS
            float3 geometric = hitGeometricNormalFor(giHit.primitive);
#else
            float3 geometric = unpackOct(attributes[giHit.primitive].normals.w);
#endif
            if (dot(geometric,giDir)>0) geometric = -geometric;
#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
            bounced = hitDiffuse * bounceLighting(origin+giDir*giHit.distance,hitNormal,geometric,seed,shadow);
#else
            bounced = hitDiffuse * bounceLighting(origin+giDir*giHit.distance,hitNormal,geometric,seed);
            gi += bounced;
#endif
        }
        if (giQ == 3u) {
            float3 giDir2 = cosineSample(n,t,hash32(seed+camera.controls.y*0x27d4eb2du)+53u);
            Hit gi2 = traceScene(origin,giDir2,250,false,seed+11u);
            gi = 0.5 * (gi + shadeRay(origin,giDir2,gi2));
        }
    } else {
        gi = ambientFallback;
    }
#else
    if (giQ > 0u) {
        gi = shadeRay(origin,giDir,giHit);
        if (giQ == 3u) {
            float3 giDir2 = cosineSample(n,t,hash32(seed+camera.controls.y*0x27d4eb2du)+53u);
            Hit gi2 = traceScene(origin,giDir2,250,false,seed+11u);
            gi = 0.5 * (gi + shadeRay(origin,giDir2,gi2));
        }
    } else {
        gi = ambientFallback;
    }
#endif
#if VERA_RESTIR_GI
    float giNoise = 0;
    float3 result;
    if (giQ > 0u) {
#if VERA_SER_MODE == 7
        result = resampleGI(pixel,a.world,origin,n,giDir,giHit,gi,seed,primary,diffuse,giNoise,a.material);
#elif VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
        result = resampleGI(pixel,a.world,origin,n,giDir,giHit,gi,seed,reflection*f+lit,diffuse,
                            giNoise,a.material,shadow,bounced);
#else
        result = resampleGI(pixel,a.world,origin,n,giDir,giHit,gi,seed,reflection*f+lit,diffuse,
                            giNoise,a.material);
#endif
    } else {
        if (aoQ == 1u) {
            float d = traceScene(origin,giDir,0.8,false,seed).distance;
            diffuse *= d < 0 ? 1.0 : lerp(0.35,1.0,saturate(d/0.8));
        } else if (aoQ == 2u) {
            float d = traceScene(origin,giDir,1.3,false,seed).distance;
            diffuse *= d < 0 ? 1.0 : lerp(0.22,1.0,saturate(d/1.3));
        } else if (aoQ == 3u) {
            uint aoSeed = hash32(seed + camera.controls.y * 0x85ebca6bu);
            float d1 = traceScene(origin,cosineSample(n,t,aoSeed+31u),2.0,false,seed+3u).distance;
            float d2 = traceScene(origin,cosineSample(n,t,aoSeed+71u),2.0,false,seed+7u).distance;
            float a1 = d1 < 0 ? 1.0 : lerp(0.18,1.0,saturate(d1/2.0));
            float a2 = d2 < 0 ? 1.0 : lerp(0.18,1.0,saturate(d2/2.0));
            diffuse *= 0.5 * (a1 + a2);
        }
        result = diffuse*gi+reflection*f+lit;
    }
#if !VERA_KRU
    targetColor[pixel] = float4(giQ > 0u ? result : displayColor(result),1);
#endif
#else
#if !VERA_INDEPENDENT_AO
    // AO measures the first 1.3 m along the same cosine-weighted diffuse ray.
    if (aoQ == 2u) {
        float d = giQ > 0u ? giHit.distance : traceScene(origin,giDir,1.3,false,seed).distance;
        diffuse *= d < 0 ? 1 : lerp(0.22,1.0,saturate(d/1.3));
    } else if (aoQ == 1u) {
        float d = giQ > 0u ? giHit.distance : traceScene(origin,giDir,0.8,false,seed).distance;
        diffuse *= d < 0 ? 1 : lerp(0.35,1.0,saturate(d/0.8));
    } else if (aoQ == 3u) {
        uint aoSeed = hash32(seed + camera.controls.y * 0x85ebca6bu);
        float d1 = traceScene(origin,cosineSample(n,t,aoSeed+31u),2.0,false,seed+3u).distance;
        float d2 = traceScene(origin,cosineSample(n,t,aoSeed+71u),2.0,false,seed+7u).distance;
        float a1 = d1 < 0 ? 1.0 : lerp(0.18,1.0,saturate(d1/2.0));
        float a2 = d2 < 0 ? 1.0 : lerp(0.18,1.0,saturate(d2/2.0));
        if (giQ > 0u) {
            float a0 = giHit.distance < 0 ? 1.0 : lerp(0.18,1.0,saturate(giHit.distance/2.0));
            diffuse *= (a0 + a1 + a2) * (1.0 / 3.0);
        } else {
            diffuse *= 0.5 * (a1 + a2);
        }
    }
#endif
#if VERA_KRU
    float3 result = diffuse*gi+reflection*f+lit;
#if VERA_VOXELS
    if (voxelLodFadeEnabled() && voxelUniforms.horizonEnabled != 0u)
        result = voxelApplyHorizonHaze(a.world, result);
#endif
    float giNoise = .8*kruLuma(diffuse*gi)/(.01+kruLuma(result));
#else
    float3 coherentOut = diffuse*gi+reflection*f+lit;
#if VERA_VOXELS
    if (voxelLodFadeEnabled() && voxelUniforms.horizonEnabled != 0u)
        coherentOut = voxelApplyHorizonHaze(a.world, coherentOut);
#endif
    targetColor[pixel] = float4(displayColor(coherentOut),1);
#endif
#endif
#if VERA_KRU
    float3 indirect = max(result-(reflection*f+lit),0);
    storeRayGuide(pixel,indirect+stochasticLocal+roughWeight*reflection*f,s.base_color,n,a.material,a.world);
    targetColor[pixel] = kruSource(result,reactive,max(giNoise,directNoise));
#endif
#endif
#endif // VERA_CLUSTER_AUDIT
}
