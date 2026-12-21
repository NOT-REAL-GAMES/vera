#ifndef VERA_DAY_FULL
#define VERA_DAY_FULL 0
#endif
#ifndef VERA_ACTORS
#define VERA_ACTORS 0
#endif
// Surface inputs follow vera::assets::Material. Keep scalar addressing explicit:
// std430 float3 alignment differs from the packed asset format.
[[vk::binding(0,0)]] ByteAddressBuffer materials;
[[vk::binding(4,0)]] StructuredBuffer<uint> texels;
#if VERA_ACTORS
[[vk::binding(36,0)]] ByteAddressBuffer actorMaterials;
[[vk::binding(37,0)]] StructuredBuffer<uint> actorTexels;
bool actorMaterial(uint id) { return (id & 0x80000000u) != 0; }
float parameter(uint id, uint offset) {
    if (actorMaterial(id))
        return asfloat(actorMaterials.Load((id & 0x7fffffffu) * 288 + offset * 4));
    return asfloat(materials.Load(id * 288 + offset * 4));
}
float3 triple(uint id, uint offset) {
    if (actorMaterial(id))
        return asfloat(actorMaterials.Load3((id & 0x7fffffffu) * 288 + offset * 4));
    return asfloat(materials.Load3(id * 288 + offset * 4));
}
uint3 actorTextureRegion(uint id) {
    return uint3(asuint(parameter(id, 68)), uint(parameter(id, 69)), uint(parameter(id, 70)));
}
#elif VERA_MIXED
// The terrain palette can change while a mesh is live. Keep the two
// material spaces separate without rebaking either set of indices.
[[vk::binding(49,0)]] ByteAddressBuffer terrainMaterials;
static const uint terrainMaterialBit = 0x40000000u;
float parameter(uint id, uint offset) {
    if (id & terrainMaterialBit)
        return asfloat(terrainMaterials.Load((id & ~terrainMaterialBit) * 288 + offset * 4));
    return asfloat(materials.Load(id * 288 + offset * 4));
}
float3 triple(uint id, uint offset) {
    if (id & terrainMaterialBit)
        return asfloat(terrainMaterials.Load3((id & ~terrainMaterialBit) * 288 + offset * 4));
    return asfloat(materials.Load3(id * 288 + offset * 4));
}
#else
float parameter(uint id, uint offset) { return asfloat(materials.Load(id * 288 + offset * 4)); }
float3 triple(uint id, uint offset) { return asfloat(materials.Load3(id * 288 + offset * 4)); }
#endif

struct Surface {
    uint materialId;
    float3 offsetNormal;
    bool inside;
    float base_weight;
    float3 base_color;
    float base_diffuse_roughness;
    float base_metalness;
    float specular_weight;
    float3 specular_color;
    float specular_roughness;
    float specular_ior;
    float specular_roughness_anisotropy;
    float transmission_weight;
    float3 transmission_color;
    float transmission_depth;
    float3 transmission_scatter;
    float transmission_scatter_anisotropy;
    float transmission_dispersion_scale;
    float transmission_dispersion_abbe_number;
    float subsurface_weight;
    float3 subsurface_color;
    float subsurface_radius;
    float3 subsurface_radius_scale;
    float subsurface_scatter_anisotropy;
    float fuzz_weight;
    float3 fuzz_color;
    float fuzz_roughness;
    float coat_weight;
    float3 coat_color;
    float coat_roughness;
    float coat_roughness_anisotropy;
    float coat_ior;
    float coat_darkening;
    float thin_film_weight;
    float thin_film_thickness;
    float thin_film_ior;
    float emission_luminance;
    float3 emission_color;
    float geometry_opacity;
    bool geometry_thin_walled;
    float3 geometry_normal;
    float3 geometry_coat_normal;
    float3 geometry_tangent;
    float3 geometry_coat_tangent;
};

float3 safeNormal(float3 v, float3 fallback) {
    float l2 = dot(v,v);
    return l2 > 1e-12 ? v * rsqrt(max(l2,1e-12)) : fallback;
}

float3 tangent(float3 n, float3 hint) {
    float3 axis = abs(n.y) < 0.99 ? float3(0,1,0) : float3(1,0,0);
    return safeNormal(hint - n * dot(hint,n), normalize(cross(axis,n)));
}

float3 linearRGB(float3 c) {
    return select(c <= 0.04045, c / 12.92, pow((c + 0.055) / 1.055, 2.4));
}

