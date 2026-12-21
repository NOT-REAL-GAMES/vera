#ifndef VERA_POINT_LIGHTS
#define VERA_POINT_LIGHTS 0
#endif
#ifndef VERA_KRU
#define VERA_KRU 0
#endif
#ifndef VERA_DI_MODE
#define VERA_DI_MODE 0
#endif
#ifndef VERA_RT
#define VERA_RT 0
#endif
#ifndef VERA_RESTIR_GI
#define VERA_RESTIR_GI 0
#endif
#ifndef VERA_SHADOW_MAP
#define VERA_SHADOW_MAP 0
#endif
#ifndef VERA_REFRACTION
#define VERA_REFRACTION 0
#endif
#ifndef VERA_PROBE
#define VERA_PROBE 0
#endif
#ifndef VERA_MIXED
#define VERA_MIXED 0
#endif
#ifndef VERA_VIRTUAL_SHADOWS
#define VERA_VIRTUAL_SHADOWS 0
#endif

struct Camera {
    column_major float4x4 viewProjection;
    float4 eyeTime;
    uint4 controls; // flags, frame, width, height
    float4 rates;   // shadow, reflection, ambient occlusion, indirect diffuse
    float4 extras;  // exposure, local lights, sunlight, sky
};
[[vk::push_constant]] ConstantBuffer<Camera> camera;
#if VERA_SHADOW_MAP || VERA_PROBE
struct SceneUniforms {
    column_major float4x4 shadowVP;
#if VERA_MIXED
    // Mesh buffers and BLAS are in world space. Voxel lighting works relative
    // to the camera. W is zero when displaying the imported mesh alone.
    float4 meshOrigin;
#else
    float4 probe;
#endif
    column_major float4x4 inverseVP;
    float4 indirect; // x enables sparse gather, yz hold the gather extent or sparse RT stride, w is 0 for display, 1 for HDR, 2 for HDR with a ray guide
#if VERA_RESTIR_GI || VERA_DI_MODE == 1 || defined(VERA_TRACE_FIELD)
    column_major float4x4 previousJitteredVP;
    column_major float4x4 previousScreenToWorld;
    uint4 reuse; // x is zero on a history reset
    // XY is this frame, ZW the preceding frame. The physical guide stride
    // (reuse.y) stays fixed even when the active ray grid changes.
    uint4 sparseExtents;
    uint4 sparseOffsets;
    uint4 motion; // x enables internal actor motion, yz hold projection depth coefficients
    float4 motionJitter; // xy current jitter UV offset, zw previous frame offset
#endif
};
[[vk::binding(6,0)]] ConstantBuffer<SceneUniforms> scene;
#endif
#if VERA_ACTORS && (VERA_RESTIR_GI || VERA_DI_MODE == 1 || defined(VERA_TRACE_FIELD))
[[vk::binding(38,0)]] Texture2D<float4> actorMotionTexture;
struct ReceiverReprojection {
    float2 uv;
    float depth;
    bool moving;
    bool valid;
};
// Previously projected location and linear clip W for a receiver at pixel.
// Static surfaces use camera reprojection; internal actor motion overrides it.
ReceiverReprojection reprojectReceiver(uint2 pixel, float3 world) {
    ReceiverReprojection r;
    float4 clip = mul(scene.previousJitteredVP,float4(world,1));
    r.uv = clip.xy/max(clip.w,1e-8)*.5+.5;
    r.depth = clip.w;
    r.moving = false;
    r.valid = clip.w > 0;
    if (scene.motion.x != 0) {
        float4 m = actorMotionTexture.Load(int3(pixel,0));
        if (m.w > 0) {
            float2 cur = (float2(pixel)+.5)/float2(camera.controls.zw);
            r.uv = cur-scene.motionJitter.xy+m.xy+scene.motionJitter.zw;
            r.depth = asfloat(scene.motion.z)/(m.z+asfloat(scene.motion.y));
            r.moving = true;
            r.valid = true;
        } else if (m.w < 0) {
            r.valid = false;
        }
    }
    return r;
}
#endif
#if VERA_SHADOW_MAP
[[vk::binding(5,0)]] Sampler2D<float> shadowDepth;
#endif
#if VERA_REFRACTION
[[vk::binding(7,0)]] Sampler2D<float4> opaqueColor;
[[vk::binding(8,0)]] Sampler2D<float> opaqueDepth;
#endif
#if VERA_PROBE
[[vk::binding(9,0)]] SamplerCube<float4> worldProbe;
#endif

