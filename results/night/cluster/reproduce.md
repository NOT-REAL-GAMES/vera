# Reproducing the ray geometry tests

Use a dedicated build folder for each trial. The commands assume the repository root, a compatible Vulkan driver, Slang with the NV cluster capability, meshoptimizer 1.1, the Bistro exterior pack and the 427-light rig. [Build and input details](build.md) include the scene hash and instructions for the separate CPU and GPU build measurements. The main performance tool expects the original pack, checks the full-rate compute path and writes raw CSV files plus build hashes and device information.

```bash
export VERA_MESHOPT_SOURCE=/path/to/meshoptimizer
out=build/cluster-replay
profile=shuffle+omm+alpha
reference=shuffle+alpha
hit=shuffle+alpha+hitorder+omm
run_trials() {
    python3 -B tools/night_trials.py "$@" --build --warmup 160 --frames 500
}
run_trials "$reference" clas128f clas128q clas256q clas256f "$profile" --pairs 2 --out "$out/paired"
run_trials "$profile" local128q local64q micro64q micro32q local32q --pairs 1 --out "$out/small"
run_trials "$profile" mixed64q mixed128q mixed32q mixed64f --pairs 1 --out "$out/mixed"
```

The [experiment options](../../../docs/experiments.md#hardware-cluster-experiments) explain the aliases. Each group has its own control. Keep display and GPU workloads stable. In the following commands set `winner` to the mixed configuration with the highest pooled FPS from the four views. Run the confirmation pass and replay the matched images separately.

```bash
winner=mixed64q
run_trials "$profile" "$winner" "$hit" --pairs 2 --out "$out/order"
run_trials "$profile" shuffle+alpha+hitbase+omm shuffle+alpha+hitlayout+omm "$hit" --pairs 1 --out "$out/controls"
python3 -B tools/night_motion.py --reference "$reference" --out "$out/motion" --no-video clas128q clas256q
python3 -B tools/night_motion.py --reference "$profile" --out "$out/mixed/motion" --no-video "$winner"
python3 -B tools/night_motion.py --reference "$profile" --out "$out/order/motion" --no-video "$hit"
python3 -B tools/night_motion.py --reference "$profile" --out "$out/controls/motion" --metrics-only shuffle+alpha+hitbase+omm
```

For the source ID audit, build the diagnostic shader in isolated directories. The audit uses no temporal reconstruction or jitter. It compares a single saved frame per camera after timing a separate one-ray kernel. Black represents a miss, white represents sky, and every other RGB code is the scene primitive ID plus one in little-endian byte order. Never use its FPS as a rendering result.

```bash
build_audit() {
    cmake -S . -B "build/optim/$1" -G Ninja -DCMAKE_BUILD_TYPE=Release -DVERA_VIEWER=OFF \
        -DVERA_MESHOPT_SOURCE="$VERA_MESHOPT_SOURCE" -DVERA_CLUSTER_AUDIT=ON -DVERA_EXPERIMENTS="$2"
    cmake --build "build/optim/$1" --target vera-bench
}
build_audit audit shuffle,alpha
build_audit clasaudit shuffle,alpha,clas
build_audit claslocalaudit shuffle,alpha,clas,claslocal
build_audit clasommaudit shuffle,alpha,clas,claslocal,omm
build_audit clasmixaudit shuffle,alpha,clas,claslocal,clasmix,omm
ray_check() {
    python3 -B tools/cluster_audit.py --warmup 120 --frames 300 "$@"
}
ray_check --out "$out"
ray_check --out "$out/small/direct" --cluster-build claslocalaudit --caps 128 64 32 --grid 1 --views canopy
ray_check --out "$out/small/micro" --cluster-build clasommaudit --caps 64 32 --grid 1 --views canopy
ray_check --out "$out/mixed" --cluster-build clasmixaudit --caps 64 --grid 1 --views canopy street corner
python3 -B tools/cluster_report.py "$out"
```

The report can also be regenerated from the saved measurements with `python3 -B tools/cluster_report.py`. The direct shader variants retain a source-ID table only when instrumented. Ordinary timing builds eliminate the map and its per-hit loads. The mixed and micromap ID audits use conventional KHR without micromaps as their reference. The separate full-frame confirmation and motion comparisons use the production micromap path.
