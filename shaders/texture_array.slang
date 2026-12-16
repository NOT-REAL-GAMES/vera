#ifndef VERA_TEXTURE_ARRAY
#define VERA_TEXTURE_ARRAY 0
#endif
#if VERA_TEXTURE_ARRAY
// Match TextureArray::side and the host's per-material layer assignment.
// The sRGB image sampler decodes RGB before filtering. Alpha remains linear.
[[vk::binding(15,0)]] Sampler2DArray<float4> baseArray;
bool arrayTextureSize(uint3 region) {
    return region.y == 1024u && region.z == 1024u;
}
float4 sampleBaseArray(uint id, float2 uv) {
    return baseArray.SampleLevel(float3(frac(uv),float(id)),0.0);
}
#endif
