#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vera/assets.hpp>
using namespace vera::assets;

static void check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
static Stats settle(Stream &stream) {
    using namespace std::chrono_literals;
    auto until = std::chrono::steady_clock::now() + 5s;
    while (stream.stats().busy && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(1ms);
    auto s = stream.stats();
    check(!s.busy && !s.errors, "Stream failed to settle");
    return s;
}
int main(int argc, char **argv) try {
    check(argc >= 2, "Missing route file");
    Stream stream(argv[1]);
    auto coarse = stream.coarse();
    check(!coarse->vertices.empty() && !coarse->texels.empty(), "Missing permanently resident world");
    check(stream.snapshot() == coarse, "Expected initial coarse frame");
    stream.update(0, 2, 6);
    auto a = settle(stream);
    check(a.resident_pages && a.pages_read > a.total_pages && !a.fallback_pages, "Missing details");
    check(a.bytes_read == a.unique_bytes_read, "Unexpected repeat read during initial assembly");
    check(stream.districts() == 1 && stream.camera(0).eye[2] == stream.camera(50).eye[2],
          "Default camera must wrap");
    auto detail = stream.snapshot();
    Stream gradual(argv[1]);
    auto last = gradual.stats();
    for (unsigned i = 0; i < a.resident_pages; ++i) {
        gradual.updateBudgeted(0, 2, 6, 1);
        auto now = settle(gradual);
        check(now.pages_read == last.pages_read + 1, "Overloaded frame must advance by one page");
        last = now;
    }
    check(!last.fallback_pages && gradual.snapshot()->indices == detail->indices,
          "Budgeted stream did not converge");
    gradual.updateBudgeted(0, 0, 5000, 1);
    settle(gradual);
    check(gradual.snapshot() == gradual.coarse(), "Budgeted stream did not evict");

    Budgets pinned;
    pinned.resident = true;
    Stream fixed(argv[1], pinned);
    auto full = fixed.snapshot();
    fixed.pause(true);
    fixed.update(0, 2, -140);
    fixed.evict();
    check(!fixed.stats().busy && fixed.stats().resident_pages == fixed.stats().total_pages &&
              fixed.stats().pages_read == fixed.stats().total_pages && fixed.snapshot() == full &&
              full->indices.size() >= detail->indices.size() && full->texels.size() > coarse->texels.size(),
          "Pinned world must retain all finest pages");
    check(detail->indices.size() > coarse->indices.size(), "No geometry LOD change");
    stream.update(0, 2, 6);
    check(settle(stream).bytes_read == a.bytes_read, "Unneeded I/O on stable frame");
    stream.pause(true);
    stream.evict();
    stream.update(0, 2, -140);
    check(stream.snapshot() == coarse && stream.stats().bytes_read == a.bytes_read,
          "Cold jump lost fallback");
    stream.pause(false);
    auto b = settle(stream);
    check(b.revision != a.revision && b.bytes_read > a.bytes_read && b.evictions > 0,
          "Failed to refine after jump");
    check(detail->revision == a.revision && detail->indices.size() > coarse->indices.size(),
          "Mutated previous snapshot");
    for (unsigned i = 0; i < 5; i++)
        check(route(10 * i).environment == i, "Incorrect camera segment");
    Stream limited(argv[1], {a.coarse_bytes, a.coarse_bytes});
    limited.update(0, 2, 6);
    auto s = settle(limited);
    check(s.fallback_pages && !s.resident_pages && s.vram_bytes == s.coarse_bytes, "Budget exceeded");
    Budgets small_buffer;
    small_buffer.max_buffer_bytes = a.coarse_bytes;
    Stream constrained(argv[1], small_buffer);
    constrained.update(0, 2, 6);
    check(settle(constrained).fallback_pages > 0, "Storage buffer cap silently exceeded");
    bool rejected = false;
    try {
        Stream bad(argv[1], {0, 0});
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    check(rejected, "Insufficient budget was accepted");
    std::cout << "assets coarse=" << a.coarse_bytes << " detailed=" << a.ram_bytes
              << " pages=" << b.pages_read << '\n';
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
