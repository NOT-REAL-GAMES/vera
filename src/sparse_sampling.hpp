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

// Grids from densest to coarsest: 2x2 is the ceiling, 2x4 the default start
// and 5x4 the fallback when a frame budget cannot be met.
class SparseSampling {
    static constexpr VkExtent2D steps[] = {{2, 2}, {2, 4}, {5, 4}};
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
    static uint32_t start(uint32_t flags) {
        return (flags & VERA_SPARSE_2X2) ? 0u : (flags & VERA_SPARSE_5X4) ? 2u : 1u;
    }
    SparseSampling(VkExtent2D size, uint32_t flags) : input(size), first(start(flags)), level(first) {}
    SparseGrid active() const { return grid(level); }
    // Size the guide and lighting field for this grid. Adaptation never exceeds it.
    SparseGrid densest() const { return grid(0); }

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
            if (level > 0 && predicted(level - 1) < .86 * budget) {
                if (++spare >= 12)
                    select(level - 1);
            } else
                spare = 0;
        }
    }
};
} // namespace vera
