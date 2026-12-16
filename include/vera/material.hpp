#pragma once
#include <cstdint>
namespace vera::assets {
// OpenPBR Surface v1.1.2 nodedef order. Zero normal/tangent vectors select the
// mesh frame. Distances are in centimetres, thin-film thickness in micrometres.
// Each material is 18 float4s. Offsets here are in floats.
struct Material {
    enum Offset : std::uint32_t {
        base_weight = 0,
        base_color = 1,
        base_diffuse_roughness = 4,
        base_metalness = 5,
        specular_weight = 6,
        specular_color = 7,
        specular_roughness = 10,
        specular_ior = 11,
        specular_roughness_anisotropy = 12,
        transmission_weight = 13,
        transmission_color = 14,
        transmission_depth = 17,
        transmission_scatter = 18,
        transmission_scatter_anisotropy = 21,
        transmission_dispersion_scale = 22,
        transmission_dispersion_abbe_number = 23,
        subsurface_weight = 24,
        subsurface_color = 25,
        subsurface_radius = 28,
        subsurface_radius_scale = 29,
        subsurface_scatter_anisotropy = 32,
        fuzz_weight = 33,
        fuzz_color = 34,
        fuzz_roughness = 37,
        coat_weight = 38,
        coat_color = 39,
        coat_roughness = 42,
        coat_roughness_anisotropy = 43,
        coat_ior = 44,
        coat_darkening = 45,
        thin_film_weight = 46,
        thin_film_thickness = 47,
        thin_film_ior = 48,
        emission_luminance = 49,
        emission_color = 50,
        geometry_opacity = 53,
        geometry_thin_walled = 54,
        geometry_normal = 55,
        geometry_coat_normal = 58,
        geometry_tangent = 61,
        geometry_coat_tangent = 64,
        alpha_cutoff = 67,
        texel_offset = 68,
        texture_width = 69,
        texture_height = 70,
        graph_block = 71,
    };
    float values[72] = {
        1.0f, // 0 base_weight
        0.8f, 0.8f, 0.8f, // 1 base_color
        0.0f, // 4 base_diffuse_roughness
        0.0f, // 5 base_metalness
        1.0f, // 6 specular_weight
        1, 1, 1, // 7 specular_color
        0.3f, // 10 specular_roughness
        1.5f, // 11 specular_ior
        0.0f, // 12 specular_roughness_anisotropy
        0.0f, // 13 transmission_weight
        1, 1, 1, // 14 transmission_color
        0.0f, // 17 transmission_depth
        0, 0, 0, // 18 transmission_scatter
        0.0f, // 21 transmission_scatter_anisotropy
        0.0f, // 22 transmission_dispersion_scale
        20.0f, // 23 transmission_dispersion_abbe_number
        0, // 24 subsurface_weight
        0.8f, 0.8f, 0.8f, // 25 subsurface_color
        1.0f, // 28 subsurface_radius
        1.0f, 0.5f, 0.25f, // 29 subsurface_radius_scale
        0.0f, // 32 subsurface_scatter_anisotropy
        0.0f, // 33 fuzz_weight
        1, 1, 1, // 34 fuzz_color
        0.5f, // 37 fuzz_roughness
        0.0f, // 38 coat_weight
        1, 1, 1, // 39 coat_color
        0.0f, // 42 coat_roughness
        0.0f, // 43 coat_roughness_anisotropy
        1.6f, // 44 coat_ior
        1.0f, // 45 coat_darkening
        0, // 46 thin_film_weight
        0.5f, // 47 thin_film_thickness
        1.4f, // 48 thin_film_ior
        0.0f, // 49 emission_luminance
        1, 1, 1, // 50 emission_color
        1, // 53 geometry_opacity
        0, // 54 geometry_thin_walled
        0, 0, 0, // 55 geometry_normal
        0, 0, 0, // 58 geometry_coat_normal
        0, 0, 0, // 61 geometry_tangent
        0, 0, 0, // 64 geometry_coat_tangent
        -1, // 67 alpha_cutoff
        0, // 68 texel_offset
        0, // 69 texture_width
        0, // 70 texture_height
        // -1 selects a second RGBA8 plane (normal XY, roughness, metalness).
        0, // 71 graph_block
    };
};
static_assert(sizeof(Material) == 288);
} // namespace vera::assets
