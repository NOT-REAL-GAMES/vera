// Deform actors: morph targets then four-influence linear blend skinning.
// Input per vertex (84 bytes): world-independent bind Vertex (36), uint4
// joints, float4 weights, morphStart, morphCount, jointBase, targetBase.
[[vk::binding(31,0)]] ByteAddressBuffer actorInput;
[[vk::binding(32,0)]] ByteAddressBuffer actorMorph;
[[vk::binding(33,0)]] ByteAddressBuffer actorPose;
[[vk::binding(34,0)]] RWByteAddressBuffer actorOutput;

struct DeformParams {
    uint vertexCount;
    uint totalJoints;
};
[[vk::push_constant]] ConstantBuffer<DeformParams> params;

float4 poseVec4(uint offset) {
    return asfloat(uint4(actorPose.Load(offset), actorPose.Load(offset + 4),
                         actorPose.Load(offset + 8), actorPose.Load(offset + 12)));
}

[shader("compute")]
[numthreads(64,1,1)]
void csDeform(uint3 id : SV_DispatchThreadID) {
    uint v = id.x;
    if (v >= params.vertexCount) return;
    uint base = v * 84;
    float3 pos = asfloat(actorInput.Load3(base));
    float3 nrm = asfloat(actorInput.Load3(base + 12));
    float2 uv = asfloat(actorInput.Load2(base + 24));
    uint material = actorInput.Load(base + 32);
    uint4 joints = uint4(actorInput.Load(base + 36), actorInput.Load(base + 40),
                         actorInput.Load(base + 44), actorInput.Load(base + 48));
    float4 weights = asfloat(uint4(actorInput.Load(base + 52), actorInput.Load(base + 56),
                                   actorInput.Load(base + 60), actorInput.Load(base + 64)));
    uint morphStart = actorInput.Load(base + 68);
    uint morphCount = actorInput.Load(base + 72);
    uint jointBase = actorInput.Load(base + 76);
    uint targetBase = actorInput.Load(base + 80);

    for (uint m = 0; m < morphCount; ++m) {
        uint entry = morphStart + m;
        uint target = actorMorph.Load(entry * 28);
        float w = asfloat(actorPose.Load(params.totalJoints * 64u + (targetBase + target) * 4u));
        if (w != 0) {
            pos += w * asfloat(actorMorph.Load3(entry * 28 + 4));
            nrm += w * asfloat(actorMorph.Load3(entry * 28 + 16));
        }
    }

    float3 outPos = 0;
    float3 outNrm = 0;
    for (uint k = 0; k < 4; ++k) {
        float w = weights[k];
        if (w == 0) continue;
        uint offset = (jointBase + joints[k]) * 64;
        float4 r0 = poseVec4(offset);
        float4 r1 = poseVec4(offset + 16);
        float4 r2 = poseVec4(offset + 32);
        outPos += w * float3(dot(r0, float4(pos, 1)), dot(r1, float4(pos, 1)),
                             dot(r2, float4(pos, 1)));
        outNrm += w * float3(dot(r0.xyz, nrm), dot(r1.xyz, nrm), dot(r2.xyz, nrm));
    }
    float lengthN = length(outNrm);
    outNrm /= max(lengthN, 1e-20);

    uint outBase = v * 36;
    actorOutput.Store(outBase, asuint(outPos.x));
    actorOutput.Store(outBase + 4, asuint(outPos.y));
    actorOutput.Store(outBase + 8, asuint(outPos.z));
    actorOutput.Store(outBase + 12, asuint(outNrm.x));
    actorOutput.Store(outBase + 16, asuint(outNrm.y));
    actorOutput.Store(outBase + 20, asuint(outNrm.z));
    actorOutput.Store(outBase + 24, asuint(uv.x));
    actorOutput.Store(outBase + 28, asuint(uv.y));
    actorOutput.Store(outBase + 32, material);
}
