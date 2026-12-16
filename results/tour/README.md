# Vera camera replay

These are direct Vera captures on the GeForce RTX 4080 using the synthetic 2 GiB benchmark pack at native 3440 × 1440. The offline captures use the same trajectory as the headless benchmark. Readback, file output and video encoding affect timing, so the timing labels in the comparison come from separate runs.

[Watch the mobile version](vera-tour.mp4) or [open the higher-bitrate version](vera-route.mp4). Both show the 50-second route at 30 fps with all four adaptive ray-query effects, the depth prepass, indirect compaction and the native temporal filter. Each video frame is every fourth simulation frame. The encoded sizes are 1376 × 576 and 1720 × 720. Playback speed represents simulation time.

| Simulation time | Workload | Raster | Unfiltered RT | Filtered RT |
| --- | --- | --- | --- | --- |
| 0 s | Room, glass and lighting | [PNG](native/raster-00.0s.png) | [PNG](native/rt-00.0s.png) | [PNG](native/filtered-00.0s.png) |
| 14 s | Street lighting | [PNG](native/raster-14.0s.png) | [PNG](native/rt-14.0s.png) | [PNG](native/filtered-14.0s.png) |
| 22.5 s | Forest cutouts | [PNG](native/raster-22.5s.png) | [PNG](native/rt-22.5s.png) | [PNG](native/filtered-22.5s.png) |
| 37 s | View over the district | [PNG](native/raster-37.0s.png) | [PNG](native/rt-37.0s.png) | [PNG](native/filtered-37.0s.png) |
| 46 s | Fast return | [PNG](native/raster-46.0s.png) | [PNG](native/rt-46.0s.png) | [PNG](native/filtered-46.0s.png) |

The camera follows a continuous route. It reveals the test world's boundaries during the climb and cuts through buildings during the fast return. The close-up tree performance comparison in [the performance report](../README.md) was a separate manual pose on the smaller demo.

The three capture logs sample residency and scheduled ray fractions every half second. All 15 selected frames reported zero missing pages. Streaming and budget adaptation ran independently across the three replays. Lighting noise and the timing of detail changes can differ. Prior p99 frame intervals and miss counts cover each whole ten-second segment in the [unfiltered](../tuned/summary.csv) and [filtered](../native-filter/summary.csv) runs on the small pack. They are separate from the video encoding and capture runs.