float4 rawTexel(uint address) {
    uint rgba = texels[address];
    return float4((uint4(rgba) >> uint4(0,8,16,24)) & 255) / 255.0;
}
float4 texel(uint address) {
    float4 c = rawTexel(address);
    return float4(linearRGB(c.rgb), c.a);
}
#if VERA_ACTORS
float4 rawTexel(uint address, bool actor) {
    if (!actor) return rawTexel(address);
    uint rgba = actorTexels[address];
    return float4((uint4(rgba) >> uint4(0,8,16,24)) & 255) / 255.0;
}
float4 texel(uint address, bool actor) {
    float4 c = rawTexel(address, actor);
    return float4(linearRGB(c.rgb), c.a);
}
#endif

// The bilinear footprint at repeated UVs crosses at most one edge per
// axis. Avoid integer remainder by the variable texture dimensions.
uint4 footprint(uint3 region, float2 uv, out float2 f) {
    float2 p = frac(uv) * float2(region.yz) - 0.5;
    f = frac(p);
    int2 i = int2(floor(p));
    uint2 lo = select(i < 0,region.yz-1,select(i >= int2(region.yz),uint2(0),uint2(i)));
    uint2 hi = select(lo+1 == region.yz,uint2(0),lo+1);
    uint y0 = region.x + lo.y * region.y;
    uint y1 = region.x + hi.y * region.y;
    return uint4(y0+lo.x,y0+hi.x,y1+lo.x,y1+hi.x);
}

#include "texture_array.slang"
float4 baseTexture(uint id, float2 uv) {
#if VERA_ACTORS
    uint3 region = actorMaterial(id) ? actorTextureRegion(id) : uint3(triple(id,68));
#else
    uint3 region = uint3(triple(id,68));
#endif
#if VERA_TEXTURE_ARRAY
#if VERA_ACTORS
    if (!actorMaterial(id) && arrayTextureSize(region)) return sampleBaseArray(id,uv);
#else
    if (arrayTextureSize(region)) return sampleBaseArray(id,uv);
#endif
#endif
    if (region.y == 0 || region.z == 0) return 1.0;
    float2 f;
    uint4 addr = footprint(region,uv,f);
#if VERA_ACTORS
    bool actor = actorMaterial(id);
    return lerp(lerp(texel(addr.x, actor), texel(addr.y, actor), f.x),
                lerp(texel(addr.z, actor), texel(addr.w, actor), f.x), f.y);
#else
    return lerp(lerp(texel(addr.x), texel(addr.y), f.x),
                lerp(texel(addr.z), texel(addr.w), f.x), f.y);
#endif
}

// Paired textures use the same UV footprint. The second plane is linear,
// stored directly after base RGBA with no padding between the two planes.
void applyDetail(uint id, float2 uv, float3 bitangent, inout Surface s) {
    if (parameter(id,71) != -1.0) return;
#if VERA_ACTORS
    uint3 region = actorMaterial(id) ? actorTextureRegion(id) : uint3(triple(id,68));
#else
    uint3 region = uint3(triple(id,68));
#endif
    float2 f;
    uint4 addr = footprint(region,uv,f) + region.y*region.z;
#if VERA_ACTORS
    bool actor = actorMaterial(id);
    float4 d = lerp(lerp(rawTexel(addr.x, actor), rawTexel(addr.y, actor), f.x),
                    lerp(rawTexel(addr.z, actor), rawTexel(addr.w, actor), f.x), f.y);
#else
    float4 d = lerp(lerp(rawTexel(addr.x),rawTexel(addr.y),f.x),
                    lerp(rawTexel(addr.z),rawTexel(addr.w),f.x),f.y);
#endif
    float2 xy = d.xy*2.0-1.0;
    float3 n = s.geometry_normal, t = s.geometry_tangent;
    float3 b = cross(n,t);
    // Recover the imported +V direction on mirrored UV islands and backfaces.
    b *= sign(dot(b,bitangent));
    if (dot(bitangent,bitangent) > 0.0) {
        n = safeNormal(n*sqrt(saturate(1.0-dot(xy,xy))) + t*xy.x + b*xy.y,n);
        s.geometry_normal = n;
        s.geometry_tangent = tangent(n,t);
    }
    s.specular_roughness = d.z;
    s.base_metalness = d.w;
}

