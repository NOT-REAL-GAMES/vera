// Full-rate RT. Every invocation updates its own HDR texel. Neighbor reads
// are restricted to the immutable guide, so a second color image isn't needed.
#include "ray_surface.slang"
[[vk::binding(17,0)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> color;
[[vk::binding(28,0)]] [[vk::image_format("rgba32ui")]] RWTexture2D<uint4> guide;

// UnpackHalf2x16, inverse of packRayPair. W is linear camera depth.
float2 unpackRayPair(uint word) {
    return spirv_asm { result:$$float2 = OpExtInst glsl450 62 $word };
}
float4 decodeRay(uint4 p) {
    return float4(unpackRayPair(p.x),unpackRayPair(p.y));
}

[shader("compute")]
[numthreads(8,8,1)]
void csFull(uint3 id : SV_DispatchThreadID) {
    uint2 extent;
    guide.GetDimensions(extent.x,extent.y);
    if (any(id.xy>=extent)) return;
    uint4 key = guide[id.xy];
    float4 center = decodeRay(key);
    if (center.w<=0) return;
    float4 hdr = color[id.xy];
    float noiseIndex = floor(.5*hdr.a);
    float noise = noiseIndex/15;
    float reactive = hdr.a-2*noiseIndex;
    if (reactive>=1) return;
    float3 normal = normalDI(key.z);
    float3 tint = float3(uint3(key.w,key.w>>8,key.w>>16)&255u)/255;
    float invRange = rcp(max(.001,.009*center.w));

    // Compare incident illumination after removing surface color. Smooth
    // strong stochastic disagreement but keep a finite weight on the center
    // to avoid spreading one-pixel highlights and softening contact shadows.
    const float3 luma = float3(.2126,.7152,.0722);
    float centerY = dot(center.rgb*tint,luma);
    float3 sum = 0;
    float weight = 0;
    [unroll] for (int y=-1;y<=1;y++)
    [unroll] for (int x=-1;x<=1;x++) {
        if (x==0 && y==0) continue;
        int2 q = int2(id.xy)+int2(x,y);
        uint4 other = guide[clamp(q,0,int2(extent)-1)];
        float4 tap = decodeRay(other);
        float dz = (tap.w-center.w)*invRange;
        float w = saturate(10*dot(normal,normalDI(other.z))-9);
        w *= (x*y==0 ? .85 : .55)*saturate(1-.25*dz*dz);
        if ((other.z>>16)!=(key.z>>16) || tap.w<=0 || any(q<0) || any(q>=int2(extent))) w = 0;
        // Range weighting protects shadow boundaries. A rare very bright
        // ray mustn't be copied into all eight surrounding texels.
        float tapY = dot(tap.rgb*tint,luma);
        float rel = (tapY-centerY)/(.018+centerY+min(tapY,centerY));
        w *= rcp(1 + (rel>0 ? 2.4 : 5.0)*rel*rel);
        sum += w*tap.rgb;
        weight += w;
    }
    float3 delta = (sum-center.rgb*weight)/(1+weight);
    float strength = (1-reactive)*lerp(.58,1,saturate(noise*2));
    // Apply only the change in ray lighting. Reactive surfaces, texture
    // detail and the alpha metadata for the temporal pass stay local.
    color[id.xy] = float4(clamp(hdr.rgb+strength*tint*delta,0,65504),hdr.a);
}