struct Vertex {
    [[vk::location(0)]] float3 position : POSITION;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD0;
    [[vk::location(3)]] uint material : TEXCOORD1;
};

struct Varying {
    float4 clip : SV_Position;
    [[vk::location(0)]] float3 world : TEXCOORD0;
    [[vk::location(1)]] float3 normal : NORMAL;
    [[vk::location(2)]] float2 uv : TEXCOORD1;
    [[vk::location(3)]] nointerpolation uint material : TEXCOORD2;
};

[shader("vertex")]
Varying vsMain(Vertex a) {
    Varying o;
    o.clip = mul(camera.viewProjection,float4(a.position,1));
    o.world = a.position;
    o.normal = a.normal;
    o.uv = a.uv;
    o.material = a.material;
    return o;
}

#include "openpbr.slang"
#include "lighting.slang"

// Depth, shadow and visibility passes need coverage only. Avoid decoding RGB
// or evaluating a full surface on every overlapping foliage card.
bool hasCoverage(uint id,float2 uv,float2 pos) {
    // Nonnegative opacity always passes a zero cutoff, including on masked draws.
    if (parameter(id,67) == 0.0 && parameter(id,53) >= 0.0) return true;
#if VERA_ACTORS
    uint3 region = actorMaterial(id) ? actorTextureRegion(id) : uint3(triple(id,68));
#else
    uint3 region = uint3(triple(id,68));
#endif
    float a = parameter(id,53);
#if VERA_ACTORS
    if (region.y != 0 && region.z != 0) a *= textureAlpha(region,uv,actorMaterial(id));
#else
    if (region.y != 0 && region.z != 0) a *= textureAlpha(region,uv);
#endif
    return covered(id,a,random(pixelSeed(uint2(pos))));
}

struct ShadowVarying {
    float4 clip : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
    [[vk::location(1)]] nointerpolation uint material : TEXCOORD1;
};
[shader("vertex")]
ShadowVarying vsAtlas(Vertex a) {
    ShadowVarying o;
    o.clip = mul(camera.viewProjection,float4(a.position,1));
    o.uv = a.uv;
    o.material = a.material;
    return o;
}
#if VERA_SHADOW_MAP
[shader("vertex")]
ShadowVarying vsShadow(Vertex a) {
    ShadowVarying o;
    o.clip = mul(scene.shadowVP,float4(a.position,1));
    o.uv = a.uv;
    o.material = a.material;
    return o;
}
[shader("fragment")]
void fsShadow(ShadowVarying a) {
    if (!hasCoverage(a.material,a.uv,a.clip.xy)) discard;
    if (parameter(a.material,13) > 0.5 && parameter(a.material,5) < 0.5) discard;
}
#endif

Surface shadedMaterial(Varying a, float4 tex, float3 n, float3 t, float3 b, float3 v) {
    // The unnormalized derivative frame shrinks with the projected pixel
    // area. Keep close-up detail from tripping tangent()'s absolute cutoff.
    if (parameter(a.material,71) == -1.0) {
        float length2 = dot(t,t);
        t *= rsqrt(max(1e-30,length2));
        if (length2 <= 1e-30) b = float3(0);
    }
    Surface s = surface(a.material,tex,n,t,v);
    applyDetail(a.material,a.uv,b,s);
    return s;
}

float kruLuma(float3 c) { return dot(c,float3(.2126,.7152,.0722)); }