// Same linear alpha and repeat filtering as baseTexture, without RGB decode.
float textureAlpha(uint3 region, float2 uv) {
    float2 f;
    uint4 addr = footprint(region,uv,f);
    uint4 rgba = uint4(texels[addr.x],texels[addr.y],texels[addr.z],texels[addr.w]);
    float4 alpha = float4(rgba >> 24) / 255.0;
    return lerp(lerp(alpha.x,alpha.y,f.x),lerp(alpha.z,alpha.w,f.x),f.y);
}
#if VERA_ACTORS
float textureAlpha(uint3 region, float2 uv, bool actor) {
    if (!actor) return textureAlpha(region, uv);
    float2 f;
    uint4 addr = footprint(region,uv,f);
    uint4 rgba = uint4(actorTexels[addr.x],actorTexels[addr.y],actorTexels[addr.z],actorTexels[addr.w]);
    float4 alpha = float4(rgba >> 24) / 255.0;
    return lerp(lerp(alpha.x,alpha.y,f.x),lerp(alpha.z,alpha.w,f.x),f.y);
}
#endif

bool covered(uint id, float alpha, float threshold) {
    float cutoff = parameter(id,67);
    return cutoff >= 0 ? alpha >= cutoff : alpha > threshold;
}

#include "material_graph.slang"

Surface surface(uint id, float4 albedo, float3 n, float3 t, float3 v) {
    Surface s;
    s.materialId = id;
    s.inside = dot(n,v) < 0;
    s.base_weight = parameter(id,0);
    s.base_color = triple(id,1) * albedo.rgb;
    s.base_diffuse_roughness = parameter(id,4);
    s.base_metalness = parameter(id,5);
    s.specular_weight = parameter(id,6);
    s.specular_color = triple(id,7);
    s.specular_roughness = parameter(id,10);
    s.specular_ior = max(0.001, parameter(id,11));
    s.specular_roughness_anisotropy = parameter(id,12);
    s.transmission_weight = parameter(id,13);
    s.transmission_color = triple(id,14);
    s.transmission_depth = parameter(id,17) * 0.01;
    s.transmission_scatter = triple(id,18);
    s.transmission_scatter_anisotropy = parameter(id,21);
    s.transmission_dispersion_scale = parameter(id,22);
    s.transmission_dispersion_abbe_number = parameter(id,23);
    s.subsurface_weight = parameter(id,24);
    s.subsurface_color = triple(id,25);
    s.subsurface_radius = parameter(id,28) * 0.01;
    s.subsurface_radius_scale = triple(id,29);
    s.subsurface_scatter_anisotropy = parameter(id,32);
    s.fuzz_weight = parameter(id,33);
    s.fuzz_color = triple(id,34);
    s.fuzz_roughness = parameter(id,37);
    s.coat_weight = parameter(id,38);
    s.coat_color = triple(id,39);
    s.coat_roughness = parameter(id,42);
    s.coat_roughness_anisotropy = parameter(id,43);
    s.coat_ior = parameter(id,44);
    s.coat_darkening = parameter(id,45);
    s.thin_film_weight = parameter(id,46);
    s.thin_film_thickness = parameter(id,47);
    s.thin_film_ior = parameter(id,48);
    s.emission_luminance = parameter(id,49);
    s.emission_color = triple(id,50);
    s.geometry_opacity = parameter(id,53) * albedo.a;
    s.geometry_thin_walled = parameter(id,54) > 0.5;
    s.geometry_normal = safeNormal(triple(id,55),n);
    s.geometry_coat_normal = safeNormal(triple(id,58),n);
    if (dot(s.geometry_normal,v) < 0) s.geometry_normal = -s.geometry_normal;
    if (dot(s.geometry_coat_normal,v) < 0) s.geometry_coat_normal = -s.geometry_coat_normal;
    s.geometry_tangent = tangent(s.geometry_normal,safeNormal(triple(id,61),t));
    s.geometry_coat_tangent = tangent(s.geometry_coat_normal,safeNormal(triple(id,64),t));
#if VERA_DAY_FULL
    s.transmission_weight = s.thin_film_weight = s.coat_weight = s.fuzz_weight = s.subsurface_weight = 0.0;
#else
    evaluateGraph(id,s,v);
#endif
    // Keep ray origins on the visible side even with a steep detail normal.
    s.offsetNormal = s.geometry_normal;
    return s;
}

static const float invPi = 0.31830988618;
float sq(float x) { return x*x; }
float pow5(float x) { return x*x*x*x*x; }
float reflectance(float ior) { return sq((ior-1.0)/(ior+1.0)); }
float schlick(float f0, float c) { return lerp(f0,1.0,pow5(1.0-saturate(c))); }

