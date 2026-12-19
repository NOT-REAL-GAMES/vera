// Clustered local lights for the full-rate kernel. See src/light_grid.hpp.
// Mode 0 = fresh RIS, 1 = spatiotemporal ReSTIR DI, 2 = exhaustive reference.
[[vk::binding(20,0)]] ByteAddressBuffer lights;
#if VERA_DI_MODE == 1
// Linear clip W, material + octahedral normal, light ID + M + age, normalization.
[[vk::binding(21,0)]] StructuredBuffer<uint4> previousDI;
[[vk::binding(22,0)]] RWStructuredBuffer<uint4> nextDI;
#endif

// The grid and its lamps live in world space. Voxel worlds shade relative to
// the camera, so their grid is anchored near the lamps and shifted per frame.
float3 lampSpace(float3 p) {
#if VERA_VOXELS_ONLY
    return p + voxelUniforms.lightShift;
#else
    return p;
#endif
}

uint2 lightCell(float3 p) {
    p = lampSpace(p);
    float4 bounds = asfloat(lights.Load4(0));
    uint4 grid = lights.Load4(16);
    int3 c = int3(floor((p - bounds.xyz)*bounds.w));
    if (any(c < 0) || any(c >= int3(grid.xyz))) return 0;
    uint index = c.x + grid.x*(c.y + grid.y*c.z);
    return lights.Load2(grid.w + index*8);
}

Light evaluateLamp(float3 p, float3 n, uint id, out float target) {
    float4 data = asfloat(lights.Load4(32+id*32));
    float4 color = asfloat(lights.Load4(48+id*32));
    float3 delta = data.xyz - lampSpace(p);
    float d2 = max(1e-8,dot(delta,delta));
    float3 dir = delta * rsqrt(d2);
    float falloff = sq(saturate(1-sq(d2*data.w))) / (d2+.16);
    target = color.w * falloff * saturate(dot(n,dir));
    Light light = {dir,sqrt(d2),color.xyz*falloff,id};
    return light;
}

#if VERA_OPT_LEAN
struct Candidate {
    float3 direction;
    float d2;
    float3 color;
    float falloff;
    uint slot;
};
Candidate scoreLamp(float3 p,float3 n,uint id,out float target) {
    float4 data = asfloat(lights.Load4(32+id*32));
    float4 color = asfloat(lights.Load4(48+id*32));
    float3 delta = data.xyz - lampSpace(p);
    float d2 = max(1e-8,dot(delta,delta));
    float3 dir = delta * rsqrt(d2);
    float falloff = sq(saturate(1-sq(d2*data.w))) / (d2+.16);
    target = color.w * falloff * saturate(dot(n,dir));
    Candidate c = {dir,d2,color.xyz,falloff,id};
    return c;
}
Light finishLamp(Candidate c) {
    Light lamp = {c.direction,sqrt(c.d2),c.color*c.falloff,c.slot};
    return lamp;
}
#else
typedef Light Candidate;
Candidate scoreLamp(float3 p,float3 n,uint id,out float target) {
    return evaluateLamp(p,n,id,target);
}
Light finishLamp(Light c) { return c; }
#endif

struct LocalReservoir {
    Candidate lamp;
    float sum;
    float selected;
    uint count;
    uint age;
};
uint diMaterialKey(uint material) {
#if VERA_ACTORS
    return actorMaterial(material) ? (0x8000u | (material & 0x7fffu)) : material;
#else
    return material;
#endif
}

void addLamp(inout LocalReservoir r, Candidate lamp, float target, float scale, uint count, uint age, uint seed) {
    r.count += count;
    if (selectLocal(r.sum, target*scale*float(count), seed)) {
        r.lamp = lamp;
        r.selected = target;
        r.age = age;
    }
}

#if VERA_DI_MODE == 1
void reuseLamp(inout LocalReservoir r, int2 source, float depth, float3 p, float3 n,
               uint material, uint maxCount, uint seed) {
    if (any(source<0) || any(source>=int2(camera.controls.zw))) return;
    uint4 h = previousDI[source.y*camera.controls.z+source.x];
    uint count = min(maxCount,(h.z>>16)&255u);
    uint age = h.z>>24;
    if (count==0 || age>=12 || (h.y>>16)!=material || abs(asfloat(h.x)-depth)>.015*depth ||
        dot(normalDI(h.y),n)<.92) return;
    if (h.w == 0u) {
        rayCount(12);
#if VERA_OPT_BLOCKED
        // A blocked sample still contributes its capped proposal count.
        r.count += count;
        return;
#endif
    }
    float target;
    Candidate lamp = scoreLamp(p,n,h.z&65535u,target);
    addLamp(r,lamp,target,asfloat(h.w),count,age+1,seed);
}
#endif

