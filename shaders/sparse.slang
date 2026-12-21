// Trace compact batches of actual rays. The second dispatch shades every
// visibility sample independently, sharing only incident lighting.
#include "deferred.slang"
#include "ray_surface.slang"
#include "ray_sampling.slang"
#if VERA_POINT_LIGHTS
// Night keeps two lamp slots per ray site in a second 16-byte record. Each
// holds a light ID, proposal count and age, then its visible weight. The
// resolve adds both slots, so the two reservoirs store half weights. A third
// record accumulates the site's shadowed lamp irradiance over frames.
// A site can instead shadow-test one slot per frame and carry the other
// from the reprojected site (VERA_NIGHT_LAMP_RAYS 1).
// Cost switches, measured on the Raphael iGPU. The moon ray was the costly one.
#ifndef VERA_NIGHT_BOUNCE_EVERY
#define VERA_NIGHT_BOUNCE_EVERY 1 // test the bounce connection at every Nth diffuse hit
#endif
#ifndef VERA_NIGHT_LAMP_RAYS
#define VERA_NIGHT_LAMP_RAYS 2    // 1 tests one lamp slot per frame and carries the other
#endif
#ifndef VERA_NIGHT_MOON_RAY
#define VERA_NIGHT_MOON_RAY 0     // 1 traces moon visibility instead of using the shadow map
#endif
#define VERA_NIGHT_COMPUTE 0
#define VERA_SER_MODE 0
#define VERA_DI_PASS 0
#define VERA_RAYGEN 0
#include "direct_lights.slang"
uint2 lampRecord(uint2 site) { return site+uint2(0,2u*scene.reuse.y); }
// A third record per site keeps the shadowed lamp irradiance at the site,
// accumulated over frames (RGB, then the fresh frame's RGB).
uint2 lampHistoryRecord(uint2 site) { return site+uint2(0,4u*scene.reuse.y); }
float3 nightTint() { return skyTint(); }
#if VERA_TRACE_FIELD
// Choose the lamp for one slot without testing it. The packed word and the
// unshadowed weight are returned for the caller's single shadow query.
Light chooseLamp(float3 p,float3 n,uint2 list,uint slot,uint rng,uint2 prior,bool reuse,
                 out uint packed,out float weight) {
    Light none = {float3(0,1,0),1.0,float3(0),0};
    packed = 0;
    weight = 0;
    // One or two lamps need no selection. Age 1 marks a tested lamp.
    if (list.y<=2) {
        if (slot>=list.y) return none;
        float target;
        Light lamp = evaluateLamp(p,n,lampAt(list,slot),target);
        packed = lamp.slot | (1u<<24);
        weight = target>0 ? 1.0 : 0.0;
        return lamp;
    }
    // Propose four lamps from the receiver's world cell. A short list is
    // enumerated, each lamp standing for one stratum of a uniform PDF.
    LocalReservoir r = (LocalReservoir)0;
    const uint taps = 4;
    uint proposals = min(taps,list.y);
    [unroll] for (uint j=0;j<taps;++j) {
        if (j>=proposals) break;
        uint id;
        float invPdf;
        if (list.y<=taps) {
            id = lampAt(list,j);
            invPdf = float(list.y);
        } else {
            id = sampleLamp(list,rng+j*2,invPdf);
        }
        float target;
        Candidate lamp = scoreLamp(p,n,id,target);
        addLamp(r,lamp,target,invPdf,1,0,rng+j*2+1);
    }
    // Offer the earlier site's lamp. A short memory keeps half of every
    // estimate fresh, so cell-sized blotches fade instead of persisting.
    uint count = min(6u,(prior.x>>16)&255u), age = prior.x>>24;
    if (reuse && count!=0 && age<12) {
        float target;
        Candidate lamp = scoreLamp(p,n,prior.x&65535u,target);
        addLamp(r,lamp,target,2*asfloat(prior.y),count,age+1,rng+33);
    }
    // A blocked winner keeps its proposal count with zero weight.
    packed = r.lamp.slot | (min(r.count,255u)<<16) | (min(r.age,255u)<<24);
    weight = r.selected>0 ? .5*r.sum/(r.selected*float(r.count)) : 0;
    return finishLamp(r.lamp);
}
// An untested slot may keep the earlier site's result for a few frames.
bool carriesLamp(uint2 list,uint slot,uint2 prior) {
    uint count = (prior.x>>16)&255u, age = prior.x>>24;
    if (list.y<=2)
        return slot<list.y && count==0 && age>=1 && age<4 && (prior.x&65535u)==lampAt(list,slot);
    return count!=0 && age<12;
}
#endif
#else
float3 nightTint() { return 1; }
#endif
// Night takes the faint moon's visibility from the shadow map. Daylight with
// point lights uses the modules built with VERA_NIGHT_MOON_RAY, and voxel
// worlds (which have no shadow map) trace the sun at every ray site.
bool tracesSun() {
#if VERA_POINT_LIGHTS && !VERA_NIGHT_MOON_RAY && !VERA_VOXELS
    return false;
#else
    return true;
#endif
}

