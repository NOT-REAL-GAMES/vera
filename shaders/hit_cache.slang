// Match CompactHit in src/hit_cache.hpp. Only a ray candidate's first 16
// bytes are needed for UV interpolation and classification.
static const uint plainBaseBit = 1u << 31;
static const uint cutoutBit = 1u << 30;
static const uint materialMask = cutoutBit-1u;
struct HitRecord {
    uint4 prefix;
    uint4 normals;
};
[[vk::binding(16,0)]] StructuredBuffer<HitRecord> attributes;

#if VERA_OPT_PREFIX || VERA_OPT_DICT
[[vk::binding(26,0)]] ByteAddressBuffer coverageData;
#endif
uint4 coveragePrefix(uint prim) {
#if VERA_OPT_PREFIX || VERA_OPT_DICT
    // Compact scenes have opaque geometry interspersed with masked cards.
    // A zero header selects the ordinary hit stream on capacity overflow.
    uint3 range = coverageData.Load3(0);
    if (range.y == 0) return attributes[prim].prefix;
    uint index = prim-range.x;
    if (index >= range.y) return uint4(0);
#if VERA_OPT_DICT
    uint pair = coverageData.Load(16 + (index >> 1) * 4);
    index = (pair >> ((index & 1u) * 16)) & 65535u;
#endif
    return coverageData.Load4(range.z + index * 16);
#else
    return attributes[prim].prefix;
#endif
}

// GLSL.std.450 UnpackHalf2x16 and UnpackSnorm2x16 work on 32-bit words.
// Avoid introducing Vulkan shaderFloat16 and shaderInt16 requirements.
float2 unpackUV(uint word) {
    return spirv_asm { result:$$float2 = OpExtInst glsl450 62 $word };
}
float2 recordUV(uint4 rec, float2 bary) {
    return unpackUV(rec.x)*(1-bary.x-bary.y) + unpackUV(rec.y)*bary.x + unpackUV(rec.z)*bary.y;
}
float3 unpackOct(uint w) {
    float2 xy = spirv_asm { result:$$float2 = OpExtInst glsl450 60 $w };
    float3 n = float3(xy,1.0 - abs(xy.x) - abs(xy.y));
    float t = saturate(-n.z);
    n.xy += float2(xy.x < 0 ? t : -t,xy.y < 0 ? t : -t);
    return normalize(n);
}
