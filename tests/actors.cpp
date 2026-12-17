#include "pose.hpp"
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <vera/assets.hpp>

using namespace vera::assets;

static void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}

static bool close(float a, float b) {
    const float scale = std::max(1.f, std::max(std::fabs(a), std::fabs(b)));
    return std::fabs(a - b) <= 2e-4f * scale;
}

int main(int argc, char **argv) try {
    check(argc == 3, "usage: vera-actor-test pack.vera expected.txt");
    Stream stream(argv[1]);
    auto actors = stream.actors();
    check(actors && !actors->list.empty(), "Pack has no actors");
    check(stream.stats().actor_bytes == actors->bytes(), "Actor byte statistics differ");

    std::ifstream in(argv[2]);
    check(bool(in), "Cannot open expected poses");
    std::size_t records = 0;
    in >> records;
    check(records > 0, "No expected pose records");

    for (std::size_t r = 0; r < records; ++r) {
        std::string tag;
        std::size_t actorIndex = 0, joints = 0, vertices = 0, weights = 0;
        int clip = 0;
        float time = 0;
        in >> tag >> actorIndex >> clip >> time >> joints >> vertices >> weights;
        check(tag == "record" && actorIndex < actors->list.size(), "Invalid expected record");
        const auto &actor = actors->list[actorIndex];
        check(actor.joint_nodes.size() == joints && actor.vertices.size() == vertices &&
                  actor.default_weights.size() == weights,
              "Expected record shape does not match the actor");

        std::vector<float> globals(joints * 16), expectedJoints(joints * 16);
        std::vector<float> expectedWeights(weights), expectedVertices(vertices * 6);
        for (auto &v : globals)
            in >> v;
        for (auto &v : expectedJoints)
            in >> v;
        for (auto &v : expectedWeights)
            in >> v;
        for (auto &v : expectedVertices)
            in >> v;
        check(bool(in), "Truncated expected poses");

        const auto pose = evaluate(actor, clip, time);
        check(pose.joints.size() == joints, "Pose joint count mismatch");
        for (std::size_t j = 0; j < joints; ++j)
            for (int k = 0; k < 16; ++k)
                check(close(pose.joints[j][k], expectedJoints[j * 16 + k]),
                      "Pose joint matrix differs from the Python sampler");
        const auto fromGlobals = skinFromGlobals(actor, globals.data(), std::uint32_t(joints));
        check(fromGlobals.joints.size() == joints, "skinFromGlobals joint count mismatch");
        for (std::size_t j = 0; j < joints; ++j)
            for (int k = 0; k < 16; ++k)
                check(close(fromGlobals.joints[j][k], expectedJoints[j * 16 + k]),
                      "skinFromGlobals differs from the Python sampler");
        check(pose.weights.size() == weights, "Pose weight count mismatch");
        for (std::size_t w = 0; w < weights; ++w)
            check(close(pose.weights[w], expectedWeights[w]), "Pose weights differ from Python");

        std::vector<Vertex> out;
        deform(actor, pose, out);
        check(out.size() == vertices, "Deformed vertex count mismatch");
        for (std::size_t v = 0; v < vertices; ++v)
            for (int k = 0; k < 3; ++k) {
                if (!close(out[v].position[k], expectedVertices[v * 6 + k]))
                    throw std::runtime_error("Deformed position differs from Python reference at record " +
                                             std::to_string(r) + " actor " + std::to_string(actorIndex) +
                                             " clip " + std::to_string(clip) + " v " + std::to_string(v) +
                                             " k " + std::to_string(k) + " got " +
                                             std::to_string(out[v].position[k]) + " expected " +
                                             std::to_string(expectedVertices[v * 6 + k]));
                if (!close(out[v].normal[k], expectedVertices[v * 6 + 3 + k]))
                    throw std::runtime_error("Deformed normal differs from Python reference at record " +
                                             std::to_string(r) + " actor " + std::to_string(actorIndex) +
                                             " clip " + std::to_string(clip) + " v " + std::to_string(v) +
                                             " k " + std::to_string(k));
            }
    }
    std::cout << "actors=" << actors->list.size() << " records=" << records << '\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
