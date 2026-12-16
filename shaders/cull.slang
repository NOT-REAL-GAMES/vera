// Test the most positive corner against each inward-facing frustum plane.
// Keep clusters that straddle any edge, including Vulkan's z = 0 near plane.
struct Bounds { float3 low; uint first; float3 high; uint count; };
struct Frustum {
    float4 planes[6];
    uint clusterCount;
    // Clusters below this index hold only solid triangles. They append to
    // the front of the command range and the others start at this slot, so
    // each class can be drawn with its own pipeline.
    uint solidCount;
    uint groupsX;
    uint compact;
    uint reserved;
    uint primitiveStride;
#ifdef VERA_HIZ_LAYOUT
    uint2 pixels; // high bit of X is the second phase
#endif
};
[[vk::push_constant]] ConstantBuffer<Frustum> pc;
[[vk::binding(0, 0)]] StructuredBuffer<Bounds> bounds;
// Word zero is the compact count of the solid class. Subsequent words are
// tightly packed VkDrawIndexedIndirectCommand records (20 bytes, no vec4 tail
// padding). The compact count of the remaining class follows the last record.
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> indirect;
uint maskedCountWord() { return 1 + 5 * pc.clusterCount; }

#ifdef VERA_HIZ_LAYOUT
[[vk::binding(2, 0)]] StructuredBuffer<float> pyramid;
float lower(float4 p, Bounds b) {
    return dot(p.xyz,select(p.xyz>=0,b.low.xyz,b.high.xyz)) + p.w;
}
float upper(float4 p, Bounds b) {
    return dot(p.xyz,select(p.xyz>=0,b.high.xyz,b.low.xyz)) + p.w;
}

bool drawBin(Bounds box) {
    // Both passes split the same clusters with the same arithmetic.
    // First draw every cluster touching the first 16 metres, including
    // all near-plane intersections. Only the second pass may reject.
    float4 w = pc.planes[4] + pc.planes[5];
    float closest = lower(w,box);
    bool late = (pc.pixels.x & 0x80000000u) != 0;
    if (!(closest > 16)) return !late;
    if (!late) return false;

    float4 x = (pc.planes[0]-pc.planes[1])*.5;
    float4 y = (pc.planes[2]-pc.planes[3])*.5;
    // Propagate absolute error through the clip-space bounds. Using
    // w-z for the far plane avoids subtracting nearly equal z/w values.
    float4 scale = abs(w) + abs(pc.planes[4]) + abs(x) + abs(y);
    float guard = 2e-6 * (1 + dot(scale.xyz,max(abs(box.low.xyz),abs(box.high.xyz))) + scale.w);
    float nearW = closest - guard;
    float farW = upper(w,box) + guard;
    if (!(nearW > 0 && farW >= nearW)) return true;
    float nearest = 1 - max(0.,upper(pc.planes[5],box)+guard) / nearW - 2e-6;
    if (!(nearest > 0)) return true;
    float2 lo = float2(lower(x,box),lower(y,box)) - guard;
    float2 hi = float2(upper(x,box),upper(y,box)) + guard;
    lo /= select(lo<0, nearW.xx, farW.xx);
    hi /= select(hi>0, nearW.xx, farW.xx);

    uint2 extent = uint2(pc.pixels.x & 0x7fffffffu, pc.pixels.y);
    // Expand by another pixel for raster subpixel rounding. Testing full
    // tiles outside the projection is conservative, even through cutouts.
    uint2 a = uint2(clamp((lo*.5+.5)*extent-1,0.,float2(extent-1))) >> 3;
    uint2 b = uint2(clamp((hi*.5+.5)*extent+1,0.,float2(extent-1))) >> 3;
    uint2 fine = (extent+7)/8;
    uint start = 0, pitch = fine.x;
    if (any(b-a >= 4)) {
        a >>= 2;
        b >>= 2;
        start = fine.x*fine.y;
        pitch = (extent.x+31)/32;
        if (any(b-a >= 8)) return true;
    }
    for (uint iy=a.y; iy<=b.y; ++iy)
        for (uint ix=a.x; ix<=b.x; ++ix)
            if (!(nearest > pyramid[start+iy*pitch+ix])) return true;
    return false;
}
#endif

