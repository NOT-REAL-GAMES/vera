#include "stage_cache.hpp"
#include <vera/assets.hpp>

#include <chrono>
#include <fstream>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#ifdef __linux__
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace vera::assets;
using namespace std::chrono_literals;

static std::uint64_t reads() {
    // Only block-backed file reads reach this counter on Linux.
    std::ifstream in("/proc/self/io");
    std::string name;
    std::uint64_t value = 0;
    while (in >> name >> value)
        if (name == "read_bytes:")
            return value;
    return 0;
}

int main(int argc, char **argv) try {
    if(argc>1 && (std::string(argv[1])=="prepare"||std::string(argv[1])=="inspect"||std::string(argv[1])=="export")) return vera::stage::streamTool(argc,argv);
    static constexpr const char *help =
        "usage: vera-stream pack.vera [max_districts] [--sequential] [--cold-file] [--prove-gib N]";
    if (argc < 2)
        throw std::runtime_error(help);
    std::optional<std::uint64_t> limit;
    bool sequential = false, cold = false;
    std::uint64_t proof = 0;
    for (int i = 2; i < argc; i++) {
        std::string arg = argv[i];
        if (arg == "--sequential")
            sequential = true;
        else if (arg == "--cold-file")
            cold = true;
        else if (arg == "--prove-gib" && i + 1 < argc) {
            const std::string size = argv[++i];
            if (proof || size.empty() || size.find_first_not_of("0123456789") != std::string::npos)
                throw std::runtime_error(help);
            auto n = std::stoull(size);
            if (!n || n > UINT64_MAX >> 30)
                throw std::runtime_error(help);
            proof = n << 30;
        } else if (!limit && arg.find_first_not_of("0123456789") == std::string::npos) {
            limit = std::stoull(arg);
            if (!*limit)
                throw std::runtime_error(help);
        } else
            throw std::runtime_error(help);
    }
    if (proof && !sequential)
        throw std::runtime_error("--prove-gib requires --sequential");
#ifndef __linux__
    if (proof)
        throw std::runtime_error("--prove-gib requires Linux process storage counters");
#endif
    if (cold) {
#ifdef __linux__
        int fd = open(argv[1], O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            throw std::runtime_error("Cannot open pack for file-local eviction");
        int err = fsync(fd);
        if (!err)
            err = posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        close(fd);
        if (err)
            throw std::runtime_error("Cannot request file-local eviction");
#else
        throw std::runtime_error("--cold-file requires Linux");
#endif
    }
    const auto start = std::chrono::steady_clock::now();
    const auto before = reads();
    auto storage = [before]() {
        auto now = reads();
        return now < before ? 0 : now - before;
    };
    if (sequential) {
        bool met = false;
        std::cout << "district,elapsed_s,unique_bytes,storage_bytes,decoded_bytes,peak_page_bytes,pages,"
                     "texel_sum\n";
        sweep(argv[1], [&](const SweepStats &s) {
            const auto disk = storage();
            const auto elapsed =
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            std::cout << s.district << ',' << elapsed << ',' << s.bytes << ',' << disk << ','
                      << s.decoded_bytes << ',' << s.peak_page_bytes << ',' << s.pages << ',' << s.texel_sum
                      << std::endl;
            met = proof && s.bytes > proof && disk > proof;
            return !met && (!limit || s.district + 1 < *limit);
        });
        if (proof && !met)
            throw std::runtime_error(
                "Distinct payload and storage reads must both exceed the requested size");
        return 0;
    }
    Stream stream(argv[1]);
    if (auto actors = stream.actors(); actors && !actors->list.empty()) {
        std::cout << "# actors " << actors->list.size() << " bytes " << actors->bytes() << '\n';
        for (std::size_t i = 0; i < actors->list.size(); ++i) {
            const auto &a = actors->list[i];
            std::cout << "# actor " << i << " name " << a.name << " vertices " << a.vertices.size()
                      << " triangles " << a.indices.size() / 3 << " joints " << a.joint_nodes.size()
                      << " targets " << a.targets.size() << " clips " << a.clips.size()
                      << " bind_radius " << a.bind_radius << " animated_radius " << a.animated_radius
                      << '\n';
        }
    }
    std::uint32_t districts = stream.districts();
    if (limit)
        districts = std::min<std::uint64_t>(districts, *limit);
    if (!districts)
        throw std::runtime_error("max_districts must be positive");
    std::uint64_t peak = 0;
    auto visit = [&](float x, float z) {
        stream.update(x, 4, z);
        while (stream.stats().busy)
            std::this_thread::sleep_for(1ms);
        const auto stats = stream.stats();
        if (stats.errors)
            throw std::runtime_error("page read failed");
        peak = std::max(stats.ram_bytes, peak);
    };
    // Sample all 80 tiles per profile district. This is deliberately a loader
    // test. Unlike rendering, it waits so every request actually reaches disk.
    std::cout << "district,elapsed_s,unique_bytes,requested_bytes,storage_bytes,peak_asset_bytes,evictions\n";
    for (std::uint32_t i = 0; i < districts; i++) {
        const float origin = stream.camera(i * 50.).eye[2] - 6.f;
        for (float z : {-46.f, -118.f, -190.f, -238.f})
            for (float x : {-48.f, 24.f, 72.f})
                visit(x, origin + z);
        const auto stats = stream.stats();
        visit(72.f, origin - 238.f);
        if (stream.stats().bytes_read != stats.bytes_read)
            throw std::runtime_error("repeated request incurred disk traffic");
        auto seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::cout << i << ',' << seconds << ',' << stats.unique_bytes_read << ',' << stats.bytes_read << ','
                  << storage() << ',' << peak << ',' << stats.evictions << std::endl;
    }
} catch (const std::exception &err) {
    std::cerr << err.what() << '\n';
    return 1;
}
