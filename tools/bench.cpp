#include "point_lights.hpp"
#include "sparse_options.hpp"
#include <vera/vera.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <vector>

using namespace std;
namespace {
using Clock = chrono::steady_clock;
using Series = vector<double>;
constexpr const char *paths[] = {"indexed", "mesh",       "objects", "mesh-objects",
                                 "auto",    "individual", "indirect"};
constexpr const char *works[] = {"single", "patches", "world"};
constexpr const char *serModes[] = {"compute",    "raygen", "direction", "material", "bounce",
                                    "validation", "hits",   "stratum",   "surface"};
constexpr unsigned environments = 5;
constexpr unsigned segmentSeconds = 10;
constexpr unsigned routeSeconds = environments * segmentSeconds;

unsigned targetFPS(unsigned work, unsigned effects) {
    return work == VERA_WORLD ? (effects ? 120u : 240u) : 1000u;
}

struct Options {
    VeraConfig config = vera_default_config();
    unsigned frames = 3000, warmup = 300, repeats = 1, mask = 0;
    int path = VERA_INDEXED, work = -1;
    bool verify = false, gate = false, allEffects = false, teleport = false, fixed = false, calibrate = false;
    bool manual = false;
    array<float, 3> eye{}, target{}, dolly{};
    float yawDegrees = 0;
    unsigned yawPeriod = 0;
    bool moving = false;
    unsigned ser = 0;
    double time = 0, step = 0;
    float sparseBudget = 0;
    string csv, image, lights, video;
    unsigned videoStride = 1;
};

void usage() {
    cout << R"(vera-bench [options]
  --work single|patches|both   one million visible triangles (default both)
  --path indexed|mesh|objects|mesh-objects|individual|indirect|auto|all
  --calibrate  allow the automatic path to sample alternatives during warmup
  --frames N --warmup N --repeat N --gpu N --width N --height N
  --verify   check primitive IDs and depth in an untimed grid run
  --validate enable Khronos validation
  --scene FILE --rt MASK --all-effects --fixed --teleport
  --sparse-rt [5x4|2x4]   sparse daylight RT with --resident --deferred --compact --rt 15
      Traces one site per input block (default 5x4, higher density 2x4).
      Requires --scene, --temporal 1..4 and either --fixed (60 FPS deadline)
      or --budget MS (adaptive grid, e.g. --budget 16.67 for 60 FPS).
  --reference-rt | --independent-ao | --restir-gi | --restir-fast
      Coherent full-rate daylight shares AO and GI by default.
      --independent-ao and both experimental ReSTIR modes apply to that path only.
  --lights FILE [--restir-di | --di-reference] (night, requires --resident --deferred --fixed --rt 15)
  --ser compute|raygen|direction|material|bounce|validation|hits|stratum|surface
      Requires -DVERA_SER=ON for raygen modes, night DI + Fast GI.
  --resident (pin finest LOD) --daylight (omit synthetic street lamps)
  --eye X Y Z --target X Y Z   hold camera and scene time at --time
  --dolly X Y Z   translate both points by this vector over the timed frames
  --yaw-swing DEGREES FRAMES   oscillate the manual camera about Y, amplitude and period
  --unculled --compact --forward|--prepass|--deferred
  --time SECONDS --step SECONDS --scale PERCENT --temporal 0..4 --jitter
  --denoise | --no-denoise   coherent full-rate RT and --temporal 1..4 (default off)
  --ram-mib N --vram-mib N --csv FILE --image FILE.ppm --cache FILE
  --video-raw FILE [--video-stride N]  untimed RGBA8 scene frames 0,N,2N,... after warmup
  --gate  require native 3440x1440. Grid tests require at least 1000 frames.
          One world lap uses 12000 raster frames or 6000 adaptive RT frames
          with --rt 15. Each environment and the full lap must meet 99%.
)";
}

