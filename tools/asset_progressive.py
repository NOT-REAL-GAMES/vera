"""Publish whole, independently readable Vera packs for one editor import.

The caller supplies an empty, private attempt directory. Workers may be
cancelled at any time. A pack becomes visible only after its atomic rename.
"""
import argparse
import json
from pathlib import Path
import shutil
import struct
import zlib
from urllib.parse import unquote, urlsplit

import numpy as np
from PIL import Image

from asset_import import Appearance, Gltf, check, import_scene, make_tile
from asset_pack import Mesh, material, pack


def reduce_mesh(mesh, fraction):
    """Cluster vertices independently per material, keeping original UVs.

    A bounded grid gives a useful first shape without compiling a native
    simplifier on first use. Thin meshes that collapse retain their geometry.
    The input tile is private to this operation.
    """
    vertices = np.frombuffer(mesh.verts, '<f4').reshape(-1, 9)
    triangles = np.frombuffer(mesh.indices, '<u4').reshape(-1, 3)
    if len(triangles) <= 64:
        return mesh
    pos = vertices[:, :3]
    check(np.isfinite(pos).all() and triangles.max() < len(vertices), 'Invalid preview geometry')
    # Preserve the shape of thin surfaces by quantizing axes independently.
    grid = min(1023, max(4, int((len(triangles) * fraction / 3) ** .5)))
    span = np.maximum(np.ptp(pos, axis=0), 1e-12)
    cells = np.rint((pos - pos.min(axis=0)) / span * grid).astype(np.uint64)
    mat = vertices.view('<u4')[:, 8].astype(np.uint64)
    keys = (mat << 32) | (cells[:, 0] << 20) | (cells[:, 1] << 10) | cells[:, 2]
    _, first, remap = np.unique(keys, return_index=True, return_inverse=True)
    idx = remap[triangles]
    a, b, c = idx.T
    idx = idx[(a != b) & (b != c) & (c != a)]
    # A missing material usually means an entire small part disappeared.
    if len(idx) < 4 or len(idx) >= len(triangles) or not np.array_equal(
            np.unique(mat[first[idx[:, 0]]]), np.unique(mat[triangles[:, 0]])):
        return mesh
    mesh.verts = vertices[first].tobytes()
    mesh.indices = idx.astype('<u4').tobytes()
    return mesh


class TileStream:
    """Give pack() an exact directory size without materializing every mesh."""
    def __init__(self, count, generate):
        self.count, self.generate = count, generate

    def __len__(self):
        return self.count

    def __iter__(self):
        return self.generate()


def draft_tiles(tiles, preview):
    # The renderer can select any stored level. Every level of a transient
    # pack must show the same complete revision, never the default box proxy.
    def generate():
        for center, radius, make in tiles:
            mesh = reduce_mesh(make(2 if preview else 1), .08 if preview else .5)
            yield center, radius, lambda level, m=mesh: m
    return TileStream(len(tiles), generate)


def final_tiles(tiles):
    # Keep an actual silhouette even before any requests for mid/fine pages
    # finish. Retain the converter's authored LODs, materials and textures.
    def generate():
        for center, radius, make in tiles:
            def level_mesh(level, factory=make):
                if level == 0:
                    return reduce_mesh(factory(0, proxy=False), .08)
                return factory(level)
            yield center, radius, level_mesh
    return TileStream(len(tiles), generate)


def read_at(stream, offset, size):
    check(offset >= 0 and 0 <= size <= 512 << 20, 'Invalid Vera data range')
    stream.seek(offset)
    data = stream.read(size)
    check(len(data) == size, 'Truncated Vera data')
    return data


def block(stream, descriptor):
    offset, disk, size = descriptor
    check(0 < disk <= size <= 512 << 20, 'Invalid Vera block size')
    data = read_at(stream, offset, disk)
    if disk == size:
        return data
    decoder = zlib.decompressobj()
    raw = decoder.decompress(data, size + 1)
    check(decoder.eof and len(raw) == size, 'Invalid compressed Vera block')
    return raw


