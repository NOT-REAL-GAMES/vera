# meshoptimizer 1.1

Vera bundles an unmodified subset of [meshoptimizer v1.1](https://github.com/zeux/meshoptimizer/tree/dc9d09ed83e1004aef47a1c3c597e0ec64848a37)
by Arseny Kapoulkine, commit `dc9d09ed83e1004aef47a1c3c597e0ec64848a37`.
See [LICENSE.md](LICENSE.md) for the MIT license.

The renderer uses `src/indexgenerator.cpp` to weld positions and
`src/clusterizer.cpp` to build spatial meshlets. Both use the upstream
`src/meshoptimizer.h`. The files keep their upstream paths for direct
comparison with the tag. The allocator used by these functions is inline
in the header.

The optional USD importer also uses `src/simplifier.cpp` for geometry LOD.

The default build works offline. To build against a full checkout and
enable the standalone cluster study and device diagnostics, configure
with `-DVERA_MESHOPT_SOURCE=/path/to/meshoptimizer`. Run the
`cluster-data` CPU test against either configuration.