Options parse(int argc, char **argv) {
    Options o;
    auto &c = o.config;
    bool framesSet = false, eyeSet = false, targetSet = false, serSet = false;
    bool maskSet = false, pipelineSet = false, workSet = false;
    for (int i = 1; i < argc; i++) {
        string k = argv[i];
        auto next = [&]() {
            if (++i >= argc)
                throw runtime_error("missing value for " + k);
            return argv[i];
        };
        auto number = [&]() {
            auto v = next();
            unsigned x = 0;
            auto [end, ec] = from_chars(v, v + strlen(v), x);
            if (*end || ec != errc{})
                throw runtime_error("bad integer for " + k);
            return x;
        };
        auto coordinate = [&]() {
            auto v = next();
            float x = 0;
            auto [end, ec] = from_chars(v, v + strlen(v), x);
            if (*end || ec != errc{} || !isfinite(x))
                throw runtime_error("bad coordinate for " + k);
            return x;
        };
        auto seconds = [&]() {
            auto v = next();
            double x = 0;
            auto [end, ec] = from_chars(v, v + strlen(v), x);
            if (*end || ec != errc{} || !isfinite(x) || x < 0)
                throw runtime_error("bad duration for " + k);
            return x;
        };
        if (k == "--help") {
            usage();
            exit(0);
        } else if (k == "--verify")
            o.verify = true;
        else if (k == "--validate")
            c.flags |= VERA_VALIDATE;
        else if (k == "--unculled")
            c.flags |= VERA_NO_CULL;
        else if (k == "--compact")
            c.flags |= VERA_COMPACT;
        else if (k == "--resident")
            c.flags |= VERA_RESIDENT;
        else if (k == "--budget") {
            o.sparseBudget = coordinate();
            if (o.sparseBudget <= 0)
                throw runtime_error("--budget needs a positive number of milliseconds");
        } else if (k == "--sparse-rt")
            vera::parseSparseRT(c, i, argc, argv);
        else if (k == "--reference-rt")
            c.flags |= VERA_REFERENCE_RT;
        else if (k == "--independent-ao")
            c.flags |= VERA_INDEPENDENT_AO;
        else if (k == "--restir-gi")
            c.flags |= VERA_RESTIR_GI;
        else if (k == "--restir-fast")
            c.flags |= VERA_RESTIR_FAST;
        else if (k == "--ser") {
            string mode = next();
            auto it = find(begin(serModes), end(serModes), mode);
            if (it == end(serModes) || serSet)
                throw runtime_error("expected a single valid --ser mode");
            serSet = true;
            o.ser = unsigned(it - begin(serModes));
            if (o.ser)
                c.flags |= unsigned(VERA_RAYGEN) << (o.ser - 1);
        } else if (k == "--lights") {
            o.lights = next();
            c.flags |= VERA_POINT_LIGHTS;
        } else if (k == "--restir-di")
            c.flags |= VERA_RESTIR_DI;
        else if (k == "--di-reference")
            c.flags |= VERA_DI_REFERENCE;
        else if (k == "--daylight")
            c.flags |= VERA_DAYLIGHT;
        else if (k == "--forward" || k == "--prepass" || k == "--deferred") {
            pipelineSet = true;
            c.flags &= ~(VERA_DEFERRED | VERA_PREPASS);
            if (k == "--deferred")
                c.flags |= VERA_DEFERRED;
            if (k == "--prepass")
                c.flags |= VERA_PREPASS;
        } else if (k == "--gate")
            o.gate = true;
        else if (k == "--calibrate")
            o.calibrate = true;
        else if (k == "--width")
            c.width = number();
        else if (k == "--height")
            c.height = number();
        else if (k == "--gpu")
            c.gpu = number();
        else if (k == "--frames") {
            o.frames = number();
            framesSet = true;
        } else if (k == "--repeat")
            o.repeats = number();
        else if (k == "--warmup")
            o.warmup = number();
        else if (k == "--scene")
            c.scene = next();
        else if (k == "--eye") {
            o.eye = {coordinate(), coordinate(), coordinate()};
            eyeSet = true;
        } else if (k == "--target") {
            o.target = {coordinate(), coordinate(), coordinate()};
            targetSet = true;
        } else if (k == "--dolly") {
            o.dolly = {coordinate(), coordinate(), coordinate()};
            o.moving = true;
        } else if (k == "--yaw-swing") {
            o.yawDegrees = coordinate();
            o.yawPeriod = number();
            if (o.yawDegrees <= 0 || o.yawDegrees > 180 || o.yawPeriod < 4)
                throw runtime_error(
                    "--yaw-swing requires 0 < degrees <= 180 and at least four frames per cycle");
            o.moving = true;
        } else if (k == "--time")
            o.time = seconds();
        else if (k == "--step")
            o.step = seconds();
        else if (k == "--scale")
            c.scale_percent = number();
        else if (k == "--temporal")
            c.temporal = number();
        else if (k == "--jitter")
            c.jitter = 1;
        else if (k == "--denoise")
            c.flags |= VERA_DENOISE_RT;
        else if (k == "--no-denoise")
            c.flags &= ~VERA_DENOISE_RT;
        else if (k == "--rt") {
            maskSet = true;
            o.mask = number();
        } else if (k == "--all-effects")
            o.allEffects = true;
        else if (k == "--teleport")
            o.teleport = true;
        else if (k == "--fixed")
            o.fixed = true;
        else if (k == "--ram-mib")
            c.ram_bytes = uint64_t(number()) << 20;
        else if (k == "--vram-mib")
            c.vram_bytes = uint64_t(number()) << 20;
        else if (k == "--csv")
            o.csv = next();
        else if (k == "--image")
            o.image = next();
        else if (k == "--video-raw")
            o.video = next();
        else if (k == "--video-stride")
            o.videoStride = number();
        else if (k == "--cache")
            c.cache_path = next();
        else if (k == "--path") {
            string p = next();
            o.path = -2;
            for (int j = 0; j < 7; j++)
                if (p == paths[j])
                    o.path = j;
            if (p == "all")
                o.path = -1;
            if (o.path == -2)
                throw runtime_error("unknown path");
        } else if (k == "--work") {
            workSet = true;
            string w = next();
            o.work = w == "single" ? 0 : w == "patches" ? 1 : w == "both" ? -1 : -2;
            if (o.work == -2)
                throw runtime_error("unknown workload");
        } else
            throw runtime_error("unknown option " + k);
    }
    if (!o.frames || !o.repeats || o.mask > 15)
        throw runtime_error("invalid frame count, repeats or RT mask");
    if (!o.videoStride || (o.video.empty() && o.videoStride != 1))
        throw runtime_error("--video-stride requires --video-raw and a positive stride");
    if (!o.video.empty() && (!c.scene || o.gate || o.teleport || o.allEffects || o.repeats != 1 ||
                             !o.csv.empty() || !o.image.empty()))
        throw runtime_error("--video-raw needs one untimed scene run without --csv, --image or --teleport");
    const auto rtOverride =
        c.flags & (VERA_REFERENCE_RT | VERA_INDEPENDENT_AO | VERA_RESTIR_GI | VERA_RESTIR_FAST);
    if (o.sparseBudget && (!(c.flags & VERA_SPARSE_RT) || o.fixed))
        throw runtime_error("--budget requires --sparse-rt without --fixed");
    if (c.flags & VERA_SPARSE_RT) {
        if (!c.scene || !*c.scene || (!o.fixed && !o.sparseBudget) || !c.temporal || c.temporal > 4)
            throw runtime_error("--sparse-rt requires --scene, --temporal 1..4 and --fixed or --budget MS");
        if (o.gate || o.allEffects || (maskSet && o.mask != 15))
            throw runtime_error("--sparse-rt requires all four effects without --gate or --all-effects");
        if (workSet || o.calibrate || (pipelineSet && !(c.flags & VERA_DEFERRED)) || (c.flags & VERA_NO_CULL))
            throw runtime_error("--sparse-rt requires deferred rendering with compact scene draws");
        if (rtOverride || serSet ||
            (c.flags & (VERA_POINT_LIGHTS | VERA_RESTIR_DI | VERA_DI_REFERENCE | VERA_DENOISE_RT)))
            throw runtime_error("--sparse-rt cannot combine with night lighting, RT overrides or denoising");
        c.flags &= ~VERA_PREPASS;
        c.flags |= VERA_RESIDENT | VERA_DAYLIGHT | VERA_DEFERRED | VERA_COMPACT;
        o.mask = 15;
    }
    if (popcount(rtOverride) > 1)
        throw runtime_error(
            "choose at most one of --reference-rt, --independent-ao, --restir-gi and --restir-fast");
    o.manual = eyeSet || targetSet;
    if (o.manual && (!eyeSet || !targetSet || o.eye == o.target || !c.scene))
        throw runtime_error("manual camera requires --scene and distinct --eye X Y Z and --target X Y Z");
    if (o.moving && (!o.manual || o.frames < 2))
        throw runtime_error("camera motion needs --eye, --target and at least two timed frames");
    if (o.manual && (o.gate || o.teleport || (o.step && !o.moving)))
        throw runtime_error("manual camera holds time and cannot be used with --gate, --teleport or --step");
    if ((c.flags & VERA_RESIDENT) && (o.teleport || o.gate))
        throw runtime_error("--resident cannot measure streaming or teleportation");
    if ((c.flags & VERA_DAYLIGHT) && o.gate)
        throw runtime_error("the route gate requires the default lighting");
    if (c.scene) {
        o.work = VERA_WORLD;
        if (o.mask || o.allEffects)
            c.flags |= VERA_ENABLE_RT;
        if (o.verify || o.path != VERA_INDEXED)
            throw runtime_error("grid options incompatible with scene");
    } else if (o.mask || o.allEffects || o.teleport || rtOverride ||
               (c.flags & (VERA_RESIDENT | VERA_DAYLIGHT)))
        throw runtime_error("requires --scene");
    if (o.path < 0 || o.path == VERA_OBJECTS || o.path == VERA_MESH_OBJECTS || o.path == VERA_AUTO)
        c.flags |= VERA_ENABLE_OBJECTS;
    if ((c.flags & VERA_POINT_LIGHTS) && (o.lights.empty() || !o.fixed || o.mask != 15 || o.allEffects))
        throw runtime_error("--lights requires a light file, --rt 15 and --fixed");
    if ((c.flags & VERA_DENOISE_RT) && (!(c.flags & VERA_ENABLE_RT) || !c.temporal))
        throw runtime_error("--denoise requires --rt or --all-effects and --temporal 1..4");
    if (o.gate) {
        if (o.verify || c.scale_percent != 100 || c.width != 3440 || c.height != 1440 ||
            (c.temporal != 0 && c.temporal != 4))
            throw runtime_error("gate requires timed native 3440x1440 frames with no upscaling");
        if (c.scene) {
            auto hz = targetFPS(VERA_WORLD, o.mask);
            if (!framesSet)
                o.frames = routeSeconds * hz;
            if (o.allEffects || o.fixed || o.teleport || (o.mask && o.mask != 15) || !o.warmup ||
                o.frames != routeSeconds * hz || fmod(o.time, routeSeconds) != 0 ||
                (o.step != 0 && o.step != 1. / hz))
                throw runtime_error(
                    "scene gate needs one 50-second lap, nonzero warmup, default step, adaptive quality and "
                    "either 12000 raster frames or 6000 frames with --rt 15");
        } else if (o.frames < 1000)
            throw runtime_error("grid gate needs at least 1000 timed frames");
    }
    if (o.verify)
        c.flags |= VERA_CHECK_IDS;
    if (o.verify && !o.image.empty())
        throw runtime_error("use separate color and ID runs");
    return o;
}