def packed_mesh(stream, descriptor, level):
    # Older packs can have a literal cube for their first level. Build the
    # draft from real geometry instead, capping textures independently.
    raw = block(stream, descriptor)
    nv, ni, nm, nt = struct.unpack_from('<4I', raw)
    end = 16 + 36 * nv + 4 * ni + 288 * nm
    check(end + nt * 4 == len(raw) and ni % 3 == 0, 'Invalid pack counts')
    mesh = Mesh()
    mesh.verts = raw[16:16 + 36 * nv]
    mesh.indices = raw[16 + 36 * nv:end - 288 * nm]
    for values in struct.iter_unpack('<72f', raw[end - 288 * nm:end]):
        values = list(values)
        offset, w, h = map(int, values[68:71])
        # Dynamic material programs and secondary planes use the original
        # texture offsets. They arrive with the unchanged final pack.
        values[68:72] = [0] * 4
        image = None
        if w and h:
            check(0 < w <= 16384 and 0 < h <= 16384 and 0 <= offset <= nt - w*h,
                  'Texture outside pack')
            begin = end + offset * 4
            image = Image.frombytes('RGBA', (w, h), raw[begin:begin + w*h*4])
            side = (8, 256, 64)[level]
            image.thumbnail((side, side))
        Appearance(values, image).to_mesh(mesh, 2)
    return mesh


class PackedActor:
    """Rebase actor blocks without losing skin, clip, or morph records."""
    def __init__(self, stream, entry):
        self.stream = stream
        self.bind_center = entry[:3]
        self.bind_radius = entry[3]
        self.animated_center = entry[4:7]
        self.animated_radius = entry[7]
        self.descriptors = [entry[i:i + 3] for i in range(8, 23, 3)]

    def blocks(self):
        for desc in self.descriptors:
            yield block(self.stream, desc)


class PackedPage:
    def __init__(self, stream, descriptor):
        self.stream, self.descriptor = stream, descriptor

    def serialize(self):
        return block(self.stream, self.descriptor)


def packed_tiles(stream, *, final=False):
    magic, count, version = struct.unpack('<8sII', read_at(stream, 0, 16))
    check(magic == b'VERAAS01' and version in (1, 2, 3) and count <= 1000000, 'Invalid pack')
    actors = []
    if version == 3:
        offset, n, _ = struct.unpack('<QII', read_at(stream, 16, 16))
        check(n <= 100000 and offset >= 32 + 64*count, 'Invalid actor directory')
        for entry in struct.iter_unpack('<8f' + 'QII'*5 + '16x', read_at(stream, offset, n*128)):
            actors.append(PackedActor(stream, entry))
    directory = read_at(stream, 32 if version == 3 else 16, count * 64)
    tiles = []
    for entry in struct.iter_unpack('<4f' + 'QII'*3, directory):
        def generate(level, *, proxy=True, pages=entry[4:]):
            if final and level:
                return PackedPage(stream, pages[level*3:level*3+3])
            return packed_mesh(stream, pages[-3:], level)
        tiles.append((entry[:3], entry[3], generate))
    return tiles, actors


def stage_tiles(path, preview=False):
    """Adapt a complete static VERAAS03 cache to the editor's mesh pack.

    A cache stores vertex color and instance transforms. The mesh path uses
    material factors, baked transforms and the editor's own lights and camera.
    """
    def sidecar(suffix):
        return Path(str(path) + suffix)

    meshes, textures, cells = {}, {}, []
    with path.open(encoding='utf8') as manifest:
        magic, revision, complete = manifest.readline().split()
        check(magic == 'VERAAS03' and complete == '1', 'A complete stage cache is required')
        for line in manifest:
            fields = line.split()
            if not fields:
                continue
            kind, *args = fields
            if kind == 'mesh':
                mid, offset, nv, ni = map(int, args)
                check(mid > 0 and mid not in meshes and nv > 0 and ni > 0 and ni % 3 == 0,
                      'Invalid stage mesh')
                meshes[mid] = offset, nv, ni
            elif kind in ('texture', 'impostor'):
                mid, offset, w, h = map(int, args)
                check(mid in meshes and 0 < w <= 32768 and 0 < h <= 32768, 'Invalid stage texture')
                textures[mid] = offset, w, h, kind == 'impostor'
            elif kind == 'cell':
                coarse, offset, count = map(int, args[5:])
                check(count >= 0 and (count or coarse), 'Empty stage cell')
                cells.append((coarse, offset, count))
            elif kind == 'sky':
                check(sidecar('.sky').is_file(), 'Missing .sky sidecar')
    placements = sum(max(1, count) for _, _, count in cells)
    check(cells and placements <= 1000000,
          'Stage exceeds the mesh pack placement limit or has no cells')
    vertex = np.dtype([('pos', '<f4', 3), ('normal', '<f4', 3), ('rgba', 'u1', 4), ('uv', '<u4')])
    identity = np.eye(4)

    def generate():
        with sidecar('.geo').open('rb') as geo, sidecar('.inst').open('rb') as inst:
            def tile(mid, matrix):
                offset, nv, ni = meshes[mid]
                data = read_at(geo, offset, nv*32 + ni*4)
                v = np.frombuffer(data, vertex, nv)
                ids = np.frombuffer(data, '<u4', ni, nv*32)
                color = v['rgba'][:, :3].mean(axis=0) / 255.
                uv, image, cutoff = None, None, 0
                if mid in textures and (not preview or textures[mid][3]):
                    off, w, h, cutout = textures[mid]
                    with sidecar('.tex').open('rb') as atlas:
                        pixels = read_at(atlas, off, 4*w*h)
                    image = Image.frombytes('RGBA', (w, h), pixels)
                    if preview:
                        image.thumbnail((128, 128))
                    uv = np.column_stack((((v['uv'] >> 1) & 32767) / 32767, (v['uv'] >> 16) / 65535))
                    color = (1, 1, 1)
                    cutoff = .3 if cutout else 0
                mat = Appearance(material(color=color, alpha_cutoff=cutoff), image)
                return make_tile(v['pos'], ids, mat, matrix, v['normal'], uv)

            for coarse, off, count in cells:
                check(not coarse or coarse in meshes, 'Missing stage mesh')
                if not count:
                    yield tile(coarse, identity)
                    continue
                for record in struct.iter_unpack('<I12f', read_at(inst, off, count*52)):
                    matrix = np.eye(4)
                    matrix[:3] = np.asarray(record[1:]).reshape(3, 4)
                    yield tile(record[0], matrix)
    return TileStream(placements, generate)