bool lampVisible(float3 p, float3 origin, Light lamp) {
    // Aim from the offset receiver at the exact center of the finite segment.
    float3 d = p-origin + lamp.direction*lamp.distance;
    float len = max(.001,length(d));
    return !occludedGI(origin,d/len,len-.002);
}

uint sampleLamp(uint2 cell,uint seed,out float invPdf) {
    float u = random(seed)*float(cell.y);
    uint k = min(uint(u),cell.y-1);
    uint4 a = lights.Load4(cell.x+16*k);
#if VERA_OPT_ALIAS
    bool primary = frac(u) < asfloat(a.y);
    invPdf = asfloat(primary ? a.w : a.z);
    return primary ? a.x & 65535u : a.x >> 16;
#else
    uint4 b = frac(u)<asfloat(a.y) ? a : lights.Load4(cell.x+16*a.z);
    invPdf = asfloat(b.w);
    return b.x;
#endif
}

uint lampAt(uint2 cell,uint j) {
    uint id = lights.Load(cell.x+16*j);
#if VERA_OPT_ALIAS
    id &= 65535u;
#endif
    return id;
}

// Next-event estimation at the diffuse hit. Its world-space cell can be
// offscreen and has no association with this pixel's primary DI reservoir.
// Keep the random stream independent of DI and path resampling.
#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
struct DeferredShadow {
    float3 p,origin;
    Light lamp;
    bool active;
};
float3 bounceLighting(float3 p,float3 n,float3 geometric,uint seed,out DeferredShadow shadow) {
    shadow = (DeferredShadow)0;
#else
float3 bounceLighting(float3 p,float3 n,float3 geometric,uint seed) {
#endif
    uint2 cell = lightCell(p);
    if (cell.y == 0) return 0;
    uint rng = hash32(seed ^ (camera.controls.y*0x9e3779b9u) ^ 0x62db12a7u);
    float invPdf, target;
    uint id = sampleLamp(cell,rng,invPdf);
    Light lamp = evaluateLamp(p,n,id,target);
    float cosine = saturate(dot(n,lamp.direction));
    if (target<=0 || dot(geometric,lamp.direction)<=0) return 0;
#if VERA_SER_MODE == 3
    ReorderThread(id & 31u,5u);
#endif
#if VERA_NIGHT_COMPUTE && VERA_OPT_BOUNCE
    shadow.p = p;
    shadow.origin = p+geometric*.003;
    shadow.lamp = lamp;
    shadow.active = true;
#else
#if VERA_NIGHT_COMPUTE
    rayCount(3);
#endif
    if (!lampVisible(p,p+geometric*.003,lamp)) return 0;
#endif
    return lamp.radiance * (invPi * cosine * invPdf);
}

float3 localLighting(uint2 pixel,float3 p,float3 origin,Surface s,float3 v,uint material,uint seed,
                     out bool filterLight, out float noise) {
    noise = 0;
    uint materialKey = diMaterialKey(material);
    float3 n = s.geometry_normal;
    uint2 cell = lightCell(p);
    filterLight = cell.y > 1;
    uint index = pixel.y*camera.controls.z+pixel.x;
    if (cell.y==0) {
#if VERA_DI_MODE == 1
        nextDI[index] = 0;
#endif
        return 0;
    }
#if VERA_DI_MODE == 2
    float3 sum = 0;
    [loop] for (uint j=0;j<cell.y;++j) {
        float target;
        Light lamp = evaluateLamp(p,n,lampAt(cell,j),target);
        if (target>0 && lampVisible(p,origin,lamp))
            sum += direct(s,v,lamp.direction)*lamp.radiance;
    }
    return sum;
#else
    LocalReservoir r = (LocalReservoir)0;
    uint rng = hash32(seed ^ (camera.controls.y*0x9e3779b9u) ^ 0x92a25fd9u);
    const uint taps = 4;
    // Draw from the cell's alias distribution. Small lists can instead
    // enumerate every lamp, each representing one stratum of a uniform PDF.
    uint count = min(taps,cell.y);
    [unroll] for (uint j=0;j<taps;++j) {
        if (j>=count) break;
        uint id;
        float invPdf;
        if (cell.y<=taps) {
            id = lampAt(cell,j);
            invPdf = float(cell.y);
        } else {
            id = sampleLamp(cell,rng+j*2,invPdf);
        }
        float target;
        Candidate lamp = scoreLamp(p,n,id,target);
        addLamp(r,lamp,target,invPdf,1,0,rng+j*2+1);
    }
#if VERA_DI_MODE == 1
    if (scene.reuse.x != 0 && cell.y>1) {
#if VERA_ACTORS
        ReceiverReprojection rr = reprojectReceiver(pixel,p);
        if (rr.valid && all(rr.uv>=0) && all(rr.uv<1)) {
            int2 q = int2(rr.uv*float2(camera.controls.zw));
            float depth = rr.depth;
#else
        float4 clip = mul(scene.previousJitteredVP,float4(p,1));
        if (clip.w > 0 && all(abs(clip.xy)<clip.w)) {
            int2 q = int2((clip.xy/clip.w*.5+.5)*float2(camera.controls.zw));
            float depth = clip.w;
#endif
            reuseLamp(r,q,depth,p,n,materialKey,6,rng+33);
            // Read two orthogonal offsets from the immutable previous buffer.
            int2 d = int2(rng&7u,(rng>>3)&7u)-4;
            d += int2(d.x>=0?1:0,d.y>=0?1:0);
            reuseLamp(r,q+d,depth,p,n,materialKey,4,rng+34);
            reuseLamp(r,q+int2(-d.y,d.x),depth,p,n,materialKey,4,rng+35);
        }
    }
#endif
#if VERA_KRU || VERA_DI_PASS
    // Temporal and two spatial reservoirs contribute at most 6+4+4 offers.
    // A single-light cell is deterministic. A fresh-only RIS draw in a
    // many-light cell needs more temporal smoothing than a mature one.
    if (filterLight) noise = lerp(.65,.2,saturate(float(r.count-count)/14));
#endif
    float W = r.selected>0 ? r.sum / (r.selected*float(r.count)) : 0;
    Light winner = finishLamp(r.lamp);
    bool visible = false;
    if (W>0) {
        rayCount(11);
        visible = lampVisible(p,origin,winner);
    }
#if VERA_DI_MODE == 1
    // A blocked winner carries zero weight but retains the proposal count.
    // Every selected light is tested again at its current receiver.
    float depth = mul(camera.viewProjection,float4(p,1)).w;
    nextDI[index] = uint4(asuint(depth),packDI(n,materialKey),r.lamp.slot|(r.count<<16)|(r.age<<24),
                          asuint(visible ? W : 0.0));
#endif
    if (!visible) return 0;
    return direct(s,v,winner.direction)*winner.radiance*W;
#endif
}

// Resolve the local-light estimate in linear space before the nonlinear
// display transform. The four strata of one quad have the same low three
// thread-index bits. All lanes (including sky and padded lanes) meet here.
#if VERA_DI_MODE != 2 && !VERA_RAYGEN
groupshared float4 tileRadiance[32];
groupshared float4 tileSurface[32];
float3 filterLocal(float3 value,float3 p,float3 color,float3 n,uint material,uint tid,bool enabled) {
    float3 tint = max(color,.06);
    float depth = mul(camera.viewProjection,float4(p,1)).w;
#if VERA_OPT_SHUFFLE && VERA_NIGHT_COMPUTE
    // Physical lane indices define the quad layout in this kernel. Even
    // padded and sky lanes must participate until the final exchange.
    float4 radiance = float4(value/tint,depth);
    float4 surface = float4(n,enabled ? float(material) : -1);
#else
    tileRadiance[tid] = float4(value/tint,depth);
    tileSurface[tid] = float4(n,enabled ? float(material) : -1);
    GroupMemoryBarrierWithGroupSync();
    if (!enabled) return value;
#endif
    float3 sum = value/tint;
    float mass = 1;
    [unroll] for (uint i=1;i<4;++i) {
        uint k = tid^(i*8);
#if VERA_OPT_SHUFFLE && VERA_NIGHT_COMPUTE
        float4 surf = WaveReadLaneAt(surface,k);
        float4 light = WaveReadLaneAt(radiance,k);
#else
        float4 surf = tileSurface[k];
        float4 light = tileRadiance[k];
#endif
        float w = surf.w==float(material) && abs(light.w-depth)<.008*depth ?
                  .7*saturate(8*dot(n,surf.xyz)-7) : 0;
        sum += w*light.xyz;
        mass += w;
    }
#if VERA_OPT_SHUFFLE && VERA_NIGHT_COMPUTE
    if (!enabled) return value;
#endif
    return tint * (sum/mass);
}
#endif
