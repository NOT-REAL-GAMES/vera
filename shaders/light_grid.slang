// Clustered point lights: the grid buffer and its accessors, shared by the
// compute kernels (direct_lights.slang) and the fragment path. See
// src/light_grid.hpp for the layout.
[[vk::binding(20,0)]] ByteAddressBuffer lights;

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
