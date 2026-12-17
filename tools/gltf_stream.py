"""Build a Vera v3 scene from a glTF 2.0 or GLB file. Run outside the viewer.

Meshes become prototype pages and every node that uses one becomes an
instance record, including EXT_mesh_gpu_instancing placements. The lowest
MSFT_lod level is the stand-in shown at a distance, and MSFT_screencoverage
sets where the full mesh replaces it.
"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import sys
import warnings

import numpy as np
from PIL import Image

from asset_import import Gltf, check, transform as node_matrix
from asset_pack import SLOTS
# The page writer, simplifier and impostor baker are the USD importer's.
import usd_stream as stream
from usd_stream import INSTANCE, VERTEX
from usd_surface import _pack

TOOLS = Path(__file__).resolve().parent
# MSFT_screencoverage is a fraction of the view. The cache stores a geometric
# error in metres that the renderer projects to pixels, so the fraction is
# converted at this viewport height. Taller views switch a little earlier.
REFERENCE_HEIGHT = 1080
# The renderer shows detail once a cell's error projects to this many pixels.
DETAIL_PIXELS = 2.0
# Triangles of stand-in geometry kept resident for the whole scene.
COARSE_BUDGET = 2000000
# Upper bound on the cells one prototype is split into for screen coverage.
MAX_CELLS = 65536
TEXTURE_LIMIT = 1024
PAGE_TRIANGLES = 160000
BASE_COLOR = slice(SLOTS['base_color'][0], SLOTS['base_color'][0]+3)
OPACITY, CUTOFF = SLOTS['geometry_opacity'][0], SLOTS['alpha_cutoff'][0]


def to_linear(a):
    return np.where(a <= .04045, a/12.92, ((a+.055)/1.055)**2.4)


def to_srgb(a):
    a = np.clip(a, 0, 1)
    return np.where(a <= .0031308, 12.92*a, 1.055*a**(1/2.4)-.055)


def coverage_error(radius, coverage):
    """Geometric error at which an object of this radius reaches a screen coverage.

    Coverage is read as the share of the view height spanned by the bounding
    sphere, the same measure as a Unity LOD group. A sphere of radius r at
    distance d spans 2*r*pixels/d pixels, where pixels is the view height over
    2*tan(fov/2), and the renderer asks for detail at pixels*error/d >= 2.
    """
    return 2*DETAIL_PIXELS*radius/(coverage*REFERENCE_HEIGHT)


class Scene:
    def __init__(self, path, writer, seconds=0):
        self.gltf = Gltf(path)
        self.writer = writer
        self.gltf.pose(seconds)
        self.atlases = {}
        self.prototypes = {}
        self.cameras = []

    def texture(self, appearance, uv):
        """The base texture as a page texture when the UVs stay inside it, else None."""
        image = appearance.image
        if image is None or uv.min() < 0 or uv.max() > 1:
            return None
        key = id(appearance)
        if key not in self.atlases:
            if max(image.size) > TEXTURE_LIMIT:
                image = image.copy()
                image.thumbnail((TEXTURE_LIMIT, TEXTURE_LIMIT), Image.Resampling.LANCZOS)
            pixels = np.asarray(image, np.uint8).copy()
            factor = np.asarray(appearance.values[BASE_COLOR])
            if not np.allclose(factor, 1):
                # The stage shader shows texels as they are, so the factor is baked in.
                pixels[..., :3] = np.rint(to_srgb(to_linear(pixels[..., :3]/255)*factor)*255)
            cutoff = appearance.values[CUTOFF]
            cutout = cutoff > 0 and bool((pixels[..., 3] < 255).any())
            if cutout:
                # The cutout pass tests filtered alpha against one fixed threshold.
                alpha = pixels[..., 3]/255*appearance.values[OPACITY]
                pixels[..., 3] = np.where(alpha >= cutoff, 255, 0)
            self.atlases[key] = (*self.writer.atlas(pixels), cutout)
        return self.atlases[key]

    def vertices(self, node, matrix, material_level=0, textured=True):
        """One VERTEX page per primitive of a node's mesh: (vertices, triangles, texture)."""
        doc = self.gltf.doc
        check('mesh' in node, 'MSFT_lod level without a mesh')
        linear = matrix[:3, :3]
        for prim in doc['meshes'][node['mesh']]['primitives']:
            points, ids, appearance, normals, uv = self.gltf.primitive(prim, material_level)
            p = np.asarray(points, np.float64)
            idx = np.array(ids, np.int64).reshape(-1, 3)
            check(len(p) and len(idx) and idx.min() >= 0 and idx.max() < len(p), 'Invalid primitive indices')
            check(np.isfinite(p).all(), 'Non-finite mesh data')
            p = p @ linear.T + matrix[:3, 3]
            if np.linalg.det(linear) < 0:
                idx[:, [1, 2]] = idx[:, [2, 1]]
            if normals is None:
                n = np.zeros_like(p)
                a, b, c = p[idx.T]
                face = np.cross(b-a, c-a)
                for corner in idx.T:
                    np.add.at(n, corner, face)
            else:
                check(np.shape(normals) == p.shape, 'Wrong normal count')
                n = np.asarray(normals, np.float64) @ np.linalg.pinv(linear)
            n /= np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-20)
            rgb = np.broadcast_to(np.asarray(appearance.values[BASE_COLOR], float), p.shape)
            flags = np.zeros(len(p), np.uint32)
            atlas = None
            if appearance.image is not None:
                uv = np.asarray(uv, np.float64)
                check(uv.shape == (len(p), 2), 'Wrong UV count')
                t = appearance.uv_transform
                if t:
                    a = t.get('rotation', 0)
                    uv = (uv*t.get('scale', [1, 1])) @ np.array([[math.cos(a), math.sin(a)], [-math.sin(a), math.cos(a)]])
                    uv = uv + t.get('offset', [0, 0])
                check(np.isfinite(uv).all(), 'Non-finite UV data')
                # Vertex colours stand in wherever the texture cannot follow:
                # tiling UVs, stand-in meshes and pages loaded without texels.
                image = appearance.image
                texels = np.asarray(image, np.uint8)
                wrapped = uv-np.floor(uv)
                x = np.minimum((wrapped[:, 0]*image.width).astype(int), image.width-1)
                y = np.minimum((wrapped[:, 1]*image.height).astype(int), image.height-1)
                rgb = rgb*to_linear(texels[y, x, :3]/255)
                atlas = self.texture(appearance, uv) if textured else None
                if atlas:
                    # Zero means untextured to the shader, so keep clear of it.
                    flags = _pack(np.maximum(uv[:, 0], 1/32767), np.maximum(uv[:, 1], 1/65535))
            if appearance.values[OPACITY] < 1 and appearance.values[CUTOFF] < 0:
                warnings.warn(f'{self.gltf.path}: blended materials are drawn opaque in a streamed scene')
            v = np.zeros(len(p), VERTEX)
            v['p'], v['n'], v['color'], v['flags'] = p, n, stream.color32(rgb), flags
            if len(idx) > PAGE_TRIANGLES:
                # Sort triangles spatially before slicing large surfaces.
                order = np.argsort(stream.morton(v['p'][idx[:, 0]]), kind='stable')
                for i in range(0, len(idx), PAGE_TRIANGLES):
                    yield *stream.compact(v, idx[order[i:i+PAGE_TRIANGLES]]), atlas
            else:
                yield v, idx.astype(np.uint32), atlas

    def camera(self, node, world):
        cam = self.gltf.doc['cameras'][node['camera']]
        if cam.get('type') != 'perspective':
            return
        lens = cam['perspective']
        near = float(lens['znear'])
        far = float(lens.get('zfar', near*100000))
        fov = math.degrees(float(lens['yfov']))
        eye, forward, up = world[:3, 3], -world[:3, 2], world[:3, 1]
        forward, up = forward/np.linalg.norm(forward), up/np.linalg.norm(up)
        if not (0 < fov < 180 and 0 < near < far and np.isfinite([*eye, *forward, *up]).all()):
            warnings.warn(f'{self.gltf.path}: skipping camera with an invalid lens or pose')
            return
        # Names are single tokens in the manifest and at most 31 bytes in VeraCamera.
        name = ''.join(c if c.isascii() and (c.isalnum() or c in '_-.') else '_'
                       for c in str(cam.get('name') or node.get('name') or 'camera'))[:24] or 'camera'
        taken = {c[0] for c in self.cameras}
        unique, k = name, 1
        while unique in taken:
            k += 1
            unique = f'{name}_{k}'
        self.cameras.append((unique, *eye, *(eye+forward), *up, fov, near, far))

    def collect(self):
        """Group every placement of a mesh, with its lower levels, under one prototype."""
        gltf = self.gltf
        nodes = gltf.doc.get('nodes', [])
        stand_ins = gltf.lod_nodes()

        def visit(i, parent, ancestors):
            check(i not in ancestors and len(ancestors) < 256, 'glTF scene cycle or excessive nesting')
            n = nodes[i]
            local = node_matrix(n)
            world = parent @ local
            check('skin' not in n, 'Skinning is not supported by a streamed scene')
            for j in n.get('children', []):
                if j not in stand_ins:
                    visit(j, world, ancestors | {i})
            if 'camera' in n:
                self.camera(n, world)
            if 'mesh' not in n:
                return
            lower = gltf.lods(n, len(nodes), 'node')
            # Lower levels are siblings of the node. Express them in its space so
            # that one set of placements serves every level.
            inverse = np.linalg.pinv(local)
            relative = [inverse @ node_matrix(nodes[j]) for j in lower]
            switch = None
            hints = gltf.coverage(n)
            if lower and len(hints) >= len(lower) and hints[len(lower)-1] > 0:
                # The value below which the last level is meant to be shown.
                switch = hints[len(lower)-1]
            key = (n['mesh'], tuple((nodes[j].get('mesh'), m.round(9).tobytes()) for j, m in zip(lower, relative)), switch)
            entry = self.prototypes.setdefault(key, dict(node=n, low=nodes[lower[-1]] if lower else None,
                                                         relative=relative[-1] if lower else None,
                                                         coverage=switch, transforms=[]))
            placed = gltf.instances(n)
            entry['transforms'].append(world[None] if placed is None else world @ placed)

        for i in gltf.roots():
            if i not in stand_ins:
                visit(i, np.eye(4), set())
        check(self.prototypes, f'{gltf.path}: no renderable surfaces')

    def place(self, entry, budget):
        """Write a prototype's pages once, then spatial cells of instance records.

        This follows direct() in usd_stream.py. The stand-in is the authored
        lowest level where one exists and fits the budget for every instance.
        """
        writer = self.writer
        transforms = np.concatenate(entry['transforms']).astype(np.float32)
        transforms = transforms[np.argsort(stream.morton(transforms[:, :3, 3]), kind='stable')]
        count = len(transforms)
        pages, parts = [], []
        for v, idx, atlas in self.vertices(entry['node'], np.eye(4)):
            mesh_id = writer.mesh(v, idx)
            if atlas:
                offset, w, h, cutout = atlas
                writer.records.append(f"{'impostor' if cutout else 'texture'} {mesh_id} {offset} {w} {h}")
            pages.append(mesh_id)
            parts.append((v, idx))
        tris = sum(len(idx) for _, idx in parts)
        detail = np.concatenate([v['p'] for v, _ in parts])
        lo, hi = detail.min(axis=0), detail.max(axis=0)
        pivot, extent = (lo+hi)*.5, float(np.linalg.norm(hi-lo))*.5
        target = max(4, budget//count)
        if entry['low'] is not None:
            v, idx = stream.join([(v, idx) for v, idx, _ in
                                  self.vertices(entry['low'], entry['relative'], textured=False)])
        else:
            # No authored level: reduce the mesh, shaded with its lowest material level.
            levels = self.gltf.material_levels(self.gltf.doc['meshes'][entry['node']['mesh']])
            source = parts if levels == 1 else [(v, idx) for v, idx, _ in
                                                self.vertices(entry['node'], np.eye(4), levels-1, False)]
            v, idx = stream.join(source)
            v = v.copy()
            v['flags'] = 0
            v, idx = stream.simplify(v, idx, min(5000, max(64, target)))
        card = atlas = None
        if len(idx) > target:
            # Too many copies to keep even the lowest level for each one. Fall
            # back to the island's crossed cards, or to a further reduction.
            card = stream.cards(v, idx) if count >= 8 else None
            if card:
                v, idx, pixels = card
                atlas = writer.atlas(pixels)
            else:
                v, idx = stream.simplify(v, idx, target)
        centers = transforms[:, :3, :3] @ pivot + transforms[:, :3, 3]
        radius = extent * np.linalg.norm(transforms[:, :3, :3], axis=1).max(axis=1)

        def sphere(a, b):
            lo = (centers[a:b]-radius[a:b, None]).min(axis=0)
            hi = (centers[a:b]+radius[a:b, None]).max(axis=0)
            center = (lo+hi)*.5
            return center, float((np.linalg.norm(centers[a:b]-center, axis=1) + radius[a:b]).max())

        def error(a, b):
            if entry['coverage']:
                return coverage_error(float(radius[a:b].max()), entry['coverage'])
            return float(radius[a:b].max())/max(1., len(idx)**.5)

        chunk_size = max(1, min(4096, COARSE_BUDGET//tris))
        spans = [(i, min(count, i+chunk_size)) for i in range(0, count, chunk_size)]
        if entry['coverage']:
            # A cell switches as a whole, measured from its edge. Halve the
            # spatially ordered runs until a cell is small beside the distance
            # at which the author asked for the switch.
            pixels = REFERENCE_HEIGHT/(2*math.tan(math.radians(30)))
            least = -(-count//MAX_CELLS)
            pending, spans = spans[::-1], []
            while pending:
                a, b = pending.pop()
                reach = pixels*error(a, b)/DETAIL_PIXELS
                if b-a > least and sphere(a, b)[1] > max(reach*.5, float(radius[a:b].max())*1.5):
                    mid = (a+b)//2
                    pending += [(mid, b), (a, mid)]
                else:
                    spans.append((a, b))
        for a, b in spans:
            m = transforms[a:b]
            inst = np.empty((len(m), len(pages)), INSTANCE)
            inst['id'], inst['m'] = pages, m[:, None, :3]
            center, r = sphere(a, b)
            # A regular sample over the spatially ordered group, as many as its
            # share of the budget allows.
            samples = max(1, budget*len(m)//count//len(idx))
            selected = np.linspace(0, len(m)-1, min(len(m), samples), dtype=int)
            shown = v
            if card and len(selected) < len(m):
                # Enlarge the survivors so the group keeps its coverage and silhouette.
                shown = v.copy()
                grow = min(3., (len(m)/len(selected))**.5)
                shown['p'] = pivot + (v['p']-pivot)*grow
            coarse = stream.join([(stream.transform(shown, m[k]), idx) for k in selected])
            writer.cell(center, r, max(.0001, error(a, b)), writer.mesh(*coarse, impostor=atlas), inst.ravel())
        writer.counts['placements'] += count

    def build(self):
        self.collect()
        entries = list(self.prototypes.values())
        doc = self.gltf.doc

        def weight(e):
            prims = doc['meshes'][e['node']['mesh']]['primitives']
            return sum(len(t) for t in e['transforms'])*sum(
                doc['accessors'][p['indices'] if 'indices' in p else p['attributes']['POSITION']]['count']
                for p in prims)
        weights = [weight(e) for e in entries]
        total = max(1, sum(weights))
        for entry, w in zip(entries, weights):
            self.place(entry, max(20000, COARSE_BUDGET*w//total))
        writer = self.writer
        cells = np.array([line.split()[1:5] for line in writer.records if line.startswith('cell ')], float)
        lo, hi = (cells[:, :3]-cells[:, 3:]).min(axis=0), (cells[:, :3]+cells[:, 3:]).max(axis=0)
        center, r = (lo+hi)*.5, max(1e-4, float(np.linalg.norm(hi-lo))*.5)
        if not self.cameras:
            self.cameras.append(('defaultCam', center[0], center[1], center[2]+r*3, *center, 0, 1, 0, 50,
                                 max(.00001, r/1000), max(1, r*1000)))
        writer.metadata = ['camera '+' '.join(f'{x:.9g}' if isinstance(x, (float, np.floating)) else str(x)
                                              for x in camera) for camera in self.cameras]


def stamp(path):
    s = Path(path).stat()
    return [s.st_size, s.st_mtime_ns]


def fingerprint(source, seconds):
    files = [source, *TOOLS.glob('*.py'), *stream.SOURCES]
    return dict(source=str(source), seconds=seconds, files={str(p): stamp(p) for p in files})


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('source', type=Path)
    parser.add_argument('dest', type=Path)
    parser.add_argument('--seconds', type=float, default=0, help='pose time for animation')
    parser.add_argument('--preview', action='store_true', help='accepted for vera-stream. A glTF import is one step')
    parser.add_argument('--ready', type=Path)
    args = parser.parse_args()
    if not args.source.is_file() or args.dest.suffix != '.vera' or not math.isfinite(args.seconds):
        parser.error('expected a local glTF file, a .vera output path and a finite time')
    args.dest.parent.mkdir(exist_ok=True, parents=True)
    source = args.source.resolve()
    lock = Path(str(args.dest)+'.lock').open('a+b')
    if os.name != 'nt':
        import fcntl
        fcntl.flock(lock, fcntl.LOCK_EX)
    else:
        import msvcrt
        msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)
    state = Path(str(args.dest)+'.state')
    shards = [Path(str(args.dest)+suffix) for suffix in ('.geo', '.inst', '.tex')]
    current = fingerprint(source, args.seconds)
    try:
        saved = json.loads(state.read_text())
        fresh = (saved.pop('sha') == hashlib.sha256(args.dest.read_bytes()).hexdigest() and
                 saved.pop('sizes') == [stamp(p) for p in shards] and saved == current)
    except (OSError, ValueError, KeyError):
        fresh = False
    if fresh:
        if args.ready:
            stream.atomic(args.ready, 'ready\n')
        return
    # The shards are opened for append, so a stale or partial import must go first.
    for p in [args.dest, state, Path(str(args.dest)+'.sky'), *shards]:
        p.unlink(missing_ok=True)
    stream.lib = stream.native()
    writer = stream.Writer(args.dest, args.ready, {})
    writer.counts = {'placements': 0}
    writer.groups, writer.total = [str(source)], 1
    try:
        Scene(source, writer, args.seconds).build()
    except (ValueError, KeyError, IndexError, TypeError) as exc:
        sys.exit(f'{args.source}: {exc}')
    writer.publish(True)
    for f in (writer.geometry, writer.instances, writer.texture):
        f.close()
    current.update(sha=hashlib.sha256(args.dest.read_bytes()).hexdigest(), sizes=[stamp(p) for p in shards])
    stream.atomic(state, json.dumps(current, sort_keys=True))
    print(f'{args.dest}: {len(writer.records)} records, {writer.counts["placements"]} placements', file=sys.stderr)


if __name__ == '__main__':
    main()
