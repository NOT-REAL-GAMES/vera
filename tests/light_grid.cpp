// Verify the actual GPU upload format without requiring a ray-query device.
#include "light_grid.hpp"
#include <array>
#include <iostream>

using namespace vera;

void audit(std::span<const VeraPointLight> lights, size_t budget) {
    auto words = LightGrid::build(lights, budget, false);
    auto packed = LightGrid::build(lights, budget, true);
    require(words.size() == packed.size(), "alias packing changed buffer size");
    require(words.size() * 4 <= budget, "grid exceeds memory budget");
    auto scalar = [&](size_t i) { return std::bit_cast<float>(words.at(i)); };
    glm::vec3 low(scalar(0), scalar(1), scalar(2));
    float step = 1 / scalar(3);
    require(words.at(7) == (1 + lights.size()) * 32, "invalid grid header offset");
    for (unsigned k = 0; k < words[4] * words[5] * words[6]; ++k) {
        auto header = words[7] / 4 + 2 * k;
        auto offset = words.at(header) / 4, count = words.at(header + 1);
        std::vector<double> pdf(count);
        std::vector<bool> present(lights.size());
        for (unsigned j = 0; j < count; ++j) {
            auto start = offset + j * 4;
            auto light = words.at(start);
            require(light < lights.size() && !present[light], "invalid or duplicate lamp ID");
            auto alias = offset + 4 * words.at(start + 2);
            require((packed.at(start) & 65535u) == light && packed.at(start) >> 16 == words.at(alias) &&
                        packed.at(start + 1) == words.at(start + 1) &&
                        packed.at(start + 2) == words.at(alias + 3) &&
                        packed.at(start + 3) == words.at(start + 3),
                    "changed alias draw or PDF");
            present[light] = true;
            auto threshold = scalar(start + 1);
            require(threshold >= 0 && threshold <= 1, "invalid alias table probability");
            pdf[j] += threshold / count;
            pdf.at(words.at(start + 2)) += (1 - threshold) / count;
        }
        for (unsigned j = 0; j < count; ++j)
            require(std::abs(pdf[j] * scalar(offset + j * 4 + 3) - 1) < .00001, "wrong importance weight");
        glm::vec3 center =
            low + step * (glm::vec3(k % words[4], k / words[4] % words[5], k / (words[4] * words[5])) + .5f);
        for (unsigned j = 0; j < lights.size(); ++j) {
            auto delta =
                glm::max(glm::abs(center - glm::make_vec3(lights[j].position)) - step * .5f, glm::vec3(0.f));
            require(glm::length(delta) >= lights[j].radius || present[j], "missing affecting light");
        }
    }
}

int main() try {
    std::array<VeraPointLight, 32> rig;
    for (unsigned i = 0; i < rig.size(); ++i)
        rig[i] = {{float(i) - 12, float(i % 3), 0}, 4 + float(i % 5), {float(i * i), 0, 0}};
    audit({}, 40);
    audit(rig, 1024 * 1024);
    const auto minimum = 40 + rig.size() * 48;
    audit(rig, minimum);
    try {
        LightGrid::build(rig, minimum - 1);
    } catch (const std::runtime_error &) {
        return 0;
    }
    throw std::runtime_error("invalid memory budget accepted");
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
