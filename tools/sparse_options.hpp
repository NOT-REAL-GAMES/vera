#pragma once
#include <vera/vera.h>
#include <stdexcept>
#include <string_view>

namespace vera {
inline constexpr uint32_t sparseGridFlags = VERA_SPARSE_2X2 | VERA_SPARSE_2X4 | VERA_SPARSE_5X4;

// Bare --sparse-rt starts at 2x4. A budget adapts between 2x2 and 5x4.
inline void parseSparseRT(VeraConfig &cfg, int &i, int argc, const char *const *argv) {
    if (cfg.flags & VERA_SPARSE_RT)
        throw std::invalid_argument("Specify --sparse-rt only once");
    cfg.flags |= VERA_SPARSE_RT;
    if (i + 1 == argc || argv[i + 1][0] == '-')
        return;
    std::string_view grid = argv[++i];
    if (grid == "2x2")
        cfg.flags |= VERA_SPARSE_2X2;
    else if (grid == "5x4")
        cfg.flags |= VERA_SPARSE_5X4;
    else if (grid != "2x4")
        throw std::invalid_argument("--sparse-rt expects 2x2, 2x4 or 5x4");
}

inline const char *sparseGrid(const VeraConfig &cfg) {
    return (cfg.flags & VERA_SPARSE_2X2) ? "2x2" : (cfg.flags & VERA_SPARSE_5X4) ? "5x4" : "2x4";
}
} // namespace vera
