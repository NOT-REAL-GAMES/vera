#pragma once
#include "core.hpp"
#include <fstream>
#include <sstream>
namespace vera {
// Calibration consumes only frames explicitly donated by the application.
// The normal three-slot query readback supplies timings without an extra fence.
class Calibration {
    static constexpr unsigned trials = 15;
    struct Profile {
        double costs[4][trials]{};
        unsigned perPath[4]{};
        unsigned issued = 0, received = 0, winner = VERA_INDEXED;
        bool complete = false;
        std::string file;
    };
    Profile profiles[2];
    unsigned paths = 2;

  public:
    void init(const Context &ctx, const VeraConfig &cfg) {
        paths = (cfg.flags & VERA_ENABLE_OBJECTS) ? 4 : 2;
        if (ctx.cacheFile.empty() || (cfg.flags & VERA_CHECK_IDS))
            return;
        for (unsigned i = 0; i < 2; i++) {
            auto &p = profiles[i];
            std::ostringstream key;
            key << ctx.cacheFile << ".grid1." << std::hex << ctx.props.vendorID << '.' << ctx.props.deviceID
                << '.' << ctx.props.driverVersion;
            for (auto b : ctx.props.pipelineCacheUUID)
                key << '.' << unsigned(b);
            key << '.' << cfg.width << 'x' << cfg.height << '.' << paths << '.' << i;
            p.file = key.str();
            std::ifstream in(p.file);
            unsigned id;
            std::string marker;
            if (in >> marker >> id && marker == "vera-" VERA_GRID_VERSION && id < paths) {
                p.winner = id;
                p.complete = true;
                p.received = trials * paths;
            }
        }
    }
    uint32_t select(const VeraFrame &f, bool &sampling) {
        auto &p = profiles[f.work];
        sampling = false;
        if (f.path != VERA_AUTO)
            return f.path;
        if (f.allow_calibration && !p.complete && !f.capture && p.issued < trials * paths) {
            // Alternate ordering so a ramping GPU clock does not always favor the same option.
            unsigned candidate = p.issued % paths;
            if ((p.issued / paths) % 2)
                candidate = paths - 1 - candidate;
            ++p.issued;
            sampling = true;
            return candidate;
        }
        return p.winner;
    }
    unsigned samples(unsigned work) const { return profiles[work].received; }
    void observe(unsigned work, const VeraMetrics &m) {
        auto &p = profiles[work];
        if (p.complete)
            return;
        p.costs[m.selected_path][p.perPath[m.selected_path]++] = std::max(m.gpu_ms, m.cpu_ms);
        if (++p.received != paths * trials)
            return;
        for (unsigned i = 0; i < paths; ++i)
            std::sort(std::begin(p.costs[i]), std::end(p.costs[i]));
        // Only displace the default when the candidate beats it beyond the interquartile noise.
        for (unsigned i = 1; i < paths; ++i) {
            auto baseline = p.costs[p.winner], candidate = p.costs[i];
            if (candidate[trials / 2] < baseline[trials / 2] * .97 && candidate[11] < baseline[3])
                p.winner = i;
        }
        p.complete = true;
    }
    ~Calibration() {
        for (auto &p : profiles)
            if (p.complete && p.issued && !p.file.empty()) {
                try {
                    std::ofstream(p.file) << "vera-" VERA_GRID_VERSION " " << p.winner << '\n';
                } catch (...) {
                }
            }
    }
};
} // namespace vera
