// Diagnostic unpacker for the fixed 1/16384 m shared grid. Each 32-byte
// header gives the payload address, output and float exception offsets.
[[vk::binding(0,0)]] ByteAddressBuffer payload;
[[vk::binding(1,0)]] RWByteAddressBuffer positions;
[numthreads(256,1,1)]
void decodeCluster(uint3 group: SV_GroupID, uint lane: SV_GroupIndex) {
    uint4 desc = payload.Load4(group.x*32+16);
    if (lane>=desc.y) return;
    uint4 info = payload.Load4(group.x*32);
    uint3 value;
    if(desc.z!=0) value=payload.Load3(info.w+12*lane);
    else {
        uint offset=info.w+6*lane;
        uint2 words=payload.Load2(offset & ~3u);
        uint3 xyz=(offset&2u)!=0 ? uint3(words.x>>16, words.y&65535, words.y>>16) :
                              uint3(words.x&65535,words.x>>16,words.y&65535);
        if(xyz.x==65535) value=payload.Load3(desc.w+12*(xyz.y|(xyz.z<<16)));
        else value=asuint(float3(asint(info.xyz)+int3(xyz))*(1.0/16384.0));
    }
    positions.Store3(12*(desc.x+lane),value);
}