void verify(vera::Renderer &v, const VeraConfig &c, VeraFrame f) {
    size_t n = size_t(c.width) * c.height;
    vector<uint32_t> ids(n);
    vector<float> depth(n), first;
    f.capture = 1;
    for (float time : {0.f, 0.7f}) {
        f.seconds = time;
        auto t = v.render(f);
        if (!vera_read(v.get(), t.value, ids.data(), depth.data(), n))
            throw runtime_error(vera_error());
        vector<unsigned char> seen(1000000);
        size_t count = 0, invalid = 0, changed = 0;
        for (size_t i = 0; i < n; i++) {
            if (ids[i] >= seen.size() || !(depth[i] > 0 && depth[i] < 1))
                invalid++;
            else if (!seen[ids[i]]) {
                seen[ids[i]] = 1;
                count++;
            }
            if (!first.empty() && depth[i] != first[i])
                changed++;
        }
        cout << works[f.work] << " " << paths[f.path] << " visible=" << count << " invalid_pixels=" << invalid
             << " depth_changes=" << changed << "\n";
        if (count != seen.size() || invalid || (!first.empty() && !changed))
            throw runtime_error("coverage verification failed");
        first = depth;
    }
}
void save(vera::Renderer &v, const VeraConfig &c, VeraFrame f, const string &path) {
    f.capture = 1;
    auto t = v.render(f);
    vector<uint32_t> px(size_t(c.width) * c.height);
    if (!vera_read(v.get(), t.value, px.data(), nullptr, px.size()))
        throw runtime_error(vera_error());
    ofstream out(path, ios::binary);
    out << "P6\n" << c.width << " " << c.height << "\n255\n";
    for (auto p : px)
        out.write(reinterpret_cast<char *>(&p), 3);
    if (!out)
        throw runtime_error("screenshot write failed");
}

