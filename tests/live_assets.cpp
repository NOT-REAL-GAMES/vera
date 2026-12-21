#include <vera/vera.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace {
void check(bool valid, const char *why) {
    if (!valid)
        throw std::runtime_error(why);
}
template<class F> void eventually(F ready) {
    auto limit = std::chrono::steady_clock::now() + 20s;
    while (!ready()) {
        check(std::chrono::steady_clock::now() < limit, "Timed out waiting for live geometry");
        std::this_thread::sleep_for(1ms);
    }
}
void run(const char *pack, const char *actor, const char *large, bool rt, bool sparse, bool actors,
         bool lamps = false) {
    constexpr int width = 192, height = 112;
    auto c = vera_default_config();
    c.scene = actors ? actor : pack;
    c.width = width;
    c.height = height;
    c.flags = VERA_DAYLIGHT | VERA_RESIDENT | VERA_DEFERRED | VERA_LIVE_ASSETS;
    c.ram_bytes = 1u << 20;
    if (lamps)
        c.flags |= VERA_POINT_LIGHTS;
    if (rt)
        c.flags |= VERA_ENABLE_RT;
    if (sparse) {
        c.flags |= VERA_SPARSE_RT | VERA_SPARSE_2X4;
        c.temporal = 2;
    }
    if (std::getenv("VERA_TEST_VALIDATE"))
        c.flags |= VERA_VALIDATE;
    c.jitter = 0;
    vera::Renderer renderer(c);
    auto *v = renderer.get();
    if (lamps) {
        const VeraPointLight light[] = {{{2, 1, 5}, 12, {40, 12, 4}}};
        renderer.setPointLights(light);
        renderer.setDaylight(true);
    }
    auto f = vera_default_frame();
    f.work = VERA_WORLD;
    f.manual_camera = 1;
    f.effects = rt ? 15 : 0;
    f.eye[2] = 9;
    f.budget_ms = sparse ? 16.67f : 0;
    f.capture = 1;
    f.camera_cut = 1;
    VeraMetrics m{};
    auto depth = [&] {
        auto ticket = renderer.render(f);
        m = renderer.wait(ticket.value);
        std::vector<float> z(width * height);
        std::vector<uint32_t> color(z.size());
        check(vera_read(v, ticket.value, color.data(), z.data(), z.size()), vera_error());
        return z;
    };
    auto original = depth();
    const auto initialVram = m.vram_bytes;
    if (sparse)
        check(std::abs(m.rates[0] - .125f) < .001f, "Live sparse grid did not start at 2x4");
    auto ready = [&](uint64_t id, bool fail = false) {
        VeraAssetStatus status{};
        eventually([&] {
            status = renderer.assetStatus(id);
            if (status.pending)
                renderer.render(f);
            return !status.pending;
        });
        check(bool(status.failed) == fail, fail ? "Expected a rejected asset" : status.error);
        return status;
    };
    std::array<float, 16> pose{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 4, 0, 0, 0, 1};
    renderer.submitAsset(1, 1, pack, pose.data());
    check(ready(1).radius > 0, "Missing model bounds");
    check(!vera_asset_transform(v, 1, pose.data()) && !vera_asset_remove(v, 1), "Preview editable");
    check(!vera_asset_submit(v, 1, 1, pack, nullptr, 0), "Stale revision accepted");
    auto preview = depth();
    check(preview != original, "Missing preview");
    renderer.submitAsset(1, 2, "does-not-exist.vera");
    check(ready(1, true).revision == 1 && depth() == preview, "Failure destroyed preview");
    renderer.cancelAsset(1);
    check(original == depth(), "Rollback lost the old world");
    renderer.submitAsset(1, 3, large, nullptr, true);
    check(ready(1, true).error[0] != 0, "Missing low memory error");
    renderer.cancelAsset(1);
    check(original == depth(), "Failed open replaced old scene");
    renderer.submitAsset(1, 4, pack, pose.data());
    renderer.cancelAsset(1);
    check(!vera_asset_commit(v, 1), "Cancelled worker could commit");
    renderer.submitAsset(2, 1, pack, pose.data());
    ready(2);
    renderer.commitAsset(2);
    check(vera_stream_control(v, 1, 1), vera_error());
    renderer.transformAsset(2, pose);
    check(renderer.assetStatus(2).committed, "Eviction relocked an accepted model");
    check(vera_stream_control(v, 0, 0), vera_error());
    renderer.submitAsset(3, 1, pack, pose.data());
    ready(3);
    renderer.removeAsset(2);
    renderer.cancelAsset(3);
    check(depth() == original, "Rollback resurrected an unrelated deleted model");
    const unsigned count = actors ? 10 : 1;
    for (unsigned i = 1; i <= count; ++i) {
        pose[3] = float(i - 1) * 3.f;
        renderer.submitAsset(i, 5, pack, pose.data());
        ready(i);
        renderer.commitAsset(i);
        renderer.render(f);
    }
    check(vera_asset_status(v, 1, nullptr) == 0, "Null output accepted");
    renderer.submitAsset(22, 1, actor, nullptr, true);
    check(ready(22).actor_count == 2, "Missing actor parts");
    check(!vera_asset_actor_play(v, 22, 0, 0, 1), "Preview playback enabled");
    auto first = depth();
    f.seconds = 5;
    check(depth() == first, "Clip started before acceptance");
    renderer.commitAsset(22);
    check(depth() == first, "Clip did not start at zero");
    f.seconds += .75f;
    eventually([&] { return depth() != first; });
    check(renderer.assetActorInfo(22, 0).clip_count, "Missing actor clip");
    renderer.playAssetActor(22, 0, 0, true);
    renderer.removeAsset(22);
    eventually([&] { return std::ranges::min(depth()) == 1.f; });
    renderer.clearAssets();
    f.seconds = 0;
    check(depth() == original, "Clear did not restore base scene");
    for (unsigned i = 0; i < VERA_IN_FLIGHT; ++i)
        depth();
    check(m.vram_bytes <= initialVram && !m.upload_failures, "Rollback retained GPU storage");
    check(!vera_validation_errors(v), "Vulkan validation errors");
}
} // namespace
int main(int argc, char **argv) try {
    check(argc == 4, "Expected mesh, actor and oversized packs");
    run(argv[1], argv[2], argv[3], false, false, false);
    run(argv[1], argv[2], argv[3], true, false, false);
    run(argv[1], argv[2], argv[3], true, true, false);
    run(argv[1], argv[2], argv[3], true, true, true);
    run(argv[1], argv[2], argv[3], true, true, false, true);
    run(argv[1], argv[2], argv[3], true, true, true, true);
} catch (const std::exception &e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
