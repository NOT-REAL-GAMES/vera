// Geometry conversion helper for bistro_geometry.py. The FBX may contain many
// instances of a mesh. Material overrides and geometric transforms live on nodes.
#include <ufbx.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

struct Vertex {
    float xyz[3], normal[3], uv[2];
    uint32_t material;
};
static_assert(sizeof(Vertex) == 36);

static void count(size_t n) {
    if (n > std::numeric_limits<uint32_t>::max())
        throw std::runtime_error("Scene too large for 32-bit indices");
    auto value = static_cast<uint32_t>(n);
    std::cout.write(reinterpret_cast<const char *>(&value), sizeof(value));
}

static void write_string(ufbx_string s) {
    count(s.length);
    if (s.length)
        std::cout.write(s.data, s.length);
}

int main(int argc, char **argv) try {
    if (argc != 2)
        throw std::runtime_error("Expected one FBX path");
    ufbx_load_opts options{};
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1.0;
    options.generate_missing_normals = true;
    ufbx_error error{};
    std::unique_ptr<ufbx_scene, decltype(&ufbx_free_scene)> scene(ufbx_load_file(argv[1], &options, &error),
                                                                  ufbx_free_scene);
    if (!scene)
        throw std::runtime_error(error.description.data);

    count(scene->materials.count);
    for (auto *material : scene->materials) {
        write_string(material->name);
        for (auto *property : {"DiffuseColor", "NormalMap", "SpecularColor", "EmissiveColor"}) {
            ufbx_string path{};
            for (const auto &texture : material->textures) {
                if (!std::strcmp(texture.material_prop.data, property))
                    path = texture.texture->relative_filename;
            }
            write_string(path);
        }
    }

    size_t ntri = 0;
    for (auto *node : scene->nodes) {
        if (node->mesh)
            ntri += node->mesh->num_triangles;
        if (node->camera) {
            // A native FBX camera points along the node's X axis.
            auto m = node->geometry_to_world;
            double d = 10.0 / std::hypot(m.m00, m.m10, m.m20);
            std::fprintf(stderr, "%s --eye %g %g %g --target %g %g %g\n", node->name.data, m.m03, m.m13,
                         m.m23, m.m03 + d * m.m00, m.m13 + d * m.m10, m.m23 + d * m.m20);
        }
    }
    if (!ntri || ntri > std::numeric_limits<uint32_t>::max() / 3)
        throw std::runtime_error("Invalid triangle count");
    std::vector<Vertex> vertices;
    vertices.reserve(ntri * 3);
    std::vector<uint32_t> corners;
    for (auto *node : scene->nodes) {
        const auto *mesh = node->mesh;
        if (!mesh)
            continue;
        const auto model = node->geometry_to_world;
        const auto normal_matrix = ufbx_matrix_for_normals(&model);
        const bool mirrored = ufbx_matrix_determinant(&model) < 0;
        corners.resize(mesh->max_face_triangles * 3);
        for (size_t i = 0; i < mesh->faces.count; ++i) {
            auto face = mesh->faces[i];
            if (face.num_indices < 3)
                continue;
            const auto slot = mesh->face_material.count ? mesh->face_material[i] : 0;
            if (slot >= node->materials.count)
                throw std::runtime_error("Missing face material");
            auto mat = node->materials[slot]->typed_id;
            auto triangles = ufbx_triangulate_face(corners.data(), corners.size(), mesh, face);
            for (size_t j = 0; j < triangles * 3; ++j) {
                const auto k = corners[mirrored ? (j / 3 * 3 + 2 - j % 3) : j];
                auto p = ufbx_transform_position(&model, ufbx_get_vertex_vec3(&mesh->vertex_position, k));
                auto n =
                    ufbx_transform_direction(&normal_matrix, ufbx_get_vertex_vec3(&mesh->vertex_normal, k));
                auto uv = mesh->vertex_uv.exists ? ufbx_get_vertex_vec2(&mesh->vertex_uv, k) : ufbx_vec2{};
                auto len = std::hypot(n.x, n.y, n.z);
                if (!(len > 0))
                    throw std::runtime_error("Invalid normal");
                vertices.push_back({{float(p.x), float(p.y), float(p.z)},
                                    {float(n.x / len), float(n.y / len), float(n.z / len)},
                                    {float(uv.x), float(1 - uv.y)},
                                    mat});
            }
        }
    }
    if (vertices.size() != ntri * 3)
        throw std::runtime_error("Triangle count changed during conversion");
    scene.reset();

    // Exact weld includes normals, UV seams, and material boundaries.
    std::vector<uint32_t> indices(vertices.size());
    ufbx_vertex_stream stream{vertices.data(), vertices.size(), sizeof(Vertex)};
    size_t nverts = ufbx_generate_indices(&stream, 1, indices.data(), indices.size(), nullptr, &error);
    if (!nverts)
        throw std::runtime_error(error.description.data);
    count(nverts);
    count(ntri);
    std::cout.write(reinterpret_cast<const char *>(vertices.data()), nverts * sizeof(Vertex));
    std::cout.write(reinterpret_cast<const char *>(indices.data()), indices.size() * sizeof(uint32_t));
    return std::cout.flush() ? 0 : 1;
} catch (const std::exception &e) {
    std::fprintf(stderr, "Bistro import failed: %s\n", e.what());
    return 1;
}