struct Distribution {
    Series intervals, gpu, cpu, up, setup, rayBuild, visibility, lighting, glass, delivery;
    unsigned missed{};
    void add(const VeraMetrics &m, double interval, double budget) {
        intervals.push_back(interval);
        gpu.push_back(m.gpu_ms);
        cpu.push_back(m.cpu_ms);
        up.push_back(m.reconstruction_ms);
        setup.push_back(m.setup_ms);
        rayBuild.push_back(m.ray_build_ms);
        visibility.push_back(m.visibility_ms);
        lighting.push_back(m.lighting_ms);
        glass.push_back(m.glass_ms);
        delivery.push_back(m.delivery_ms);
        missed += interval > budget;
    }
    bool withinBudget() const { return !intervals.empty() && 100ull * missed <= intervals.size(); }
    void print(bool world) {
        auto median = [](Series &a) {
            auto mid = a.begin() + (a.size() - 1) / 2;
            nth_element(a.begin(), mid, a.end());
            return *mid;
        };
        sort(intervals.begin(), intervals.end());
        auto quantile = [&](double p) { return intervals[size_t(ceil(intervals.size() * p)) - 1]; };
        cout << fixed << setprecision(4) << " cpu50=" << median(cpu) << " gpu50=" << median(gpu)
             << " up50=" << median(up) << " p99=" << quantile(.99) << " p99.9=" << quantile(.999)
             << " max=" << intervals.back();
        if (world)
            cout << " setup50=" << median(setup) << " ray_build50=" << median(rayBuild)
                 << " visibility50=" << median(visibility) << " lighting50=" << median(lighting)
                 << " glass50=" << median(glass) << " delivery50=" << median(delivery);
        cout << " ms misses=" << missed << '/' << intervals.size();
    }
};

