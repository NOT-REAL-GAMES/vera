# Bistro hedge opposite the café

The left view shows the original pack. The right view uses corrected normals. Both use the same full-rate night renderer and native temporal filter from before the KRU upgrade.

![Original and corrected hedge at two metres](comparison.png)

[Original 1920 × 1080](before.png) · [Corrected 1920 × 1080](after.png)

Raising the eye by half a metre while keeping the target fixed moved the dark edge in the original. The corrected hedge has no visible horizontal boundary at either height.

![Original and corrected hedge at two and a half metres](raised-comparison.png)

[Raised original](raised-before.png) · [Raised corrected](raised-after.png)

## Cause and verification

Some copies of `Foliage_Bux_Hedges46.DoubleSided` had a constant upward normal on almost every leaf. Vera orients two-sided normals toward the viewer. The entire upper section therefore flipped downward as soon as the camera was below it. The [Bistro packer](../../../tools/bistro_pack.py) now computes area-weighted normals across the welded vertices on those cards. The runtime shader and lights stay unchanged.

A byte comparison with the [original pack](../../bistro/pack-sha256.txt) showed changes only in the normals of 27,324 vertices of that material at each of three detail levels. The corrected pack has SHA-256 `5288c3a9df8caaaaffd7278dcd15391c9cbee09498b1b3a0d5079eaa4afa16c3`.

At the first pose, average display luma across columns 400 through 1499 changed by 14.05 levels between rows 515–519 and 525–529 in the original, and by 0.21 in the corrected render. Coordinates are zero-based. Luma uses RGB8 with weights 0.2126, 0.7152 and 0.0722.

## Reproduce

From the project root, set the eye Y coordinate to 2 or 2.5.

```sh
build/vera-bench --scene build/bistro/exterior.vera --lights build/bistro/night.lights \
  --restir-di --restir-fast --resident --daylight --deferred --compact --rt 15 --fixed \
  --eye -5.25 2 15.25 --target -6 1.93 19 --width 1920 --height 1080 \
  --scale 100 --temporal 4 --jitter --warmup 32 --frames 32 --image build/hedge.ppm
```

Scene by Amazon Lumberyard, [Bistro v5.2, ORCA](https://developer.nvidia.com/orca/amazon-lumberyard-bistro), [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Vera uses [converted assets](../../../docs/bistro.md) with custom lighting, shading and the hedge correction described above.
