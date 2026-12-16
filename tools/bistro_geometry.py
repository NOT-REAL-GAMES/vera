"""Extract static Amazon Bistro geometry using the optional ufbx v0.20.0 dependency.

From the repository root on Linux (with NumPy available):
    mkdir -p .deps/ufbx
    for ext in c h; do
        curl -fSL "https://raw.githubusercontent.com/ufbx/ufbx/v0.20.0/ufbx.$ext" -o ".deps/ufbx/ufbx.$ext"
    done
    python tools/bistro_geometry.py .deps/bistro/Bistro_v5_2/BistroExterior.fbx build/bistro/exterior.npz
"""
import argparse
from io import BytesIO
import os
from pathlib import Path
import struct
import subprocess
import tempfile

import numpy as np


def extract(helper, source, output):
    data = BytesIO(subprocess.check_output([helper, source]))

    def count():
        return struct.unpack('=I', data.read(4))[0]

    metadata = {key: [] for key in ('names', 'base_paths', 'normal_paths', 'spec_paths', 'emissive_paths')}
    for _ in range(count()):
        for key, values in metadata.items():
            value = data.read(count()).decode('utf8')
            values.append(value if key == 'names' else value.replace('\\', '/'))

    nv, nt = count(), count()
    layout = np.dtype([('pos', '=f4', 3), ('norm', '=f4', 3), ('uv', '=f4', 2), ('vert_mat', '=u4')])
    vertices = np.frombuffer(data.read(nv * layout.itemsize), dtype=layout, count=nv)
    tri = np.frombuffer(data.read(nt * 12), dtype='=u4', count=3 * nt).reshape(-1, 3)
    if data.read(1) or tri.max() >= nv or vertices['vert_mat'].max() >= len(metadata['names']):
        raise ValueError('Invalid mesh data')
    for name in ('pos', 'norm', 'uv'):
        if not np.isfinite(vertices[name]).all():
            raise ValueError('Non-finite ' + name)
    mat = vertices['vert_mat'][tri[:, 0]]
    if any(not np.array_equal(mat, vertices['vert_mat'][tri[:, i]]) for i in (1, 2)):
        raise ValueError('Inconsistent triangle materials')
    output.parent.mkdir(parents=True, exist_ok=True)
    np.savez(output, tri=tri, mat=mat, **metadata, **{key: vertices[key] for key in layout.names})
    print(f'{nv:,} vertices, {nt:,} triangles, {len(metadata["names"])} materials')
    print('Bounds in meters', vertices['pos'].min(axis=0), vertices['pos'].max(axis=0))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('output', type=Path)
    parser.add_argument('--ufbx', type=Path, default=Path('.deps/ufbx'))
    parser.add_argument('--helper', type=Path, help='Reuse a previously built bistro_geometry executable')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        helper = args.helper
        if not helper:
            obj = Path(temp) / 'ufbx.o'
            helper = Path(temp) / 'bistro_geometry'
            subprocess.run([os.environ.get('CC', 'cc'), '-O1', '-c', args.ufbx / 'ufbx.c', '-o', obj], check=True)
            subprocess.run([os.environ.get('CXX', 'c++'), '-O2', '-std=c++23', '-I', args.ufbx,
                            Path(__file__).with_suffix('.cpp'), obj, '-o', helper], check=True)
        extract(helper, args.source, args.output)


if __name__ == '__main__':
    main()
