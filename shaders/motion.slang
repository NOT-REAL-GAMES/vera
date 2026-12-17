// Internal per-pixel object motion for KRU. Static or sky pixels write zero
// (W=0 selects camera reprojection); actor pixels write previous minus current
// unjittered UV, previous depth, and W=1, or W=-1 when reprojection is invalid.
struct MotionFrame {
    column_major float4x4 currentRenderVP;
    column_major float4x4 currentVP;
    column_major float4x4 previousVP;
    uint4 params; // xy input size, z previous actor buffer valid
};
[[vk::binding(0,0)]] Texture2D<uint> visibility;
[[vk::binding(1,0)]] [[vk::image_format("rgba32f")]] RWTexture2D<float4> motionOut;
[[vk::binding(2,0)]] ByteAddressBuffer currentVertices;
[[vk::binding(3,0)]] ByteAddressBuffer previousVertices;
[[vk::binding(4,0)]] StructuredBuffer<uint> actorIndices;
[[vk::binding(5,0)]] ConstantBuffer<MotionFrame> frame;

float determinant2(float2 a, float2 b) { return a.x*b.y - a.y*b.x; }

[shader("compute")]
[numthreads(8,8,1)]
void motion(uint3 id : SV_DispatchThreadID) {
    uint2 pixel = id.xy;
    uint2 size = frame.params.xy;
    if (any(pixel >= size)) return;
    uint primitive = visibility.Load(int3(pixel,0));
    if (primitive == 0xffffffffu || (primitive & 0x80000000u) == 0) {
        motionOut[pixel] = float4(0,0,0,0);
        return;
    }
    if (frame.params.z == 0) {
        motionOut[pixel] = float4(0,0,0,-1);
        return;
    }
    uint first = 3u * (primitive & 0x7fffffffu);
    uint3 vi = uint3(actorIndices[first],actorIndices[first+1],actorIndices[first+2]);
    uint3 offset = vi * 36u;
    float3 p0 = asfloat(currentVertices.Load3(offset.x));
    float3 p1 = asfloat(currentVertices.Load3(offset.y));
    float3 p2 = asfloat(currentVertices.Load3(offset.z));
    float3 q0 = asfloat(previousVertices.Load3(offset.x));
    float3 q1 = asfloat(previousVertices.Load3(offset.y));
    float3 q2 = asfloat(previousVertices.Load3(offset.z));
    float2 ndc = (float2(pixel)+.5)*(2.0/float2(size))-1.0;
    float4 ca = mul(frame.currentRenderVP,float4(p0,1));
    float4 cb = mul(frame.currentRenderVP,float4(p1,1));
    float4 cc = mul(frame.currentRenderVP,float4(p2,1));
    float2 u = ca.xy - ca.w*ndc;
    float2 v = cb.xy - cb.w*ndc;
    float2 w = cc.xy - cc.w*ndc;
    float3 areas = float3(determinant2(v,w),determinant2(w,u),determinant2(u,v));
    float sum = areas.x+areas.y+areas.z;
    if (abs(sum) < 1e-20) {
        motionOut[pixel] = float4(0,0,0,-1);
        return;
    }
    float3 bary = areas / sum;
    if (any(bary < -1e-3) || any(bary > 1.001)) {
        motionOut[pixel] = float4(0,0,0,-1);
        return;
    }
    float3 curPos = p0*bary.x + p1*bary.y + p2*bary.z;
    float4 curClip = mul(frame.currentVP,float4(curPos,1));
    float3 prevPos = q0*bary.x + q1*bary.y + q2*bary.z;
    float4 prevClip = mul(frame.previousVP,float4(prevPos,1));
    if (curClip.w <= 0 || prevClip.w <= 0) {
        motionOut[pixel] = float4(0,0,0,-1);
        return;
    }
    float2 curUV = .5*curClip.xy/curClip.w+.5;
    float2 prevUV = .5*prevClip.xy/prevClip.w+.5;
    float prevZ = prevClip.z/prevClip.w;
    if (any(prevUV < 0) || any(prevUV >= 1) || prevZ < 0 || prevZ > 1) {
        motionOut[pixel] = float4(0,0,0,-1);
        return;
    }
    motionOut[pixel] = float4(prevUV-curUV,prevZ,1);
}
