"""Cook the ORCA Bistro FBX extraction into a Vera pack with three texture LODs."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from functools import partial
from pathlib import Path

import numpy as np
from PIL import Image

from asset_pack import Mesh, pack
from bistro_materials import load_material


def repair_hedge_normals(data):
    """Rebuild the card normals on Bistro hedges with constant up vectors."""
    for material in np.flatnonzero(data['names'] == 'Foliage_Bux_Hedges46.DoubleSided'):
        tri = data['tri'][data['mat'] == material]
        # Some copies use the same quantized +Y normal even on vertical
        # leaves. Face-forwarding that normal flips the whole shrub at eye
        # height. Other copies already carry varying authored normals.
        up = np.rint(data['norm'][tri] * 127.5 + 127.5) == [127, 255, 127]
        tri = tri[up.all(axis=(1, 2))]
        if not len(tri):
            continue
        a, b, c = data['pos'][tri].transpose(1, 0, 2)
        area = np.cross(b - a, c - a)
        # Average only across welded vertices, preserving UV and card seams.
        verts, index = np.unique(tri.ravel(), return_inverse=True)
        normals = np.zeros((len(verts), 3), dtype=np.float64)
        np.add.at(normals, index.reshape(tri.shape), area[:, None, :])
        lengths = np.linalg.norm(normals, axis=1)
        valid = lengths > 1e-12
        data['norm'][verts[valid]] = normals[valid] / lengths[valid, None]


def spatial_order(centers):
    """Keep each 128-triangle culling cluster localized on the street."""
    xyz = centers - centers.min(axis=0)
    coords = np.rint(xyz * (1023 / max(1.e-6, xyz.max()))).astype(np.uint32)
    code = np.zeros(len(coords), dtype=np.uint32)
    for axis in range(3):
        v = coords[:, axis]
        for bit in range(10):
            code |= ((v >> bit) & 1) << (3 * bit + axis)
    return np.argsort(code, kind='stable')


def resize_plane(pixels, size, target):
    if size == target:
        return pixels
    # Four independent channels. RGBA resizing would premultiply normals
    # and roughness by metalness and erase them on dielectric surfaces.
    image = Image.frombytes('RGBA', size, pixels)
    return Image.merge('RGBA', [p.resize(target, Image.Resampling.BOX) for p in image.split()]).tobytes()


class Page:
    def __init__(self, data, first, end, texture, threads):
        verts = np.flatnonzero((data['vert_mat'] >= first) & (data['vert_mat'] < end))
        self.vertices = np.empty((len(verts), 9), dtype='<f4')
        self.vertices[:, :3] = data['pos'][verts]
        self.vertices[:, 3:6] = data['norm'][verts]
        self.vertices[:, 6:8] = data['uv'][verts]
        self.vertices.view('<u4')[:, 8] = data['vert_mat'][verts] - first
        remap = np.full(len(data['pos']), 0xffffffff, dtype='<u4')
        remap[verts] = np.arange(len(verts), dtype='<u4')
        tri = data['tri'][(data['mat'] >= first) & (data['mat'] < end)]
        indices = remap[tri]
        if not len(indices) or indices.max() >= len(verts):
            raise ValueError('Invalid vertex/material assignment')
        centers = self.vertices[indices, :3].mean(axis=1)
        self.indices = indices[spatial_order(centers)]
        with ThreadPoolExecutor(threads) as jobs:
            self.materials = list(jobs.map(texture, range(first, end)))

    def make(self, level):
        mesh = Mesh()
        mesh.verts = self.vertices.tobytes()
        mesh.indices = self.indices.tobytes()
        for params, base, detail in self.materials:
            record = params.copy()
            w, h, color = base
            scale = min(1., (32, 256, max(w, h))[level] / max(w, h))
            size = max(1, round(w*scale)), max(1, round(h*scale))
            rgba = resize_plane(color, (w, h), size)
            if detail:
                record[71] = -1.
                rgba += resize_plane(detail, (w, h), size)
            record[68:71] = len(mesh.texels)//4, *size
            mesh.add(record)
            mesh.texels += rgba
            mesh.texels += bytes(-len(mesh.texels) % 1024)
        return mesh


def generate(args):
    with np.load(args.geometry, allow_pickle=False) as arrays:
        data = dict(arrays)
    repair_hedge_normals(data)

    def texture(i):
        return load_material(args.root, str(data['names'][i]), str(data['base_paths'][i]),
                             str(data['normal_paths'][i]), str(data['spec_paths'][i]),
                             max_size=args.max_size, emissive_path=str(data['emissive_paths'][i]))

    def make(first, end, level):
        nonlocal current
        if level == 0:
            print(f'Cooking materials {first}..{end-1}', flush=True)
            current = Page(data, first, end, texture, args.workers)
        mesh = current.make(level)
        if level == 2:
            current = None
        return mesh

    current = None
    pos = data['pos']
    center = (pos.min(axis=0) + pos.max(axis=0)) / 2.
    radius = np.linalg.norm(pos-center, axis=1).max()
    # One set of pages covers the whole exterior. Keep all geometry even
    # on the lowest texture LOD. Masked coverage can vary with texture size.
    count = len(data['names'])
    per_page = 24
    tiles = [(center, radius, partial(make, i, min(count, i+per_page))) for i in range(0, count, per_page)]
    pack(args.output, tiles, raw=True)
    print(f"{len(pos):,} vertices, {len(data['tri']):,} triangles, {count} materials, "
          f"{len(tiles)} pages per LOD, {args.output.stat().st_size:,} bytes")


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('root', type=Path, help='ORCA Bistro_v5_2 directory')
    cli.add_argument('geometry', type=Path, help='NPZ from tools/bistro_geometry.py')
    cli.add_argument('output', type=Path)
    cli.add_argument('--max-size', type=int, default=1024, choices=(256, 512, 1024))
    cli.add_argument('--workers', type=int, default=6)
    generate(cli.parse_args())
