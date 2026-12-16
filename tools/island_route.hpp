#pragma once
#include <vera/vera.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

namespace vera::island {
// Keep the route in the benchmark so a cache can be replayed without opening
// the source layers or depending on the importer's camera enumeration order.
inline constexpr std::array names{"shotCam",   "birdseyeCam", "palmsCam", "beachCam",
                                  "dunesACam", "rootsCam",    "grassCam"};
inline constexpr std::array<unsigned, names.size()> cuts{1, 6, 3, 2, 5, 4, 0};
inline constexpr unsigned flightSeconds = 60;
inline constexpr unsigned cutSeconds = 2;
using Cameras = std::array<VeraCamera, names.size()>;

inline unsigned cutIndex(unsigned i, unsigned frames) {
    return cuts[size_t(uint64_t(i) * cuts.size() / frames)];
}

// Cubic Hermite interpolation with slope limiting. In particular, the final
// descent stays above the lowest authored eye instead of dipping into the sand.
inline float interpolate(float a, float b, float c, float d, float t) {
    auto slope = [](float left, float right) {
        return left * right > 0 ? 2 * left * right / (left + right) : 0.f;
    };
    return b + t * t * (3 - 2 * t) * (c - b) +
           t * (1 - t) * ((1 - t) * slope(b - a, c - b) - t * slope(c - b, d - c));
}

inline void fly(const Cameras &poses, VeraFrame &frame, unsigned i, unsigned frames) {
    const double x = double(i) * (poses.size() - 1) / (frames - 1);
    const auto j = std::min(size_t(x), poses.size() - 2);
    const auto &a = poses[j ? j - 1 : 0], &b = poses[j], &c = poses[j + 1],
               &d = poses[std::min(j + 2, poses.size() - 1)];
    float t = float(x - double(j));
    frame.manual_camera = 1;
    // Source cameras may store targets at arbitrary focus distances.
    auto direction = [](const VeraCamera &camera, unsigned axis) {
        const auto &v = camera.target, &p = camera.eye;
        return (v[axis] - p[axis]) / std::hypot(v[0] - p[0], v[1] - p[1], v[2] - p[2]);
    };
    for (unsigned k = 0; k < 3; ++k) {
        frame.eye[k] = interpolate(a.eye[k], b.eye[k], c.eye[k], d.eye[k], t);
        frame.target[k] =
            frame.eye[k] + interpolate(direction(a, k), direction(b, k), direction(c, k), direction(d, k), t);
    }
}
} // namespace vera::island
