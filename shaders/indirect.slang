// Sparse two-range irradiance. Use the current camera depth for short-range
// visibility and a shadowed scene probe for the off-screen radiance field.
#include "scene.slang"

[[vk::binding(13,0)]] Texture2D<float> frameDepth;

float3 unproject(int2 pixel) {
    pixel = clamp(pixel, int2(0), int2(camera.controls.zw)-1);
    float depth = frameDepth.Load(int3(pixel,0));
    float2 clip = (float2(pixel)+0.5) * (2.0/float2(camera.controls.zw)) - 1;
    float4 pos = mul(scene.inverseVP,float4(clip,depth,1.0));
    return pos.xyz / max(1e-6,pos.w);
}

float3 closestEdge(float3 l, float3 r) {
    return dot(l,l) < dot(r,r) ? l : r;
}

float3 integrateProbe(float3 pos, float3 normal, float phase) {
    float3 sum = 0;
    float3 t = tangent(normal,float3(0,1,0));
    float3 b = cross(normal,t);
    // Cosine-weighted hemisphere, rotation scrambled per sample site.
    [unroll] for (int i=0;i<12;++i) {
        float r2 = (float(i)+0.5)/12.0;
        float angle = phase + float(i)*2.39996323;
        float3 dir = sqrt(1.0-r2)*normal + sqrt(r2)*(cos(angle)*t + sin(angle)*b);
        sum += min(float3(2.5),environment(pos,dir));
    }
    // Limit excess far-field energy from a single probe that cannot see
    // all the local blockers, especially around shiny surfaces.
    float3 light = sum/12.0;
    return light*0.68;
}

// Short sun rays fill contact gaps below the shadow map bias. Compare
// distances along camera Z and reject distant foreground silhouettes.
float sunContact(float3 pos, float3 normal, float z) {
    float3 dir = sunDirection();
    if (dot(normal,dir) <= 0.0) return 1.0;
    float4 start = mul(camera.viewProjection,float4(pos+normal*0.012,1.0));
    float4 step = mul(camera.viewProjection,float4(dir,0.0));
    float occlusion = 0.0;
    [unroll] for (int i=0;i<8;++i) {
        float t = 0.035+0.047*i;
        float4 test = start + t*step;
        float2 coord = (test.xy/test.w*0.5+0.5)*float2(camera.controls.zw);
        if (test.w<=0.06 || any(coord<0) || any(coord>=float2(camera.controls.zw))) continue;
        float depth = frameDepth.Load(int3(int2(coord),0));
        float diff = (test.z-depth*test.w)*test.w/0.06;
        float thickness = max(0.01,z*0.0015);
        float weight = saturate((diff-thickness)/thickness)*saturate(2.0-abs(diff)/0.075);
        occlusion = max(occlusion,weight*(1.0-0.06*i));
    }
    return 1.0-occlusion;
}

[shader("fragment")]
uint2 fsIndirect(float4 coord: SV_Position) : SV_Target0 {
    int2 pixel = min(int2(coord.xy)*4+2,int2(camera.controls.zw)-1);
    if (frameDepth.Load(int3(pixel,0)) >= 1.0) return uint2(0,0);
    float3 p = unproject(pixel);
    float3 dx = closestEdge(unproject(pixel+int2(1,0))-p,p-unproject(pixel-int2(1,0)));
    float3 dy = closestEdge(unproject(pixel+int2(0,1))-p,p-unproject(pixel-int2(0,1)));
    float3 v = camera.eyeTime.xyz-p;
    float3 n = safeNormal(cross(dy,dx),normalize(v));
    if (dot(n,v)<0) n=-n;
    float z = dot(camera.viewProjection[3],float4(p,1));
    float pixelsPerMeter = 0.5*camera.controls.w*length(camera.viewProjection[1].xyz)/max(z,0.06);
    float phase = (random(pixelSeed(uint2(coord.xy)))+scene.indirect.w*float(camera.controls.y%32)*0.61803399)*6.28318531;
    float blocked = 0;
    // Sample two concentric neighborhoods. Reject foreground silhouettes
    // outside the physical support of the near-field integral.
    [unroll] for (int i=0;i<12;++i) {
        float radius = (i<6 ? 0.12 : 0.57);
        float angle = phase + float(i)*1.04719755 + (i<6 ? 0 : 0.52359878);
        float2 offset = float2(cos(angle),sin(angle))*clamp(radius*pixelsPerMeter,2.0,112.0);
        float3 d = unproject(pixel+int2(round(offset))) - p;
        float d2 = max(1e-7,dot(d,d));
        float horizon = saturate(dot(n,d)*rsqrt(d2) - 0.025);
        blocked += horizon * saturate(1.0-d2/(1.3*1.3));
    }
    float ao = max(0.22,1.0-blocked*(1.65/12.0));
    float3 indirect = integrateProbe(p,n,phase);
    // Encode square-root radiance for extra precision in deep shade.
    uint4 rgbo = uint4(round(saturate(float4(sqrt(indirect*0.5),ao))*255.0));
    uint contact = uint(round(255.0*sunContact(p,n,z)));
    return uint2(rgbo.x|(rgbo.y<<8)|(rgbo.z<<16)|(rgbo.w<<24),(asuint(z)&0xffffff00u)|contact);
}
