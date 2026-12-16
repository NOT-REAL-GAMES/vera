#include "sparse_sampling.hpp"
#include <stdexcept>

namespace {
void check(bool success, const char *reason) {
    if (!success)
        throw std::runtime_error(reason);
}
} // namespace

int main() {
    for (bool dense : {true, false}) {
        vera::SparseSampling grid({1280, 745}, dense);
        const auto maxSites = grid.active().sites();
        check(maxSites == (dense ? 640u : 256u) * 187, "incorrect maximum grid");
        grid.update(16.67, 0, 0, true);
        for (int i = 0; i < VERA_IN_FLIGHT; ++i)
            grid.update(16.67, 200, 20, false);
        check(grid.active().sites() == maxSites, "startup timing leaked into grid");
        grid.update(16.67, 27, 18, false);
        check(grid.active().sites() == maxSites, "one slow frame changed density");
        grid.update(16.67, 27, 18, false);
        check(grid.active().sites() < maxSites, "sustained pressure did not reduce density");
        const auto afterDrop = grid.active().sites();
        for (int i = 0; i < VERA_IN_FLIGHT - 1; ++i)
            grid.update(16.67, 30, 10, false);
        check(grid.active().sites() == afterDrop, "stale timings caused an extra drop");
        for (int i = 0; i < 10; ++i)
            grid.update(16.67, 5, 2, false);
        check(grid.active().sites() == afterDrop, "insufficient recovery hysteresis");
        for (int i = 0; i < 140; ++i)
            grid.update(16.67, 5, 2, false);
        check(grid.active().sites() == maxSites, "failed to recover selected density");
        // Without per-pass timestamps the controller moves one step at a time.
        // Exercise partial cells and every phase of each grid along that path.
        for (int i = 0; i < 45; ++i) {
            const auto g = grid.active();
            std::array<bool, 64> seen{};
            for (unsigned f = 0; f < g.step.width * g.step.height; ++f) {
                const auto p = g.offset(f);
                const auto index = p.y * g.step.width + p.x;
                check(index < seen.size() && !seen[index], "invalid or repeated sparse phase");
                seen[index] = true;
            }
            grid.update(16.67, 30, 0, false);
        }
        check(grid.active().sites() == 160 * 94, "incorrect minimum grid");
        grid.update(16.67, 99, 1, true);
        check(grid.active().sites() == maxSites, "camera cut retained old load");
    }
}