// These materials can change independently of the reprojected primary hit.
// Keep opaque, rough surfaces eligible for a longer history in noisy light.
float kruReactivity(Surface s, float3 f) {
    float emissive = kruLuma(s.emission_color)*s.emission_luminance*gain(camera.extras.x);
    float gloss = saturate(2*kruLuma(f))*sq(1-s.specular_roughness);
    return saturate(max(max(s.transmission_weight,1-s.geometry_opacity),max(gloss,emissive)));
}

// KRU receives exposed linear radiance, including highlights above display white.
// Store two independent signals in one half. The even part holds 4-bit noise
// and the remaining [0,1] holds reactivity. The resolve reads this with Load.
float4 kruSource(float3 radiance, float reactive, float noise) {
    float3 exposed = clamp(radiance*gain(camera.extras.x),0,65504);
    return float4(exposed,2*round(saturate(noise)*15)+reactive);
}

// A visibility-buffer pass already tested coverage and split glass from
// opaque surfaces. Both paths evaluate exactly the same material and lights.
float4 shadeSurface(Varying a, float3 n, float3 t, float3 b, bool glassPass, bool probePass, bool deferred) {
    float3 v = safeNormal(camera.eyeTime.xyz - a.world,float3(0,0,1));
    uint2 pixel = uint2(a.clip.xy);
    uint seed = pixelSeed(pixel);
    bool glass = parameter(a.material,13) > 0.0 && parameter(a.material,5) < 1.0;
    if (!deferred && ((probePass && glass) || ((VERA_REFRACTION != 0) && glass != glassPass))) { discard; return 0; }
    float4 tex = baseTexture(a.material,a.uv);
    if (!deferred && !covered(a.material,parameter(a.material,53)*tex.a,random(seed))) { discard; return 0; }
    Surface s = shadedMaterial(a,tex,n,t,b,v);
#if VERA_VOXELS && !defined(VERA_VOXEL_PRIMARY_PASS)
    voxelApplyL4SkirtAlbedo(a.world, s.geometry_normal, a.material, s.base_color);
#endif
    if (deferred || probePass || (VERA_REFRACTION != 0 && !glassPass)) s.transmission_weight = 0.0;
    float3 radiance = illuminate(s,a.world,v,pixel,seed);
#if VERA_VOXELS && !defined(VERA_VOXEL_PRIMARY_PASS)
    if (voxelLodFadeEnabled() && voxelUniforms.horizonEnabled != 0u)
        radiance = voxelApplyHorizonHaze(a.world, radiance);
#endif
#if VERA_SHADOW_MAP || VERA_PROBE
    if (!probePass && scene.indirect.w != 0) {
        float3 f = indirectFresnel(s,saturate(dot(s.geometry_normal,v)));
        float noise = (camera.controls.x & 14u) != 0 ? .5 : 0;
        return kruSource(radiance,kruReactivity(s,f),noise);
    }
#endif
    return float4(displayColor(radiance),1);
}

float4 shade(Varying a, bool glassPass, bool probePass) {
    float3 dx = ddx(a.world), dy = ddy(a.world);
    float2 ux = ddx(a.uv), uy = ddy(a.uv);
    float3 t = (dx*uy.y - dy*ux.y) * sign(ux.x*uy.y-uy.x*ux.y);
    float3 b = (dy*ux.x - dx*uy.x) * sign(ux.x*uy.y-uy.x*ux.y);
    float3 n = safeNormal(a.normal,safeNormal(cross(dx,dy),float3(0,1,0)));
    return shadeSurface(a,n,t,b,glassPass,probePass,false);
}

[shader("fragment")]
float4 fsMain(Varying a) : SV_Target0 { return shade(a,false,false); }

[shader("fragment")]
float4 fsProbe(Varying a) : SV_Target0 { return shade(a,false,true); }

#if VERA_REFRACTION
[shader("fragment")]
float4 fsGlass(Varying a) : SV_Target0 { return shade(a,true,false); }
#endif
