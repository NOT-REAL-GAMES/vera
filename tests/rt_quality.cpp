#include <vera/vera.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <vector>

static void require(bool cond, const char *msg) {
    if (!cond) {
        std::cerr << "rt-quality test failed: " << msg << '\n';
        std::exit(1);
    }
}

int main() {
    VeraConfig cfg = vera_default_config();
    cfg.width = 128;
    cfg.height = 128;
    cfg.gpu = 0;
    vera::Renderer grid(cfg);

    auto q = grid.rtQuality();
    require(q[0] == VERA_RT_MEDIUM && q[1] == VERA_RT_MEDIUM &&
            q[2] == VERA_RT_MEDIUM && q[3] == VERA_RT_MEDIUM,
            "default RT quality must be Medium (2,2,2,2)");

    const std::array<uint32_t, 4> custom{VERA_RT_LOW, VERA_RT_OFF, VERA_RT_HIGH, VERA_RT_MEDIUM};
    grid.setRTQuality(custom);
    require(grid.rtQuality() == custom, "rtQuality getter should match setter");

    const uint32_t invalid[4] = {0, 4, 2, 2};
    require(vera_set_rt_quality(grid.get(), invalid) == 0, "tier > 3 must be rejected");
    require(vera_set_rt_quality(nullptr, custom.data()) == 0, "null renderer must be rejected");
    require(vera_set_rt_quality(grid.get(), nullptr) == 0, "null array must be rejected");
    require(grid.rtQuality() == custom, "failed setter must leave prior quality unchanged");

    VeraConfig vcfg = vera_default_config();
    vcfg.width = 256;
    vcfg.height = 144;
    vcfg.gpu = 0;
    vcfg.scene = "voxels";
    vcfg.flags = VERA_ENABLE_RT | VERA_DEFERRED | VERA_RESIDENT | VERA_DAYLIGHT | VERA_SPARSE_RT;
    vcfg.temporal = 1;
    vcfg.scale_percent = 50;
    vcfg.jitter = 1;

    try {
        vera::Renderer vox(vcfg);
        VeraFrame f = vera_default_frame();
        f.work = VERA_WORLD;
        f.effects = 15;
        f.budget_ms = 0;
        f.capture = 1;

        const std::array<std::array<uint32_t, 4>, 5> presets{{
            {VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM, VERA_RT_MEDIUM},
            {VERA_RT_OFF, VERA_RT_OFF, VERA_RT_OFF, VERA_RT_OFF},
            {VERA_RT_LOW, VERA_RT_LOW, VERA_RT_LOW, VERA_RT_LOW},
            {VERA_RT_MEDIUM, VERA_RT_OFF, VERA_RT_MEDIUM, VERA_RT_OFF},
            {VERA_RT_HIGH, VERA_RT_HIGH, VERA_RT_HIGH, VERA_RT_HIGH},
        }};
        std::vector<uint32_t> px(size_t(vcfg.width) * vcfg.height);
        for (const auto &p : presets) {
            vox.setRTQuality(p);
            require(vox.rtQuality() == p, "voxel renderer rtQuality mismatch");
            f.camera_cut = 1;
            auto ticket = vox.render(f);
            vox.wait(ticket.value);
            require(vera_read(vox.get(), ticket.value, px.data(), nullptr, px.size()) != 0,
                    "vera_read failed for RT quality preset");
        }
    } catch (const std::exception &e) {
        std::cerr << "rt-quality voxel RT test failed: " << e.what() << '\n';
        return 1;
    }

    std::cout << "rt-quality passed\n";
    return 0;
}
