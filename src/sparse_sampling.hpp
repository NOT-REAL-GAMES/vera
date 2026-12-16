#pragma once
#include <vera/vera.h>
#include <array>
#include <cstdint>

namespace vera {
// The guide is allocated once at maximum density. Only its active rectangle
// and the number of trace workgroups change. Resolve always covers every pixel.
struct SparseGrid {
    VkExtent2D step, extent;
    uint32_t sites() const { return extent.width * extent.height; }

    VkOffset2D offset(uint32_t frame) const {
        const auto period = step.width * step.height;
        // Coprime with every supported period. Avoid a repeated position
        // when the scramble advances at the end of an eight-frame cycle.
        const auto stride = period == 8 ? 3u : 7u;
        const auto slot = (stride * frame + frame / period) % period;
        return {int32_t(slot % step.width), int32_t(slot / step.width)};
    }
};

class SparseSampling {
    static constexpr VkExtent2D steps[] = {{2, 4}, {3, 4}, {4, 4}, {5, 4}, {5, 5},
                                           {6, 5}, {6, 6}, {8, 6}, {8, 8}};
    VkExtent2D input;
    uint32_t first, level;
    uint32_t settling{}, over{}, spare{};

    SparseGrid grid(uint32_t i) const {
        const auto s = steps[i];
        return {s, {(input.width + s.width - 1) / s.width, (input.height + s.height - 1) / s.height}};
    }

    void select(uint32_t i) {
        level = i;
        over = spare = 0;
        // The next two completed samples still belong to the previous grid.
        settling = VERA_IN_FLIGHT - 1;
    }

  public:
    SparseSampling(VkExtent2D size, bool dense) : input(size), first(dense ? 0u : 3u), level(first) {}
    SparseGrid active() const { return grid(level); }

    void update(double budget, double gpu, double trace, bool reset) {
        if (budget == 0 || reset) {
            select(first);
            settling = VERA_IN_FLIGHT; // Also ignore the cut's shadow and acceleration builds.
            return;
        }
        if (settling) {
            --settling;
            return;
        }
        if (gpu <= 0)
            return;
        // Only the first dispatch scales with site count. Visibility, full
        // resolution material shading and reconstruction keep their cost.
        auto predicted = [&](uint32_t i) { return gpu - trace + trace * grid(i).sites() / active().sites(); };
        if (gpu > .96 * budget) {
            spare = 0;
            if (level + 1 == std::size(steps) || ++over < 2)
                return;
            uint32_t next = level + 1;
            while (trace > 0 && next + 1 < std::size(steps) && predicted(next) > .90 * budget)
                ++next;
            select(next);
        } else {
            over = 0;
            if (level > first && predicted(level - 1) < .86 * budget) {
                if (++spare >= 12)
                    select(level - 1);
            } else
                spare = 0;
        }
    }
};
} // namespace vera
