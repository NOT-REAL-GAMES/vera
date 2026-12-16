#include "sparse_sampling.hpp"
#include <stdexcept>

namespace {
void check(bool success, const char *reason) {
    if (!success)
        throw std::runtime_error(reason);
}

void checkPhases(const vera::SparseGrid &g) {
    std::array<bool, 64> seen{};
    for (unsigned f = 0; f < g.step.width * g.step.height; ++f) {
        const auto p = g.offset(f);
        const auto index = p.y * g.step.width + p.x;
        check(index < seen.size() && !seen[index], "invalid or repeated sparse phase");
        seen[index] = true;
    }
}
} // namespace

int main() {
    // Partial cells on both axes for every grid.
    constexpr VkExtent2D size{1281, 745};
    constexpr uint32_t dense = 641 * 373, standard = 641 * 187, fallback = 257 * 187;
    check(vera::SparseSampling(size, 0).active().sites() == standard, "bare sparse RT must start at 2x4");
    check(vera::SparseSampling(size, VERA_SPARSE_2X4).active().sites() == standard, "explicit 2x4");
    check(vera::SparseSampling(size, VERA_SPARSE_2X2).active().sites() == dense, "explicit 2x2");
    check(vera::SparseSampling(size, VERA_SPARSE_5X4).active().sites() == fallback, "explicit 5x4");
    for (uint32_t flags : {0u, uint32_t(VERA_SPARSE_2X2), uint32_t(VERA_SPARSE_5X4)})
        check(vera::SparseSampling(size, flags).densest().sites() == dense, "guide must fit the 2x2 grid");

    vera::SparseSampling grid(size, 0);
    grid.update(16.67, 0, 0, true);
    for (int i = 0; i < VERA_IN_FLIGHT; ++i)
        grid.update(16.67, 200, 20, false);
    check(grid.active().sites() == standard, "startup timing leaked into grid");
    grid.update(16.67, 27, 18, false);
    check(grid.active().sites() == standard, "one slow frame changed density");
    grid.update(16.67, 27, 18, false);
    check(grid.active().sites() == fallback, "sustained pressure did not fall back to 5x4");
    checkPhases(grid.active());
    for (int i = 0; i < 40; ++i)
        grid.update(16.67, 40, 30, false);
    check(grid.active().sites() == fallback, "fell below the 5x4 fallback");
    for (int i = 0; i < 10; ++i)
        grid.update(16.67, 5, 2, false);
    check(grid.active().sites() == fallback, "insufficient recovery hysteresis");
    for (int i = 0; i < 2; ++i)
        grid.update(16.67, 5, 2, false);
    check(grid.active().sites() == standard, "failed to recover 2x4");
    checkPhases(grid.active());
    for (int i = 0; i < 40; ++i)
        grid.update(16.67, 5, 2, false);
    check(grid.active().sites() == dense, "headroom did not refine to 2x2");
    checkPhases(grid.active());
    for (int i = 0; i < 200; ++i)
        grid.update(16.67, 1, .5, false);
    check(grid.active().sites() == dense, "refined past the 2x2 maximum");
    // Not enough headroom for 2x2: stay at the default.
    grid.update(16.67, 99, 1, true);
    check(grid.active().sites() == standard, "camera cut retained old load");
    for (int i = 0; i < 200; ++i)
        grid.update(16.67, 12, 8, false);
    check(grid.active().sites() == standard, "refined to 2x2 without headroom");
    grid.update(0, 1, .5, false);
    check(grid.active().sites() == standard, "a zero budget must pin the selected grid");
}