def source_version(path):
    stat = path.stat()
    return stat.st_dev, stat.st_ino, stat.st_size, stat.st_mtime_ns


def preserved_files(path):
    """Enumerate dependencies without reading glTF binary buffers twice."""
    root = path.parent
    files = {path}
    ext = path.suffix.lower()
    if ext in ('.gltf', '.glb'):
        with path.open('rb') as f:
            if f.read(4) == b'glTF':
                size, kind = struct.unpack('<I4s', read_at(f, 12, 8))
                check(kind == b'JSON', 'Missing GLB manifest')
                doc = json.loads(read_at(f, 20, size))
            else:
                f.seek(0)
                doc = json.load(f)
        for key in ('buffers', 'images'):
            for item in doc.get(key, []):
                uri = item.get('uri', '')
                if uri and not uri.startswith('data:'):
                    parsed = urlsplit(uri)
                    check(not parsed.scheme and not parsed.netloc, 'Only local assets can be retained')
                    relative = Path(unquote(parsed.path))
                    check(not relative.anchor, 'Absolute glTF dependencies cannot be retained')
                    files.add(root / relative)
    elif ext in ('.usd', '.usda', '.usdc'):
        from pxr import UsdUtils
        layers, deps, unresolved = UsdUtils.ComputeAllDependencies(str(path))
        check(not unresolved, f'Unresolved USD dependencies: {unresolved[:3]}')
        files.update(Path(layer.realPath) for layer in layers if layer.realPath)
        files.update(Path(s) for s in deps)
    elif ext == '.mtlx':
        from xml.etree import ElementTree
        to_scan = [path]
        scanned = set()
        while to_scan:
            doc = to_scan.pop()
            if doc.resolve() in scanned:
                continue
            scanned.add(doc.resolve())
            for tag in ElementTree.parse(doc).iter():
                include = tag.tag == '{http://www.w3.org/2001/XInclude}include'
                value = tag.get('href') if include else tag.get('value') if tag.get('type') == 'filename' else ''
                if not value:
                    continue
                dependency = doc.parent / value
                check(not Path(value).anchor and '..' not in Path(value).parts and
                      dependency.resolve().is_relative_to(root.resolve()) and dependency.is_file(),
                      'Missing MaterialX dependency or dependency outside the asset folder')
                if include and dependency not in files:
                    to_scan.append(dependency)
                files.add(dependency)
    elif ext == '.vera':
        with path.open('rb') as f:
            if f.read(8) == b'VERAAS03':
                files.update(Path(str(path) + suffix) for suffix in ('.geo', '.inst', '.tex', '.sky')
                             if Path(str(path) + suffix).is_file())
    return files


