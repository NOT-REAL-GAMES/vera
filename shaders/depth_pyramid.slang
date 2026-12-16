// Current-frame depth is sampled after rendering the near cluster bin.
// One 64-lane workgroup writes both 8x8 and 32x32 maximum-depth levels.
// Edge tiles reduce only actual pixels. A clear sample (1) prevents culling.
[[vk::binding(2,0)]] RWStructuredBuffer<float> pyramid;
[[vk::binding(3,0)]] Texture2D<float> depth;
struct Size { uint2 pixels; };
[[vk::push_constant]] ConstantBuffer<Size> size;
groupshared float subtiles[64];
groupshared float tiles[16];

[shader("compute")]
[numthreads(64,1,1)]
void reduceHiZ(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint2 tile = uint2(lane >> 2 & 3, lane >> 4);
    uint2 base = group.xy * 32 + tile * 8 + uint2(lane & 1, lane >> 1 & 1) * 4;
    float z = 0;
    [unroll] for (uint y=0; y<4; ++y)
        [unroll] for (uint x=0; x<4; ++x) {
            uint2 pixel = min(base + uint2(x,y), size.pixels - 1);
            z = max(z, depth.Load(int3(pixel,0)));
        }
    subtiles[lane] = z;
    GroupMemoryBarrierWithGroupSync();

    uint2 fine = (size.pixels+7) / 8;
    if (lane < 16) {
        uint i = lane*4;
        float far = max(max(subtiles[i], subtiles[i+1]), max(subtiles[i+2], subtiles[i+3]));
        tiles[lane] = far;
        uint2 p = group.xy*4 + uint2(lane & 3, lane >> 2);
        if (all(p < fine)) pyramid[p.y*fine.x+p.x] = far;
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0) {
        float far = 0;
        [unroll] for (uint j=0; j<16; ++j) far = max(far, tiles[j]);
        pyramid[fine.x*fine.y + group.y*((size.pixels.x+31)/32) + group.x] = far;
    }
}
