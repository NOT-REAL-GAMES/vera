// Trace compact batches of actual rays. The second dispatch shades every
// visibility sample independently, sharing only incident lighting.
#include "deferred.slang"
#include "ray_surface.slang"
#include "ray_sampling.slang"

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
    if (primitive == 0xffffffffu) {
        field[start+cell] = 0;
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
    bool blocked = true;
    if (dot(n,sunDirection())>0)
        blocked = occludedGI(origin,sunDirection(),500);
    Hit refl = traceScene(origin,reflDir,250,false,seed);
    Hit gi = traceScene(origin,giDir,250,false,seed);
    float3 specular = shadeRay(origin,reflDir,refl);
    float ao = nearVisibility(gi.distance);
    float3 irradiance = shadeRay(origin,giDir,gi)*ao;

    // On a turn, newly visible sites have no history. Seed them with a
    // sky/ground estimate so a single colored hit cannot light a whole cell.
    // A rough reflection already samples a second direction for local AO.
    float visibility = lerp(ao,nearVisibility(refl.distance),.42*s.specular_roughness);
    float3 ambient = lerp(float3(.037,.031,.026),float3(.145,.171,.221),saturate(n.y*.5+.5));
    float3 diffuseBase = ambient*gain(camera.extras.w)*visibility;
    float3 reflectionBase = lerp(.42*sky(r),diffuseBase,s.specular_roughness);
    float support = 0;
    // Reproject the fresh ray origin into the preceding sparse lattice.
    // Keep the shadow test current. Limit history for view-dependent lobes.
    if (scene.reuse.x!=0) {
        float4 prev = mul(scene.previousJitteredVP,float4(a.world,1));
        float2 uv = prev.xy/max(prev.w,1e-6)*.5+.5;
        float2 raster = uv*camera.controls.zw-.5;
        float2 q = (raster-float2(scene.sparseOffsets.zw))/float2(scene.reuse.zw);
        if (prev.w>0 && all(uv>=0) && all(uv<1)) {
            int2 baseCell = int2(floor(q));
            float2 f = frac(q);
            float total = 0;
            float3 light = 0, gloss = 0;
            [unroll] for (int i=0;i<4;i++) {
                int2 delta = int2(i&1, i>>1);
                uint2 prior = uint2(clamp(baseCell+delta,0,int2(scene.sparseExtents.zw)-1));
                prior.y += scene.reuse.y-start.y;
                uint4 data = field[prior];
                float oldZ = abs(unpackPair(data.w&65535u).x);
                float relative = abs(oldZ-prev.w)/prev.w;
                float2 xy = lerp(1-f,f,float2(delta));
                float weight = xy.x*xy.y*saturate(1-18*relative)*saturate(5*dot(n,normalDI(data.w>>16))-4);
                float2 pair = unpackPair(data.y);
                light += float3(unpackPair(data.x),pair.x)*weight;
                gloss += float3(pair.y,unpackPair(data.z))*weight;
                total += weight;
            }
            // Low coverage reduces trust instead of amplifying one weak tap.
            support = saturate(total/.24);
            float norm = rcp(max(.0001,total));
            diffuseBase = lerp(diffuseBase,light*norm,support);
            reflectionBase = lerp(reflectionBase,gloss*norm,support);
        }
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
}
#else
// Reconstruct direct light from the raster map at the actual receiver.
// Bilinear weights preserve fine edges when the four nearby rays disagree.
float rasterSun(float3 p, float3 normal) {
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
}

[shader("compute")]
[numthreads(8,8,1)]
void csFull(uint3 id : SV_DispatchThreadID) {
    uint2 pixel = id.xy;
    if (any(pixel>=camera.controls.zw)) return;
    uint primitive = visibilityBuffer.Load(int3(pixel,0));
    if (primitive == 0xffffffffu) {
        targetColor[pixel] = kruSource(sceneColor(float3(.63,.76,.89)),0,0);
        return;
    }
    float3 n,t,b;
    Varying a = reconstructSurface(primitive,float4(float2(pixel)+.5,0,1),n,t,b);
    float3 v = safeNormal(camera.eyeTime.xyz-a.world,float3(0,0,1));
    Surface s = shadedMaterial(a,baseTexture(a.material,a.uv),n,t,b,v);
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
    [unroll] for (int i=0;i<4;i++) {
        int2 offset = int2(i&1,i>>1);
        uint4 data = field[start+uint2(clamp(base+offset,0,int2(extent)-1))];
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
    }
    float shadow = 0;
    if (dot(n,sunDirection())>0) {
        float mapSun = rasterSun(a.world,s.offsetNormal);
        // A quarter of a cell's support is sufficient for direct visibility.
        // Preserve thin blockers in the map. Trust a consistent ray shadow
        // when the map misses a caster or lies outside its coverage.
        float raySun = (sun+mapSun*max(0,.25-weight))/max(.25,weight);
        float disagreement = 4*raySun*(1-raySun);
        shadow = lerp(raySun,mapSun,mapSun<raySun ? 1 : .95*disagreement);
    }
    // Below half coverage, fill only the missing indirect light. The
    // rasterized normal picks a ground/sky gradient, nearby occluders
    // dim it, and smooth surfaces retain a directional reflection.
    float fill = max(0,.5-weight);
    float total = max(.5,weight);
    float ao = 1-.75*enclosure;
    float hemi = saturate(n.y*.5+.5);
    float3 ambient = lerp(float3(.034,.029,.026),float3(.12,.167,.23),hemi)*gain(camera.extras.w);
    irradiance += ambient*(ao*fill);
    specular += lerp(sky(reflect(-v,n))*.33,ambient,s.specular_roughness)*(ao*fill);
    float3 f = indirectFresnel(s,saturate(dot(n,v)));
    float3 diffuse = (1-f)*s.base_weight*s.base_color*(1-s.base_metalness);
    float3 light = direct(s,v,sunDirection())*sunlight()*shadow;
    float3 result = (diffuse*irradiance + f*specular)/total + light;
    result += s.emission_color*s.emission_luminance;
    float noise = .66+.20*kruLuma(diffuse*irradiance)/(.01+total*kruLuma(result));
    targetColor[pixel] = kruSource(result,kruReactivity(s,f),noise);
}
#endif
