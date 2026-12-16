#!/usr/bin/env bash
# Decode the diagnostic integer channels emitted by ray_counts.py.
set -euo pipefail
cd "$(dirname "$0")/../.."
dir=results/coherence
for view in corner canopy; do
    ppm="build/coherence/counters/$view-rt.ppm"
    # Navy for sky, teal for three queries, pale amber for four queries.
    ffmpeg -v error -nostdin -y -i "$ppm" -vf "format=gbrp,geq=r='if(gt(r(X,Y),63),244,if(gt(r(X,Y),0),30,17))':g='if(gt(r(X,Y),63),182,if(gt(r(X,Y),0),147,28))':b='if(gt(r(X,Y),63),70,if(gt(r(X,Y),0),163,44))':interpolation=nearest,format=rgb24" -frames:v 1 "$dir/$view-queries.png"
    # Only count tests in the four ray queries. Retain a dim native image underneath.
    ffmpeg -v error -nostdin -y -i "$dir/$view-rt.png" -i "$ppm" -filter_complex \
      "[0:v]format=gbrp,lutrgb=r=val*0.4:g=val*0.4:b=val*0.4[dim];[1:v]format=gbrp,geq=r='if(gt(b(X,Y),0),255,if(gt(g(X,Y),0),67,0))':g='if(gt(b(X,Y),0),97,if(gt(g(X,Y),0),232,0))':b='if(gt(b(X,Y),0),126,if(gt(g(X,Y),0),245,0))':interpolation=nearest[heat];[dim][heat]blend=all_mode=lighten,format=rgb24[mix]" \
      -map '[mix]' -frames:v 1 "$dir/$view-alpha.png"
done
ffmpeg -v error -nostdin -y -i "$dir/corner-queries.png" -i "$dir/corner-alpha.png" \
  -filter_complex "[0:v]scale=1290:540:flags=area[a];[1:v]scale=1290:540:flags=area[b];[a][b]vstack[out]" -map '[out]' -frames:v 1 "$dir/corner-diagnostic.png"