struct Timestamp {
    double ms;
    uint64_t mask;
};

bool measure(vera::Renderer &v, const Options &o, VeraFrame f, ofstream &csv, unsigned run, Timestamp clock) {
    if (o.verify) {
        verify(v, o.config, f);
        return true;
    }
    const bool world = f.work == VERA_WORLD;
    const bool sparse = o.config.flags & VERA_SPARSE_RT;
    const unsigned hz = sparse ? 60u : targetFPS(f.work, f.effects);
    // Replay the same camera positions for every mask in --all-effects.
    const double step = (o.manual && !o.moving) ? 0. : o.step ? o.step : 1. / targetFPS(f.work, o.mask);
    const double budget = o.sparseBudget ? o.sparseBudget : 1000. / hz;
    f.seconds = float(o.time);
    if (o.manual) {
        f.manual_camera = 1;
        copy(o.eye.begin(), o.eye.end(), f.eye);
        copy(o.target.begin(), o.target.end(), f.target);
    }
    if (world && !o.fixed)
        f.budget_ms = float(budget);
    vector<VeraMetrics> samples(o.video.empty() ? o.frames : 0);
    if (o.teleport && !vera_stream_control(v.get(), true, true))
        throw runtime_error(vera_error());
    f.allow_calibration = o.calibrate;
    uint64_t last = 0;
    for (unsigned i = 0; i < o.warmup; i++) {
        f.camera_cut = (i == 0);
        last = v.render(f).value;
    }
    f.allow_calibration = 0;
    // Measure completion-to-completion, including GPU idle time between submissions.
    // Keep the last warmup timestamp as the starting point of the first interval.
    uint64_t prev = last ? v.wait(last).gpu_end_ticks : 0;
    auto advance = [&](unsigned i) {
        f.seconds = float(o.time + step * i + (o.teleport ? 10. : 0.));
        if (o.moving) {
            const float t = float(i) / float(o.frames - 1);
            for (int axis = 0; axis < 3; ++axis) {
                f.eye[axis] = o.eye[axis] + t * o.dolly[axis];
                f.target[axis] = o.target[axis] + t * o.dolly[axis];
            }
            if (o.yawPeriod) {
                const double phase = 2 * numbers::pi * (i % o.yawPeriod) / o.yawPeriod;
                const float angle = float(o.yawDegrees * numbers::pi / 180 * sin(phase));
                const float dx = o.target[0] - o.eye[0], dz = o.target[2] - o.eye[2];
                f.target[0] = f.eye[0] + cos(angle) * dx + sin(angle) * dz;
                f.target[2] = f.eye[2] - sin(angle) * dx + cos(angle) * dz;
            }
        }
        f.camera_cut = (i == 0 && (o.teleport || !last));
    };
    if (!o.video.empty()) {
        ofstream out(o.video, ios::binary);
        out.exceptions(ios::failbit | ios::badbit);
        vector<uint32_t> pixels(size_t(o.config.width) * o.config.height);
        for (unsigned i = 0; i < o.frames; ++i) {
            advance(i);
            // Render every step so temporal history follows the timed replay.
            f.capture = i % o.videoStride == 0;
            auto ticket = v.render(f).value;
            if (!f.capture)
                continue;
            auto m = v.wait(ticket);
            if (m.upload_failures || ((o.config.flags & VERA_RESIDENT) && m.missing_pages))
                throw runtime_error("incomplete scene during video capture");
            if (o.fixed)
                for (unsigned effect = 0; effect < 4; ++effect) {
                    const float rate = m.rates[effect];
                    const bool valid = sparse ? rate > 0 && rate < 1 : rate == f.maximum[effect];
                    if ((f.effects & (1u << effect)) && !valid)
                        throw runtime_error("unexpected RT rate during video capture");
                }
            if (!vera_read(v.get(), ticket, pixels.data(), nullptr, pixels.size()))
                throw runtime_error(vera_error());
            out.write(reinterpret_cast<const char *>(pixels.data()), streamsize(pixels.size() * 4));
        }
        out.close();
        cout << "untimed RGBA8 frames=" << 1 + (o.frames - 1) / o.videoStride << '\n';
        return true;
    }
    array<uint64_t, VERA_IN_FLIGHT> tickets{};
    const auto start = Clock::now();
    for (unsigned i = 0; i < o.frames; i++) {
        auto &ticket = tickets[i % VERA_IN_FLIGHT];
        if (i >= VERA_IN_FLIGHT)
            samples[i - VERA_IN_FLIGHT] = v.wait(ticket);
        if (o.teleport && i == o.frames / 2 && !vera_stream_control(v.get(), false, false))
            throw runtime_error(vera_error());
        advance(i);
        ticket = v.render(f).value;
    }
    for (unsigned i = o.frames > VERA_IN_FLIGHT ? o.frames - VERA_IN_FLIGHT : 0; i < o.frames; i++)
        samples[i] = v.wait(tickets[i % VERA_IN_FLIGHT]);
    const double elapsed = chrono::duration<double>(Clock::now() - start).count();
    const double fps = o.frames / elapsed;
    Distribution full;
    array<Distribution, environments> segments;
    for (unsigned i = 0; i < samples.size(); i++) {
        auto &m = samples[i];
        double interval = (last || i) ? ((m.gpu_end_ticks - prev) & clock.mask) * clock.ms : m.gpu_ms;
        prev = m.gpu_end_ticks;
        full.add(m, interval, budget);
        if (world) {
            if (m.environment >= environments)
                throw runtime_error("invalid environment index");
            segments[m.environment].add(m, interval, budget);
            if (o.gate && f.effects)
                for (unsigned effect = 0; effect < 4; effect++)
                    if (!(m.rates[effect] >= f.minimum[effect] && m.rates[effect] <= f.maximum[effect]))
                        throw runtime_error("RT effect missing or outside its configured limits");
        }
        if (csv.is_open())
            csv << works[f.work] << ',' << paths[f.path] << ',' << f.effects << ',' << run << ',' << i << ','
                << interval << ',' << m.gpu_ms << ',' << m.cpu_ms << ',' << m.reconstruction_ms << ','
                << m.environment << ',' << m.revision << ',' << m.bytes_read << ',' << m.ram_bytes << ','
                << m.vram_bytes << ',' << m.ray_bytes << ',' << m.missing_pages << ',' << m.rates[0] << ','
                << m.rates[1] << ',' << m.rates[2] << ',' << m.rates[3] << ',' << budget << ','
                << (interval > budget) << ',' << m.selected_path << ',' << m.calibration_samples << ','
                << m.upload_failures << ',' << m.setup_ms << ',' << m.ray_build_ms << ',' << m.visibility_ms
                << ',' << m.lighting_ms << ',' << m.glass_ms << ',' << m.delivery_ms << '\n';
    }
    if (csv.is_open() && !csv.flush())
        throw runtime_error("CSV write failed");
    bool pass = world ? full.withinBudget() : fps >= hz;
    auto prefix = [&]() {
        cout << works[f.work] << ' ' << paths[f.path] << " mask=" << f.effects << " run=" << run;
    };
    if (world && !o.manual) {
        for (unsigned i = 0; i < environments; i++) {
            auto &segment = segments[i];
            if (o.gate && segment.intervals.size() != segmentSeconds * hz)
                throw runtime_error("incomplete ten-second environment");
            if (segment.intervals.empty())
                continue;
            prefix();
            cout << " environment=" << i;
            segment.print(true);
            pass &= segment.withinBudget();
            if (o.gate)
                cout << (segment.withinBudget() ? " PASS" : " FAIL");
            cout << '\n';
        }
    }
    prefix();
    cout << " fps=" << fixed << setprecision(1) << fps;
    full.print(world);
    const auto &final = samples.back();
    if (o.calibrate || f.path == VERA_AUTO)
        cout << " selected_path="
             << (final.selected_path < size(paths) ? paths[final.selected_path] : "unknown")
             << " calibration_samples=" << final.calibration_samples;
    if (o.calibrate || world)
        cout << " upload_failures=" << final.upload_failures;
    if (o.gate)
        cout << (pass ? " PASS" : " FAIL");
    cout << endl;
    if (!o.image.empty())
        save(v, o.config, f, o.image);
    return pass;
}
} // namespace
int main(int argc, char **argv) try {
    auto o = parse(argc, argv);
    vera::Renderer v(o.config);
    auto lights = o.lights.empty() ? vector<VeraPointLight>{} : readPointLights(o.lights.c_str());
    if (!lights.empty())
        v.setPointLights(lights);
    auto backend = v.backend();
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(backend.physical, &props);
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(backend.physical, &count, nullptr);
    vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(backend.physical, &count, families.data());
    auto bits = families.at(backend.family).timestampValidBits;
    if (!bits || bits > 64)
        throw runtime_error("queue lacks valid timestamp support");
    Timestamp clock{props.limits.timestampPeriod * 1e-6, UINT64_MAX >> (64 - bits)};
    cout << props.deviceName << " driver=" << props.driverVersion << " " << o.config.width << "x"
         << o.config.height << " frames=" << o.frames << " warmup=" << o.warmup;
    if (o.yawPeriod)
        cout << " yaw_degrees=" << o.yawDegrees << " yaw_period=" << o.yawPeriod;
    if (o.config.scene)
        cout << " pipeline="
             << ((o.config.flags & VERA_DEFERRED)  ? "deferred"
                 : (o.config.flags & VERA_PREPASS) ? "prepass"
                                                   : "forward")
             << " scale=" << o.config.scale_percent << " temporal=" << o.config.temporal
             << " jitter=" << o.config.jitter << " denoise=" << bool(o.config.flags & VERA_DENOISE_RT);
    if (o.config.flags & VERA_ENABLE_RT)
        cout << " rt_override="
             << ((o.config.flags & VERA_SPARSE_RT)        ? "sparse"
                 : (o.config.flags & VERA_REFERENCE_RT)   ? "reference"
                 : (o.config.flags & VERA_INDEPENDENT_AO) ? "independent-ao"
                 : (o.config.flags & VERA_RESTIR_GI)      ? "restir-gi"
                 : (o.config.flags & VERA_RESTIR_FAST)    ? "restir-fast"
                                                          : "none");
    if (o.config.flags & VERA_SPARSE_RT) {
        cout << " sparse_rt=1 sparse_grid=" << vera::sparseGrid(o.config);
        if (o.sparseBudget)
            cout << " sparse_budget_ms=" << o.sparseBudget;
    } else if (o.config.scene && (o.config.flags & VERA_ENABLE_RT)) {
        constexpr const char *labels[] = {"none", "fragment", "shared", "independent", "restir", "fast"};
        cout << " full_rate_gi=" << labels[v.fullRateGI()];
    }
    if (!lights.empty())
        cout << " lights=" << lights.size() << " restir_di=" << bool(o.config.flags & VERA_RESTIR_DI)
             << " di_reference=" << bool(o.config.flags & VERA_DI_REFERENCE) << " ser=" << serModes[o.ser];
    cout << endl;
    ofstream csv;
    if (!o.csv.empty()) {
        csv.open(o.csv);
        if (!csv)
            throw runtime_error("cannot write CSV");
        csv << "work,path,mask,run,frame,interval_ms,gpu_ms,cpu_ms,reconstruction_ms,environment,revision,"
               "bytes_read,ram,vram,as_bytes,missing,shadow,reflection,ao,gi,budget_ms,miss,"
               "selected_path,calibration_samples,upload_failures,setup_ms,ray_build_ms,visibility_ms,"
               "lighting_ms,glass_ms,delivery_ms\n"
            << setprecision(12);
    }
    bool good = true;
    for (unsigned run = 1; run <= o.repeats; run++)
        for (int w = 0; w < 3; w++)
            if (w == o.work || (o.work < 0 && w < 2))
                for (int j = 0; j < 7; j++) {
                    int p = o.repeats > 1 && run % 2 == 0 ? 6 - j : j;
                    if (o.path >= 0 && p != o.path)
                        continue;
                    if (o.path < 0 &&
                        (p == VERA_AUTO || ((p == VERA_INDIVIDUAL || p == VERA_INDIRECT) && !w)))
                        continue;
                    for (unsigned m = 0; m < 16; m++)
                        if (o.allEffects || m == o.mask) {
                            auto f = vera_default_frame();
                            f.work = w;
                            f.path = p;
                            f.effects = m;
                            good &= measure(v, o, f, csv, run, clock);
                        }
                }
    if (vera_validation_errors(v.get()))
        throw runtime_error("Vulkan validation error");
    return (o.gate && !good) ? 2 : 0;
} catch (const exception &e) {
    cerr << "vera-bench: " << e.what() << '\n';
    return 1;
}