def snapshot_files(path):
    """Validate dependency paths before following external glTF buffers."""
    root = path.parent.resolve()
    files = {}
    for source in preserved_files(path):
        # Never let an authored ../ or symlink redirect a copy outside the
        # snapshot. Preserve the spelled name of a local symlink.
        check(source.resolve().is_relative_to(root) and source.is_file(),
              f'Missing dependency or dependency outside the asset folder: {source}')
        relative = source.relative_to(path.parent)
        check('..' not in relative.parts, f'Parent-relative dependency cannot be retained: {relative}')
        files[source] = (relative, source_version(source))
    return files


def preserve_source(path, destination, files=None):
    """Copy the model and local dependencies into a private project folder."""
    files = snapshot_files(path) if files is None else files
    check(not destination.is_symlink(), 'Refusing a redirected snapshot directory')
    for source, (relative, version) in files.items():
        target = destination / relative
        check(not target.is_symlink() and target.resolve().is_relative_to(destination.resolve()),
              f'Snapshot path outside the import folder: {target}')
        check(source_version(source) == version, f'Asset changed during import: {source}')
        target.parent.mkdir(parents=True, exist_ok=True)
        with source.open('rb') as original, target.open('xb') as copy:
            shutil.copyfileobj(original, copy, length=1024 * 1024)
        check(version == source_version(source), f'Asset changed while copying: {source}')
    retained = destination / path.name
    if path.suffix.lower() in ('.usd', '.usda', '.usdc'):
        # Reject absolute authored bindings that still resolve outside the copy.
        snapshot_files(retained)
    return retained


def build_preview(source, destination):
    ext = source.suffix.lower()
    if ext == '.vera':
        with source.open('rb') as f:
            magic = f.read(8)
            if magic == b'VERAAS01':
                tiles, actors = packed_tiles(f)
                pack(destination, draft_tiles(tiles, True), actors=actors, repeat_level=True)
                return
            check(magic == b'VERAAS03', 'Unknown Vera pack header')
        tiles = stage_tiles(source, preview=True)
    elif ext in ('.glb', '.gltf'):
        tiles, _ = Gltf(source, preview=True).scene(0, bake_pose=True)
    else:
        from asset_usd import surface_tiles
        tiles = list(surface_tiles(source, 0, preview=True))
    pack(destination, draft_tiles(tiles, True), repeat_level=True)


def convert(source, dest, library_only=False, keep_source=False):
    """Yield each revision after publication. No caller-owned paths are replaced."""
    for name in ('preview', 'detail', 'final'):
        check(not (dest / (name + '.vera')).exists(), 'Attempt directory already contains a pack')
    version = source_version(source)
    # Index lightweight manifests up front. Avoid an extra USD composition
    # until after showing the preview.
    files = (snapshot_files(source) if keep_source and source.suffix.lower()
             in ('.gltf', '.glb', '.mtlx', '.vera') else None)
    preview, detail, final = [dest / (name + '.vera') for name in ('preview', 'detail', 'final')]
    if not library_only:
        build_preview(source, preview)
        yield preview
    # Stage dependencies after geometry is visible. The final conversion and
    # all future edits of this version then use only the retained project copy.
    check(version == source_version(source), f'Asset changed during import: {source}')
    if keep_source:
        source = preserve_source(source, dest / 'source', files)

    if source.suffix.lower() == '.vera':
        with source.open('rb') as f:
            magic = f.read(8)
            if magic == b'VERAAS01':
                if not library_only:
                    tiles, actors = packed_tiles(f)
                    pack(detail, draft_tiles(tiles, False), actors=actors, repeat_level=True)
                    yield detail
                tiles, actors = packed_tiles(f, final=True)
                pack(final, final_tiles(tiles), actors=actors)
                yield final
                return
            check(magic == b'VERAAS03', 'Unknown Vera pack header')
        print('Converting stage placements to meshes. Uses editor lighting and camera.', flush=True)
        tiles, actors = stage_tiles(source), []
    else:
        tiles, actors = import_scene(source)
    if not library_only:
        pack(detail, draft_tiles(tiles, False), actors=actors, repeat_level=True)
        yield detail
    pack(final, final_tiles(tiles), actors=actors)
    yield final


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    parser.add_argument('destination', type=Path)
    parser.add_argument('--keep-source', action='store_true')
    parser.add_argument('--library-only', action='store_true')
    args = parser.parse_args()
    for revision in convert(args.source.resolve(), args.destination, args.library_only, args.keep_source):
        print(f'Published {revision.name}', flush=True)


if __name__ == '__main__':
    main()
