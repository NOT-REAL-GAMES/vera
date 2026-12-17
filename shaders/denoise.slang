// Full-rate RT. Every invocation updates its own HDR texel. Neighbor reads
// are restricted to the immutable guide, so a second color image isn't needed.
// The filter is purely spatial: the guide is rewritten every frame and no
// history is read here, so camera and actor object motion, history resets
// and disocclusion are all handled by KRU afterwards. Skinned actor pixels
// carry their deformed normal and depth plus a distinct 0x8000 | ID surface
// key, so they are only smoothed against the same actor material.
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
    float support = 0, votes = 0;
    float invContrast = rcp(.008+.45*centerY);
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
        float tapY = dot(tap.rgb*tint,luma);
        // Vote before range rejection. A dark miss surrounded by light would
        // otherwise reject the very samples that could reconstruct it. A
        // single bright ray gets at most one vote, regardless of its energy.
        support += w;
        votes += w*clamp((tapY-centerY)*invContrast,-1,1);
        float rel = (tapY-centerY)/(.018+centerY+min(tapY,centerY));
        w *= rcp(1 + (rel>0 ? 2.4 : 5.0)*rel*rel);
        sum += w*tap.rgb;
        weight += w;
    }
    // Require broad geometric support and at least 80% agreement in one
    // direction. Two matching axial neighbors protect a one-pixel line.
    float isolated = saturate((abs(votes)-.8*support)*.95)*saturate((support-1.6)*.5);
    float confidence = saturate(noise*2);
    float3 smooth = (sum-center.rgb*weight)/(1+weight);
    float3 repair = sum/max(weight,1e-12)-center.rgb;
    float3 delta = lerp(smooth*lerp(.58,1,confidence),repair*lerp(.83,.96,confidence),isolated);
    // Apply only the change in ray lighting. Reactive surfaces, texture
    // detail and the alpha metadata for the temporal pass stay local.
    color[id.xy] = float4(clamp(hdr.rgb+(1-reactive)*tint*delta,0,65504),hdr.a);
}