#ifdef VERA_DEPTH_BINS
// Two histograms and one packed rank per cluster follow the second count.
// The solid class uses the first VERA_DEPTH_BINS bins.
uint histogramStart() { return maskedCountWord() + 1; }
uint rankWord(uint cluster) { return histogramStart() + 2 * VERA_DEPTH_BINS + cluster; }

void scatter(uint cluster) {
    uint key = indirect[rankWord(cluster)];
    uint bin = key >> 27, index = key & 0x07ffffffu;
    bool masked = bin >= VERA_DEPTH_BINS;
    uint2 total = 0;
    [unroll] for (uint i = 0; i < 2 * VERA_DEPTH_BINS; ++i) {
        uint size = indirect[histogramStart()+i];
        bool other = i >= VERA_DEPTH_BINS;
        if (i < bin && other == masked) index += size;
        total[uint(other)] += size;
    }
    if (cluster == 0) {
        indirect[0] = total.x;
        indirect[maskedCountWord()] = total.y;
    }
    if (key == 0xffffffffu) return;
    if (masked) index += pc.solidCount;
    Bounds box = bounds[cluster];
    uint offset = 1 + 5 * index;
    indirect[offset + 0] = box.count;
    indirect[offset + 1] = 1;
    indirect[offset + 2] = box.first;
    indirect[offset + 3] = 0;
    indirect[offset + 4] = pc.primitiveStride != 0 ? box.first / 3u : 0u;
}
#endif

[shader("compute")]
[numthreads(64, 1, 1)]
void cull(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint cluster = (group.y * pc.groupsX + group.x) * 64u + lane;
    if (cluster >= pc.clusterCount) return;
#ifdef VERA_DEPTH_BINS
    if (pc.compact == 2) { scatter(cluster); return; }
#endif

    Bounds box = bounds[cluster];
    bool visible = true;
    [unroll] for (int i = 0; i < 6; ++i)
    {
        float4 plane = pc.planes[i];
        float3 pos = select(plane.xyz >= 0, box.high.xyz, box.low.xyz);
        // Include arithmetic guard space for large world coordinates.
        float slack = 2e-6 * (1 + dot(abs(plane.xyz), abs(pos)) + abs(plane.w));
        if (dot(plane.xyz, pos) + plane.w < -slack) { visible = false; break; }
    }

#ifdef VERA_HIZ_LAYOUT
    if (visible) visible = drawBin(box);
#endif
#ifdef VERA_DEPTH_BINS
    uint key = 0xffffffffu;
    if (visible) {
        // View depth of the AABB center. Resolve the first 1.5 m in eighths
        // of a metre, then reserve wider bins for the rest of the scene.
        float w = dot(pc.planes[4]+pc.planes[5],float4((box.low+box.high)*.5,1));
        uint bin = uint(clamp(w*8,0.,12.)) + uint(w>=2) + uint(w>=4) + uint(w>=8);
        if (cluster >= pc.solidCount) bin += VERA_DEPTH_BINS;
        uint rank;
        InterlockedAdd(indirect[histogramStart()+bin], 1, rank);
        key = (bin << 27) | rank;
    }
    indirect[rankWord(cluster)] = key;
#else
    uint index = cluster;
    if (pc.compact != 0)
    {
        if (!visible) return;
        if (cluster >= pc.solidCount) {
            InterlockedAdd(indirect[maskedCountWord()], 1, index);
            index += pc.solidCount;
        } else
            InterlockedAdd(indirect[0], 1, index);
    }
    else if (cluster == 0)
        indirect[0] = 0;

    uint offset = 1 + 5 * index;
    indirect[offset + 0] = box.count;
    indirect[offset + 1] = uint(visible);
    indirect[offset + 2] = box.first;
    indirect[offset + 3] = 0;
    // Use the source triangle, since clusters are grouped by class and the
    // compact append order is arbitrary.
    indirect[offset + 4] = pc.primitiveStride != 0 ? box.first / 3u : 0u;
#endif
}