[[vk::binding(28,0)]] [[vk::image_format("rgba32ui")]] RWTexture2D<uint4> field;
[[vk::binding(17,0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> targetColor;

uint packPair(float2 v) {
    return spirv_asm { result:$$uint = OpExtInst glsl450 58 $v };
}
float2 unpackPair(uint v) {
    return spirv_asm { result:$$float2 = OpExtInst glsl450 62 $v };
}

#if VERA_TRACE_FIELD
float nearVisibility(float distance) {
    return distance < 0 ? 1 : lerp(.22,1,saturate(distance/1.3));
}

[shader("compute")]
[numthreads(8,4,1)]
void csFull(uint3 group : SV_GroupID, uint tid : SV_GroupIndex) {
    uint2 extent = scene.sparseExtents.xy;
    uint2 start = uint2(0,(camera.controls.y&1u)*scene.reuse.y);
    uint2 base = group.xy*uint2(8,4);
    uint stratum = tid/8u;
    uint2 corner = base+2u*uint2(tid%4u,(tid%8u)/4u);
    uint key = stratum ^ pixelSeed(corner);
    uint2 cell = corner+uint2(key&1u,(key>>1u)&1u);
    if (any(cell>=extent)) return;

    uint2 step = uint2(scene.indirect.yz);
    uint2 pixel = min(cell*step+scene.sparseOffsets.xy, camera.controls.zw-1);
    uint primitive = visibilityBuffer.Load(int3(pixel,0));
#if VERA_VOXELS
    if (primitive == 0xffffffffu || primitive == VOXEL_HORIZON_VISIBILITY_ID) {
#else
    if (primitive == 0xffffffffu) {
#endif
        field[start+cell] = 0;
#if VERA_POINT_LIGHTS
        field[lampRecord(start+cell)] = 0;
        field[lampHistoryRecord(start+cell)] = 0;
#endif
        return;
    }
    float3 n,t,b;
    Varying a = reconstructSurface(primitive,float4(float2(pixel)+.5,0,1),n,t,b);
    float3 v = safeNormal(camera.eyeTime.xyz-a.world,float3(0,0,1));
    Surface s = shadedMaterial(a,baseTexture(a.material,a.uv),n,t,b,v);
    n = s.geometry_normal;
    t = s.geometry_tangent;
    float3 origin = a.world+s.offsetNormal*.003;
    uint seed = pixelSeed(pixel);
    float3 r = reflect(-v,n);
    float3 reflDir = safeNormal(lerp(r,packetCosine(n,t,base,pixel,stratum,1),sq(s.specular_roughness)),r);
    float3 giDir = packetCosine(n,t,base,pixel,stratum,3);
    uint shQ = rtQuality(0), rfQ = rtQuality(1), aoQ = rtQuality(2), giQ = rtQuality(3);
    bool checkerTrace = ((cell.x ^ cell.y ^ camera.controls.y) & 1u) == 0u;
#if VERA_POINT_LIGHTS
    uint2 lampList = lightCell(a.world);
    uint4 priorLamps = 0;
    bool reuseLamps = false;
    float3 lampHistory = 0;
#endif
    // Reproject into the preceding sparse lattice first so Low quality tiers
    // can safely skip alternating checkerboard rays when history has support.
    float support = 0;
    float3 reprojLight = 0, reprojGloss = 0;
    float reprojSun = 0;
    if (scene.reuse.x!=0) {
#if VERA_ACTORS
        ReceiverReprojection rr = reprojectReceiver(pixel,a.world);
        float2 uv = rr.uv;
        float prevW = rr.depth;
        bool reprojected = rr.valid;
#else
        float4 prev = mul(scene.previousJitteredVP,float4(a.world,1));
        float2 uv = prev.xy/max(prev.w,1e-6)*.5+.5;
        float prevW = prev.w;
        bool reprojected = prev.w>0;
#endif
        float2 raster = uv*camera.controls.zw-.5;
        float2 q = (raster-float2(scene.sparseOffsets.zw))/float2(scene.reuse.zw);
        if (reprojected && all(uv>=0) && all(uv<1)) {
            int2 baseCell = int2(floor(q));
            float2 f = frac(q);
            float total = 0;
            float3 light = 0, gloss = 0;
            float sunAcc = 0;
            [unroll] for (int i=0;i<4;i++) {
                int2 delta = int2(i&1, i>>1);
                uint2 prior = uint2(clamp(baseCell+delta,0,int2(scene.sparseExtents.zw)-1));
                prior.y += scene.reuse.y-start.y;
                uint4 data = field[prior];
                float signedZ = unpackPair(data.w&65535u).x;
                float oldZ = abs(signedZ);
                float relative = abs(oldZ-prevW)/prevW;
                float2 xy = lerp(1-f,f,float2(delta));
                float weight = xy.x*xy.y*saturate(1-18*relative)*saturate(5*dot(n,normalDI(data.w>>16))-4);
                float2 pair = unpackPair(data.y);
                light += float3(unpackPair(data.x),pair.x)*weight;
                gloss += float3(pair.y,unpackPair(data.z))*weight;
                sunAcc += signedZ > 0 ? weight : 0;
#if VERA_POINT_LIGHTS
                uint4 lit = field[lampHistoryRecord(prior)];
                lampHistory += float3(unpackPair(lit.x),unpackPair(lit.y).x)*weight;
#endif
                total += weight;
            }
            // Low coverage reduces trust instead of amplifying one weak tap.
            support = saturate(total/.24);
            float norm = rcp(max(.0001,total));
            reprojLight = light*norm;
            reprojGloss = gloss*norm;
            reprojSun = sunAcc*norm;
#if VERA_POINT_LIGHTS
            lampHistory *= norm;
            // The nearest earlier site offers its lamps to the new reservoirs.
            if (lampList.y>0) {
                uint2 prior = uint2(clamp(int2(floor(q+.5)),0,int2(scene.sparseExtents.zw)-1));
                prior.y += scene.reuse.y-start.y;
                uint4 surface = field[prior];
                float oldZ = abs(unpackPair(surface.w&65535u).x);
                reuseLamps = abs(oldZ-prevW)<.03*prevW && dot(normalDI(surface.w>>16),n)>.92;
                priorLamps = field[lampRecord(prior)];
            }
#endif
        }
    }

    bool blocked = false;
    if (tracesSun() && shQ > 0u) {
        blocked = true;
        if (dot(n,sunDirection())>0) {
            if (shQ == 2u) {
                blocked = occludedGI(origin,sunDirection(),500);
            } else if (shQ == 1u) {
                if (checkerTrace || support < 0.25)
                    blocked = occludedGI(origin,sunDirection(),64);
                else
                    blocked = reprojSun < 0.5;
            } else {
                uint shSeed = hash32(seed + camera.controls.y * 0x9e3779b9u);
                bool b0 = occludedGI(origin,jitterSunDirection(sunDirection(), shSeed + 101u),500);
                bool b1 = occludedGI(origin,jitterSunDirection(sunDirection(), shSeed + 211u),500);
                blocked = (b0 == b1) ? b0 : ((shSeed & 1u) != 0u);
            }
        }
    }

    float3 ambient = lerp(float3(.037,.031,.026),float3(.145,.171,.221),saturate(n.y*.5+.5))*nightTint();
    Hit refl = {-1.0, 0u, float2(0)};
    bool tracedRefl = false;
    float3 specular = 0;
    if (rfQ == 2u) {
        refl = traceScene(origin,reflDir,250,false,seed);
        specular = shadeRay(origin,reflDir,refl);
        tracedRefl = true;
    } else if (rfQ == 1u && s.specular_roughness < 0.45) {
        refl = traceScene(origin,reflDir,48,false,seed);
        specular = shadeRay(origin,reflDir,refl);
        tracedRefl = true;
    } else if (rfQ == 3u) {
        refl = traceScene(origin,reflDir,500,false,seed);
        specular = shadeRay(origin,reflDir,refl);
        if (s.specular_roughness > 0.08) {
            float3 reflDir2 = safeNormal(lerp(r,cosineSample(n,t,hash32(seed+camera.controls.y*0x45d9f3bu)+19u),sq(s.specular_roughness)),r);
            Hit refl2 = traceScene(origin,reflDir2,500,false,seed+5u);
            specular = 0.5 * (specular + shadeRay(origin,reflDir2,refl2));
        }
        tracedRefl = true;
    }

    Hit gi = {-1.0, 0u, float2(0)};
    bool tracedGI = false;
    float3 giRadiance = 0;
    if (giQ == 2u) {
        gi = traceScene(origin,giDir,250,false,seed);
        tracedGI = true;
    } else if (giQ == 1u && (checkerTrace || support < 0.25)) {
        gi = traceScene(origin,giDir,32,false,seed);
        tracedGI = true;
    } else if (giQ == 3u) {
        gi = traceScene(origin,giDir,250,false,seed);
        tracedGI = true;
    }

    float ao = 1.0;
    if (aoQ == 2u) {
        if (tracedGI)
            ao = nearVisibility(gi.distance);
        else
            ao = nearVisibility(traceScene(origin,giDir,1.3,false,seed).distance);
    } else if (aoQ == 1u) {
        float d = tracedGI ? gi.distance : traceScene(origin,giDir,0.8,false,seed).distance;
        ao = d < 0 ? 1.0 : lerp(.35, 1.0, saturate(d / 0.8));
    } else if (aoQ == 3u) {
        uint aoSeed = hash32(seed + camera.controls.y * 0x85ebca6bu);
        float d1 = traceScene(origin,cosineSample(n,t,aoSeed+31u),2.0,false,seed+3u).distance;
        float d2 = traceScene(origin,cosineSample(n,t,aoSeed+71u),2.0,false,seed+7u).distance;
        float a1 = d1 < 0 ? 1.0 : lerp(.18, 1.0, saturate(d1 / 2.0));
        float a2 = d2 < 0 ? 1.0 : lerp(.18, 1.0, saturate(d2 / 2.0));
        if (tracedGI) {
            float a0 = gi.distance < 0 ? 1.0 : lerp(.18, 1.0, saturate(gi.distance / 2.0));
            ao = (a0 + a1 + a2) * (1.0 / 3.0);
        } else {
            ao = 0.5 * (a1 + a2);
        }
    }

    float3 irradiance;
    if (tracedGI) {
#if VERA_POINT_LIGHTS
        // Connect a finite diffuse hit to one lamp, as the full-rate kernel does.
        float3 hitNormal, hitDiffuse;
        giRadiance = shadeRay(origin,giDir,gi,hitNormal,hitDiffuse);
        // Optionally test the connection at every Nth hit. The history clamp then loses some light.
        const uint every = VERA_NIGHT_BOUNCE_EVERY;
        if (gi.distance>=0 && any(hitDiffuse>0) && hash32(seed+camera.controls.y*0x68e31da4u)%every==0) {
#if VERA_VOXELS || !VERA_COMPACT_HITS
            float3 geometric = hitNormal;
#elif VERA_ACTORS
            float3 geometric = hitGeometricNormalFor(gi.primitive);
#else
            float3 geometric = unpackOct(attributes[gi.primitive].normals.w);
#endif
            if (dot(geometric,giDir)>0) geometric = -geometric;
            giRadiance += float(every)*hitDiffuse*
                          bounceLighting(origin+giDir*gi.distance,hitNormal,geometric,seed);
        }
#else
        giRadiance = shadeRay(origin,giDir,gi);
#endif
        if (giQ == 3u) {
            float3 giDir2 = cosineSample(n,t,hash32(seed+camera.controls.y*0x27d4eb2du)+53u);
            Hit gi2 = traceScene(origin,giDir2,250,false,seed+11u);
            giRadiance = 0.5 * (giRadiance + shadeRay(origin,giDir2,gi2));
        }
        irradiance = giRadiance * ao;
    } else if (giQ == 1u) {
        irradiance = reprojLight;
    } else {
        irradiance = ambient * gain(camera.extras.w) * ao;
    }

    if (!tracedRefl)
        specular = lerp(.42*sky(r), ambient*gain(camera.extras.w)*ao, s.specular_roughness);

    // On a turn, newly visible sites have no history. Seed them with a
    // sky/ground estimate so a single colored hit cannot light a whole cell.
    // A rough reflection already samples a second direction for local AO.
    float reflVis = tracedRefl ? nearVisibility(refl.distance) : ao;
    float visibility = aoQ == 0u ? 1.0 : lerp(ao,reflVis,.42*s.specular_roughness);
    float3 diffuseBase = ambient*gain(camera.extras.w)*visibility;
    float3 reflectionBase = lerp(.42*sky(r),diffuseBase,s.specular_roughness);
    if (support > 0) {
        diffuseBase = lerp(diffuseBase,reprojLight,support);
        reflectionBase = lerp(reflectionBase,reprojGloss,support);
    }
    // Limit bright excursions with one scale for RGB. Consistent hits can
    // build up over time as the accepted lighting raises the threshold.
    float3 delta = irradiance-diffuseBase;
    float peak = max(.0001,max(delta.x,max(delta.y,delta.z)));
    float allowance = (.035+1.35*kruLuma(diffuseBase))*(1+2.5*support);
    irradiance = diffuseBase+delta*(saturate(allowance/peak)*lerp(.24,.09,support));
    specular = lerp(specular,reflectionBase,lerp(.82,.89,support)*saturate(2.4*s.specular_roughness));
    // Each cell uses 16 bytes. Depth sign stores shadow visibility, zero means sky.
    float z = mul(camera.viewProjection,float4(a.world,1)).w;
    field[start+cell] = uint4(packPair(min(irradiance.rg,65504)),
                        packPair(min(float2(irradiance.b,specular.r),65504)),
                        packPair(min(specular.gb,65504)),
                        (packPair(float2(blocked ? -z : z,0)) & 65535u) | (packDI(n,0)<<16));
#if VERA_POINT_LIGHTS
    uint lampSeed = hash32(seed ^ (camera.controls.y*0x9e3779b9u) ^ 0x92a25fd9u);
    // Alternate the tested slot in a checkerboard that flips every frame.
    uint tested = (camera.controls.y+cell.x+cell.y)&1u;
    uint4 lampOut = 0;
    [loop] for (uint k=0;k<2;++k) {
        uint2 prior = k==0 ? priorLamps.xy : priorLamps.zw;
        uint2 slot;
        if (VERA_NIGHT_LAMP_RAYS<2 && k!=tested && reuseLamps && carriesLamp(lampList,k,prior)) {
            slot = uint2(prior.x+(1u<<24),prior.y);
        } else {
            float weight;
            Light lamp = chooseLamp(a.world,n,lampList,k,lampSeed^(k*0x5bd1e995u),prior,reuseLamps,
                                    slot.x,weight);
            if (weight>0 && !lampVisible(a.world,origin,lamp)) weight = 0;
            slot.y = asuint(weight);
        }
        if (k==0) lampOut.xy = slot; else lampOut.zw = slot;
    }
    field[lampRecord(start+cell)] = lampOut;
    // Lamp selection and visibility vary from frame to frame. Accumulate
    // the site's lamp irradiance like its indirect light, reprojected with
    // the same depth and normal weights. The resolve keeps each pixel's own
    // falloff and BRDF and takes the level from this history. Without it,
    // camera motion cuts KRU history short and the interpolated sites show
    // as grid-sized blotches that KRU's 3x3 clamp cannot reject.
    float3 fresh = 0;
    [unroll] for (int k=0;k<2;k++) {
        float W = asfloat(k==0 ? lampOut.y : lampOut.w);
        if (W>0) {
            float target;
            Light lamp = evaluateLamp(a.world,n,(k==0 ? lampOut.x : lampOut.z)&65535u,target);
            if (target>0) fresh += lamp.radiance*(W*saturate(dot(n,lamp.direction)));
        }
    }
    fresh = min(fresh,65504);
    float3 accumulated = lerp(fresh,lampHistory,.85*support);
    field[lampHistoryRecord(start+cell)] = uint4(packPair(accumulated.rg),packPair(float2(accumulated.b,fresh.r)),
                                                 packPair(fresh.gb),0);
#endif
}
#else
// Reconstruct direct light from the raster map at the actual receiver.
// Bilinear weights preserve fine edges when the four nearby rays disagree.
float rasterSun(float3 p, float3 normal) {
#if VERA_MIXED
    // No raster shadow map in the voxel renderer. Coverage below the
    // support threshold falls back to unoccluded light.
    return 1;
#else
    // The sun uses an orthographic projection (w = 1).
    float3 ndc = mul(scene.shadowVP,float4(p,1)).xyz;
    float2 uv = ndc.xy*.5+.5;
    if (any(uv<0) || any(uv>1) || ndc.z<=0 || ndc.z>=1) return 1;
    uint width, height;
    shadowDepth.GetDimensions(width,height);
    float2 f = frac(uv*float2(width,height)-.5);
    // One gather, reordered into two rows. A smaller bias on receivers
    // facing the sun keeps small contact shadows attached to their casters.
    float4 z = shadowDepth.GatherRed(uv).wzxy;
    float cosine = abs(dot(normal,sunDirection()));
    float bias = min(.00065,.00006+.00016*(1-cosine)/max(cosine,.05));
    float4 lit = step(ndc.z-bias,z);
    return lerp(lerp(lit.x,lit.y,f.x),lerp(lit.z,lit.w,f.x),f.y);
#endif
}

[shader("compute")]
[numthreads(8,8,1)]
void csFull(uint3 id : SV_DispatchThreadID) {
    uint2 pixel = id.xy;
    if (any(pixel>=camera.controls.zw)) return;
    uint primitive = visibilityBuffer.Load(int3(pixel,0));
    if (primitive == 0xffffffffu) {
#if VERA_POINT_LIGHTS
        float2 ndc = (float2(pixel)+.5)*2/float2(camera.controls.zw)-1;
        float4 farPoint = mul(scene.inverseVP,float4(ndc,1,1));
        float3 dir = normalize(farPoint.xyz-camera.eyeTime.xyz*farPoint.w);
        targetColor[pixel] = kruSource(sceneColor(backdrop(dir)),0,0);
#else
        targetColor[pixel] = kruSource(sceneColor(float3(.63,.76,.89)),0,0);
#endif
        return;
    }
#if VERA_VOXELS
    if (primitive == VOXEL_HORIZON_VISIBILITY_ID) {
        targetColor[pixel] = kruSource(shadeVoxelHorizonRadiance(int2(pixel)), 0, 0);
        return;
    }
#endif
    float3 n,t,b;
    Varying a = reconstructSurface(primitive,float4(float2(pixel)+.5,0,1),n,t,b);
    float3 v = safeNormal(camera.eyeTime.xyz-a.world,float3(0,0,1));
    Surface s = shadedMaterial(a,baseTexture(a.material,a.uv),n,t,b,v);
#if VERA_VOXELS
    voxelApplyL4SkirtAlbedo(a.world, s.geometry_normal, a.material, s.base_color);
#endif
    n = s.geometry_normal;

    uint2 extent = scene.sparseExtents.xy;
    uint2 start = uint2(0,(camera.controls.y&1u)*scene.reuse.y);
    uint2 step = uint2(scene.indirect.yz);
    float2 grid = (float2(pixel)-float2(scene.sparseOffsets.xy))/float2(step);
    int2 base = int2(floor(grid));
    float2 uv = frac(grid);
    float z = mul(camera.viewProjection,float4(a.world,1)).w;
    // At grazing incidence a few input pixels can span a large depth range.
    float invZ = rcp(max(.003,z*lerp(.09,.025,abs(dot(v,n)))));
    float weight = 0, sun = 0, enclosure = 0;
    float3 irradiance = 0, specular = 0;
#if VERA_POINT_LIGHTS
    float3 local = 0, loose = 0, lampLevel = 0, lampFresh = 0;
#endif
    [unroll] for (int i=0;i<4;i++) {
        int2 offset = int2(i&1,i>>1);
        uint2 site = start+uint2(clamp(base+offset,0,int2(extent)-1));
        uint4 data = field[site];
        float sampleZ = unpackPair(data.w&65535u).x;
        float3 sampleN = normalDI(data.w>>16);
        float dz = (abs(sampleZ)-z)*invZ;
        float2 xy = lerp(1-uv,uv,float2(offset));
        // A short depth discontinuity suggests a recessed surface, but a
        // distant foreground silhouette must not darken the background.
        float gap = z-abs(sampleZ);
        enclosure += xy.x*xy.y*saturate(-dz)*saturate(1-gap/1.3)*float(sampleZ!=0);
        float w = xy.x*xy.y*saturate(3*dot(n,sampleN)-2)*saturate(1-dz*dz);
        float2 pair = unpackPair(data.y);
        irradiance += float3(unpackPair(data.x),pair.x)*w;
        specular += float3(pair.y,unpackPair(data.z))*w;
        sun += sampleZ>0 ? w : 0;
        weight += w;
#if VERA_POINT_LIGHTS
        // Each nearby site contributes its own shadow-tested lamp. Falloff
        // and the BRDF are evaluated again at this pixel.
        uint4 h = field[lampRecord(site)];
        [unroll] for (int k=0;k<2;k++) {
            float W = asfloat(k==0 ? h.y : h.w);
            if (W>0) {
                float target;
                Light lamp = evaluateLamp(a.world,n,(k==0 ? h.x : h.z)&65535u,target);
                if (target>0) {
                    float3 lit = direct(s,v,lamp.direction)*lamp.radiance*W;
                    local += lit*w;
                    loose += lit*(xy.x*xy.y);
                }
            }
        }
        uint4 level = field[lampHistoryRecord(site)];
        float2 mixed = unpackPair(level.y);
        lampLevel += float3(unpackPair(level.x),mixed.x)*w;
        lampFresh += float3(mixed.y,unpackPair(level.z))*w;
#endif
    }
    float shadow = 0;
    if (dot(n,sunDirection())>0) {
        float mapSun = rasterSun(a.world,s.offsetNormal);
        // A quarter of a cell's support is sufficient for direct visibility.
        // Preserve thin blockers in the map. Trust a consistent ray shadow
        // when the map misses a caster or lies outside its coverage.
        if (!tracesSun() || rtQuality(0) == 0u) {
            shadow = mapSun;
        } else {
            float raySun = (sun+mapSun*max(0,.25-weight))/max(.25,weight);
            float disagreement = 4*raySun*(1-raySun);
            shadow = lerp(raySun,mapSun,mapSun<raySun ? 1 : .95*disagreement);
        }
    }
    // Below half coverage, fill only the missing indirect light. The
    // rasterized normal picks a ground/sky gradient, nearby occluders
    // dim it, and smooth surfaces retain a directional reflection.
    float fill = max(0,.5-weight);
    float total = max(.5,weight);
    float ao = rtQuality(2) == 0u ? 1.0 : (1-.75*enclosure);
    float hemi = saturate(n.y*.5+.5);
    float3 ambient = lerp(float3(.034,.029,.026),float3(.12,.167,.23),hemi)*nightTint()*gain(camera.extras.w);
    irradiance += ambient*(ao*fill);
    specular += lerp(sky(reflect(-v,n))*.33,ambient,s.specular_roughness)*(ao*fill);
    float3 f = indirectFresnel(s,saturate(dot(n,v)));
    float3 diffuse = (1-f)*s.base_weight*s.base_color*(1-s.base_metalness);
    float3 light = direct(s,v,sunDirection())*sunlight()*shadow;
    float3 result = (diffuse*irradiance + f*specular)/total + light;
    result += s.emission_color*s.emission_luminance;
    float noise = .66+.20*kruLuma(diffuse*irradiance)/(.01+total*kruLuma(result));
#if VERA_POINT_LIGHTS
    // Weighted mean over the nearby sites of their two lamp slots.
    // A thin or grazing surface can miss every matching site. Borrow the
    // neighbors' lamps there, still shaded with this pixel's own normal.
    local = lerp(loose,local/max(.001,weight),saturate(4*weight));
    // Scale this frame's per-pixel lamp shading to the sites' accumulated
    // irradiance. The scale is capped at 4, so where every fresh lamp was
    // blocked (or nearly so) the uncovered remainder of the accumulated
    // irradiance is lit as diffuse irradiance with this pixel's albedo.
    // Lamp irradiance carries no 1/pi, unlike the indirect irradiance above.
    float3 ratio = min(4,lampLevel/max(lampFresh,1e-5));
    float3 missing = max(0,lampLevel-lampFresh*ratio)/max(.001,weight);
    float trust = saturate(4*weight);
    local = lerp(local,local*ratio,trust) + diffuse*missing*(invPi*trust);
    result += local;
    noise = min(1,noise+.3*kruLuma(local)/(.01+kruLuma(result)));
#endif
#if VERA_VOXELS
    if (voxelLodFadeEnabled() && voxelUniforms.horizonEnabled != 0u)
        result = voxelApplyHorizonHaze(a.world, result);
#endif
    targetColor[pixel] = kruSource(result,kruReactivity(s,f),noise);
}
#endif