float3 fresnel(Surface s, float c) {
    float3 dielectric = saturate(s.specular_weight * s.specular_color * schlick(reflectance(s.specular_ior),c));
    float3 metal = lerp(s.base_color*s.base_weight,s.specular_color,pow5(1.0-saturate(c)));
    float3 f = lerp(dielectric,metal,s.base_metalness);
    if (s.thin_film_weight > 0) {
        // Three representative wavelengths. Thickness and wavelength in micrometres.
        float eta = max(1.0,s.thin_film_ior);
        float optical = sqrt(max(0.0,eta*eta - 1.0 + c*c));
        float3 phase = 12.5663706 * optical * s.thin_film_thickness / float3(0.650,0.550,0.450);
        float top = schlick(reflectance(eta),c);
        float3 bottom = lerp(float3(reflectance(s.specular_ior/eta)),metal,s.base_metalness);
        float3 interference = 2.0 * sqrt(max(0.0,top*bottom)) * cos(phase);
        float3 film = (top + bottom + interference) / max(1e-5,1.0 + top*bottom + interference);
        f = lerp(f,saturate(film),s.thin_film_weight);
    }
    return f;
}

// Anisotropic GGX with height-correlated Smith masking. Includes the light cosine.
float ggx(float3 n, float3 t, float3 v, float3 l, float3 h, float roughness, float anisotropy) {
    float nv = max(1e-4,dot(n,v));
    float nl = saturate(dot(n,l));
    float3 b = cross(n,t);
    float r2 = max(0.002,roughness*roughness);
    float stretch = sqrt(max(0.01,1.0-0.9*anisotropy));
    float2 a = float2(r2/stretch,r2*stretch);
    float2 hm = float2(dot(t,h),dot(b,h)) / a;
    float d = invPi / (a.x*a.y*sq(dot(hm,hm)+sq(dot(n,h))));
    float2 vm = float2(dot(v,t),dot(v,b)) * a;
    float2 lm = float2(dot(l,t),dot(l,b)) * a;
    float g = 0.5 / max(1e-6,nl*sqrt(dot(vm,vm)+nv*nv)+nv*sqrt(dot(lm,lm)+nl*nl));
    return d * g * nl;
}

float3 direct(Surface s, float3 v, float3 l) {
    float3 n = s.geometry_normal;
    float3 h = safeNormal(v+l,n);
    float nl = saturate(dot(n,l));
    float nv = saturate(dot(n,v));
    float vh = saturate(dot(v,h));
    float3 f = fresnel(s,vh);
    float3 spec = f * ggx(n,s.geometry_tangent,v,l,h,s.specular_roughness,s.specular_roughness_anisotropy);
    // Rough diffuse fit, with a local wrapped-light approximation for SSS.
    float r = sq(s.base_diffuse_roughness);
    float rough = 1.0 - 0.5*r/(r+0.33) + 0.45*r/(r+0.09)*max(0.0,dot(v,l)-nl*nv)/max(max(nl,nv),1e-4);
    float3 diffuse = s.base_weight * s.base_color * (rough*nl);
    if (s.subsurface_weight > 0) {
        float3 radius = s.subsurface_radius_scale * s.subsurface_radius;
        float3 wrap = radius/(radius+0.01);
        float3 wrapped = saturate((dot(n,l)+wrap)/(1.0+wrap));
        float through = saturate(-dot(n,l)) * (s.geometry_thin_walled ? 1.0 : 0.5);
        float3 scatter = lerp(wrapped,through,0.5+0.5*s.subsurface_scatter_anisotropy);
        diffuse = lerp(diffuse,s.subsurface_color*scatter,s.subsurface_weight);
    }
    float3 result = spec + (1.0-f) * diffuse * invPi * (1.0-s.base_metalness)*(1.0-s.transmission_weight);
    if (s.coat_weight > 0) {
        float3 cn = s.geometry_coat_normal;
        float cf = schlick(reflectance(s.coat_ior),vh);
        float3 tint = s.coat_color*s.coat_color;
        float3 filter = tint*(1.0-cf)*lerp(1.0,1.0-cf,s.coat_darkening);
        float coat = cf * ggx(cn,s.geometry_coat_tangent,v,l,h,s.coat_roughness,s.coat_roughness_anisotropy);
        result = lerp(result,result*filter+coat,s.coat_weight);
    }
    if (s.fuzz_weight > 0) {
        float rim = pow(saturate(1.0-dot(n,h)),lerp(7.0,0.5,s.fuzz_roughness));
        result = lerp(result,s.fuzz_color*invPi*nl,s.fuzz_weight*rim);
    }
    return result;
}

float3 transmittance(Surface s, float distanceM) {
    float3 c = saturate(s.transmission_color);
    if (s.transmission_depth <= 0.0 || s.geometry_thin_walled) return c;
    return pow(c,max(1e-6,distanceM/s.transmission_depth));
}
