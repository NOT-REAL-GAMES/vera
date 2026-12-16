// Use the same meshlet layout and grid as the renderer benchmark.
#include "../src/cluster_mesh.hpp"
using namespace vera::cluster;

#if VERA_CLUSTER_DEVICE
#include "cluster_device.hpp"
#endif
int main(int argc, char **argv) try {
#if VERA_CLUSTER_DEVICE
    bool reverse = argc == 5 && std::string_view(argv[4]) == "--reverse";
    unsigned samples = 0;
    if (argc != 2) {
        if ((argc != 4 && !reverse) || std::string_view(argv[2]) != "--timings")
            throw std::runtime_error("usage: vera-cluster-device scene.vera [--timings count [--reverse]]");
        auto n = std::stoul(argv[3]);
        if (!n || n > 1000)
            throw std::runtime_error("expected 1 to 1000 timing samples");
        samples = unsigned(n);
    }
#else
    if (argc != 2)
        throw std::runtime_error("usage: vera-cluster-study scene.vera");
#endif
    vera::assets::Budgets budget;
    budget.resident = true;
    vera::assets::Stream stream(argv[1], budget);
    auto scene = stream.coarse();
#if VERA_CLUSTER_DEVICE
    auto start = Timer::now();
#endif
    auto [points, groups] = prepare(*scene, scene->indices);
#if VERA_CLUSTER_DEVICE
    auto preprocess = elapsed(start);
    for (unsigned cap : {reverse ? 256u : 128u, reverse ? 128u : 256u}) {
        CookTime cpu;
        cpu.preprocess = preprocess;
        start = Timer::now();
        for (auto &batch : groups) {
            batch.build(points, cap);
            cpu.spatial += batch.spatialMs;
        }
        cpu.remap = elapsed(start) - cpu.spatial;
        start = Timer::now();
        Study trial(points, groups, grid14);
        trial.bounds();
        trial.protect();
        cpu.quantize = elapsed(start);
        start = Timer::now();
        trial.verify();
        cpu.verify = elapsed(start);
        runDevice(trial, cap, cpu, samples, reverse);
    }
#else
    std::cout
        << "max_triangles,class,grid_mm,triangles,clusters,unique_positions,cluster_vertices,shared_copies,"
           "independent_seam_copies,independent_max_gap_mm,source_degenerate,tiny_faces,naive_collapsed,"
           "naive_flipped,naive_unsafe,oversize_copies,protected_copies,float_table_records,seam_errors,"
           "unsafe_after,max_error_mm,rms_error_mm,indexed_input_bytes,packed_input_bytes\n";
    for (unsigned cap : {128u, 256u}) {
        for (auto &batch : groups)
            batch.build(points, cap);
        independentGrid(points, groups);
        for (unsigned precision : {10u, 12u, 13u, 14u, 15u, 16u}) {
            Study trial(points, groups, std::ldexp(1., -int(precision)));
            trial.bounds();
            trial.protect();
            trial.verify();
            trial.report(cap);
            std::cout.flush();
        }
    }
#endif
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
}
