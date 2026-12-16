"""Build a Vera v3 scene from a composed, static USD stage. Run outside the viewer."""
import argparse
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

os.environ.setdefault("PXR_USDC_EMIT_DEPRECATION_WARNINGS", "0")
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
import numpy as np
from pxr import Usd, UsdGeom
import usd_surface as surface
from usd_subdivide import catmull_clark

TOOLS = Path(__file__).resolve().parent
MESHOPT = TOOLS.parent / "third_party/meshoptimizer/src"
SOURCES = [TOOLS / "usd_geometry.cpp", MESHOPT / "clusterizer.cpp", MESHOPT / "simplifier.cpp"]
VERTEX = np.dtype([("p", "<f4", 3), ("n", "<f4", 3), ("color", "<u4"), ("flags", "<u4")])
INSTANCE = np.dtype([("id", "<u4"), ("m", "<f4", (3, 4))])
DEFAULT = Usd.TimeCode.Default()
IDENTITY = np.eye(4)
TERRAIN = ["isBeach", "isCoastline", "isMountainA", "isMountainB", "isDunesA", "isDunesB"]
LAND = [f"/island/{x}/geometry/" + ("beach_part" if x == "isBeach" else "main_part") for x in TERRAIN]
OCEAN = ["/island/osOcean/geometry/ocean_geo", "/island/osOcean/geometry/ocean_geo1"]


def native():
    # Use an installed library if provided, otherwise compile the bundled kernels
    # to the importing user's private cache, never execute code in a scene directory.
    explicit = os.environ.get("VERA_USD_GEOMETRY")
    if explicit:
        path = Path(explicit)
    else:
        sha = hashlib.sha256()
        for src in SOURCES + [MESHOPT / "meshoptimizer.h"]:
            sha.update(src.read_bytes())
        root = Path.home() / ".cache/vera/usd"
        root.mkdir(parents=True, exist_ok=True)
        path = root / (sha.hexdigest()[:16] + (".dll" if os.name == "nt" else ".so"))
        if not path.is_file():
            with tempfile.TemporaryDirectory(dir=root) as tmp:
                obj = Path(tmp) / path.name
                subprocess.run([os.environ.get("CXX", "c++"), "-std=c++17", "-O3", "-fPIC", "-shared",
                                "-I", MESHOPT, *SOURCES, "-o", obj], check=True)
                os.replace(obj, path)
    lib = ct.CDLL(str(path))
    p, n = ct.c_void_p, ct.c_uint
    lib.simplify.argtypes = [p, n, p, n, n, p, ct.c_bool]
    lib.normals.argtypes = [p, p, n, p, n]
    lib.compact.argtypes = [p, n, p, n, p]
    lib.order.argtypes = [p, n, p, n]
    lib.impostor.argtypes = [p, p, n, p, p, n, p]
    return lib


def atomic(path, text):
    tmp = path.with_name(path.name + ".tmp")
    tmp.write_text(text, encoding="utf8")
    os.replace(tmp, path)


def color32(rgb):
    rgb = (np.clip(rgb, 0., 1.) * 255 + 0.5).astype(np.uint32)
    return rgb[..., 0] | rgb[..., 1] << 8 | rgb[..., 2] << 16 | 0xff000000


def triangulate(counts):
    # Return corner indices so face-varying attributes survive triangulation.
    if np.all(counts == 3):
        return np.arange(len(counts)*3, dtype=np.uint32).reshape(-1, 3)
    starts = np.cumsum(counts, dtype=np.int64) - counts
    n = counts - 2
    begin = np.repeat(starts, n)
    j = np.arange(len(begin)) - np.repeat(np.cumsum(n) - n, n)
    return np.stack((begin, begin+j+1, begin+j+2), axis=1).astype(np.uint32)


def compact(v, idx):
    idx = np.array(idx, np.uint32, order="C", copy=True).reshape(-1, 3)
    vertices = np.empty(min(idx.size, len(v)), VERTEX)
    size = lib.compact(v.ctypes.data, len(v), idx.ctypes.data, idx.size, vertices.ctypes.data)
    return vertices[:size].copy(), idx


def simplify(v, idx, target):
    if len(idx) <= target:
        return v, idx
    out = np.empty_like(idx)
    n = lib.simplify(v.ctypes.data, len(v), idx.ctypes.data, idx.size, target*3,
                     out.ctypes.data, len(idx) > 500000)
    # Thin ribbons may completely collapse under vertex clustering. Preserve
    # actual fragments from throughout the source as a bounded fallback.
    if n < 3 or n > target * 6:
        return compact(v, idx[np.linspace(0, len(idx)-1, target, dtype=int)])
    return compact(v, out[:n//3])


def transform(v, matrix):
    out = v.copy()
    out["p"] = v["p"] @ matrix[:3, :3].T + matrix[:3, 3]
    try:
        normals = v["n"] @ np.linalg.inv(matrix[:3, :3])
    except np.linalg.LinAlgError:
        normals = v["n"] @ np.linalg.pinv(matrix[:3, :3])
    out["n"] = normals / np.maximum(1e-15, np.linalg.norm(normals, axis=1, keepdims=True))
    return out


def mesh_data(prim, detail=False):
    mesh = UsdGeom.Mesh(prim)
    count_data = mesh.GetFaceVertexCountsAttr().Get()
    if not count_data:
        return None
    pts = np.ascontiguousarray(mesh.GetPointsAttr().Get(), np.float32)
    counts = np.asarray(count_data, np.int64)
    ids = np.asarray(mesh.GetFaceVertexIndicesAttr().Get(), np.uint32)
    if (pts.ndim != 2 or pts.shape[1] != 3 or counts.ndim != 1 or ids.ndim != 1 or
            counts.min() < 3 or counts.sum() != ids.size or ids.max() >= len(pts) or not np.isfinite(pts).all()):
        raise ValueError(f"Invalid polygon mesh {prim.GetPath()}")
    tex = None
    flags = 0
    water = str(prim.GetPath()) in OCEAN
    if water:
        rgb = np.array([.035, .34, .41])
        flags = 1
    else:
        rgb, flags = surface.colors(mesh, counts, ids)
        if detail:
            subdivided = (mesh.GetSubdivisionSchemeAttr().Get() == "catmullClark"
                          and len(counts) < 40000 and (len(counts) > 40 or np.any(counts != 4)))
            tex = surface.atlas(mesh, counts, ids, subdivided)
            if subdivided:
                pts, ids, rgb = catmull_clark(pts, counts, ids, rgb, mesh.GetInterpolateBoundaryAttr().Get())
                counts = np.full(len(ids)//4,4,np.int64)
    corners = triangulate(counts)
    if mesh.GetOrientationAttr().Get() == "leftHanded":
        corners[:, [1, 2]] = corners[:, [2, 1]]
    tris = ids[corners]
    norm = np.zeros_like(pts)
    lib.normals(pts.ctypes.data, tris.ctypes.data, tris.size, norm.ctypes.data, len(pts))
    if tex is not None or mesh.GetDisplayColorPrimvar().GetInterpolation() in ("uniform", "faceVarying") and not water:
        v = np.empty(len(ids), VERTEX)
        v["p"], v["n"], v["color"], v["flags"] = pts[ids], norm[ids], color32(rgb), flags
        return v, corners, tex
    v = np.zeros(len(pts), VERTEX)
    v["p"], v["n"], v["flags"] = pts, norm, flags
    v["color"][ids] = color32(rgb)
    return v, tris, None


def join(pieces):
    verts, indices, offset = [], [], 0
    for v, idx in pieces:
        verts.append(v)
        indices.append(idx + offset)
        offset += len(v)
    return np.concatenate(verts), np.concatenate(indices)


def bounds(v):
    lo, hi = v["p"].min(axis=0), v["p"].max(axis=0)
    return (lo+hi)*.5, np.linalg.norm(hi-lo)*.5


class Writer:
    def __init__(self, dest, ready, state):
        self.dest, self.ready, self.state = dest, ready, state
        self.geometry, self.instances, self.texture = (
            Path(str(dest) + suffix).open("ab") for suffix in (".geo", ".inst", ".tex"))
        self.records = []
        self.metadata = []
        self.mesh_id = 0
        self.revision = 0
        self.groups = []
        self.total = 0

    def signal(self):
        if self.ready:
            atomic(self.ready, "ready\n")
            self.ready = None

    def publish(self, complete=False):
        self.revision += 1
        for f in (self.geometry, self.instances, self.texture):
            f.flush()
        lines = [f"VERAAS03 {self.revision} {int(complete)}",
                 f"groups {len(self.groups)} {self.total}"] + self.metadata + self.records
        atomic(self.dest, "\n".join(lines) + "\n")
        self.signal()

    def atlas(self, pixels):
        """Store one texture that any number of later meshes may share."""
        h, w = pixels.shape[:2]
        offset = self.texture.tell()
        self.texture.write(memoryview(np.ascontiguousarray(pixels, np.uint8)))
        return offset, w, h

    def mesh(self, v, idx, texture=None, impostor=None):
        if not len(v) or not len(idx):
            raise ValueError("empty mesh")
        self.mesh_id += 1
        idx = np.ascontiguousarray(idx, dtype=np.uint32)
        lib.order(v.ctypes.data, len(v), idx.ctypes.data, idx.size)
        self.records.append(f"mesh {self.mesh_id} {self.geometry.tell()} {len(v)} {idx.size}")
        self.geometry.write(memoryview(v))
        self.geometry.write(memoryview(idx))
        if texture is not None:
            h, w = texture.shape[:2]
            self.records.append(f"texture {self.mesh_id} {self.texture.tell()} {w} {h}")
            self.texture.write(memoryview(np.ascontiguousarray(texture, np.uint8)))
        if impostor is not None:
            # Alpha-tested cards. Every cell of one prototype page points at the same atlas.
            self.records.append("impostor {} {} {} {}".format(self.mesh_id, *impostor))
        return self.mesh_id

    def cell(self, center, radius, error, coarse, instances=None):
        prefix = " ".join(f"{x:.9g}" for x in (*center, max(radius, .00001), error))
        count = 0 if instances is None else len(instances)
        self.records.append(f"cell {prefix} {coarse} {self.instances.tell()} {count}")
        if count:
            self.instances.write(memoryview(instances))


def preview(stage, basis, writer):
    # This stage has no defaultPrim. Its first mesh payloads are normally
    # invisible to Traverse() until loaded explicitly.
    stage.LoadAndUnload(LAND, [], Usd.LoadWithoutDescendants)
    xf = UsdGeom.XformCache()
    for path in LAND:
        parts = []
        for prim in Usd.PrimRange(stage.GetPrimAtPath(path), Usd.TraverseInstanceProxies()):
            if prim.IsA(UsdGeom.Mesh) and (data := mesh_data(prim)):
                m = basis @ np.asarray(xf.GetLocalToWorldTransform(prim)).T
                parts.append((transform(data[0], m), data[1]))
        if parts:
            v, idx = join(parts)
            center, radius = bounds(v)
            writer.cell(center, radius, 0., writer.mesh(*simplify(v, idx, 45000)))
    # Temporary sea-level proxy, replaced by both authored wave meshes during import.
    v = np.zeros(4, VERTEX)
    v["p"] = [[-1500, -.22, -1500], [-1500, -.22, 1500], [1500, -.22, 1500], [1500, -.22, -1500]]
    v["n"][:, 1] = 1
    v["color"], v["flags"] = color32(np.array([.035, .34, .41])), 1
    writer.cell(*bounds(v), 0., writer.mesh(v, np.array([[0, 1, 2], [2, 3, 0]], np.uint32)))
    writer.publish()


def morton(xyz):
    lo, hi = xyz.min(axis=0), xyz.max(axis=0)
    p = ((xyz - lo) * (1023. / np.maximum(hi - lo, 1e-9))).astype(np.uint32)
    p = (p | (p << 16)) & 0x030000FF
    p = (p | (p << 8)) & 0x0300F00F
    p = (p | (p << 4)) & 0x030C30C3
    p = (p | (p << 2)) & 0x09249249
    return p[:,0] | (p[:,1] << 1) | (p[:,2] << 2)


def ribbons(prim):
    curves = UsdGeom.BasisCurves(prim)
    p = np.asarray(curves.GetPointsAttr().Get(), np.float32)
    counts = np.asarray(curves.GetCurveVertexCountsAttr().Get(), np.int64)
    if len(counts) == 0:
        return
    if counts.min() < 2 or counts.sum() != len(p):
        raise ValueError(f"Invalid curve topology at {prim.GetPath()}")
    widths = np.asarray(curves.GetWidthsAttr().Get() or [1.], np.float32)
    rgb = np.asarray(curves.GetDisplayColorPrimvar().ComputeFlattened() or [[.5]*3], np.float32)
    starts = np.cumsum(counts) - counts
    # Process whole curves in small blocks. Skip repeated endpoints between
    # independent strips and sample the nonperiodic cubic B-spline at its knots.
    first = 0
    while first < len(counts):
        last = np.searchsorted(starts, starts[first]+60000)
        size = counts[first:last]
        a, b = starts[first], starts[last] if last < len(counts) else len(p)
        points = p[a:b]
        def channel(c):
            if len(c) == len(counts):
                return np.repeat(c[first:last], size, axis=0)
            if len(c) == len(p):
                return c[a:b]
            return np.broadcast_to(c[0], (len(points), *c.shape[1:]))
        diameter = channel(widths)
        color = channel(rgb)
        if curves.GetTypeAttr().Get() == "cubic" and curves.GetBasisAttr().Get() == "bspline" and size.min() >= 4:
            size = size - 2
            j = np.arange(sum(size)) + np.repeat(np.arange(len(size))*2, size)
            points = (points[j] + 4*points[j+1] + points[j+2]) / 6
            color, diameter = color[j+1], diameter[j+1]
        ends = np.cumsum(size) - 1
        begin = ends - size + 1
        d = np.arange(len(points))
        prev, nxt = d - 1, d + 1
        prev[begin] = begin
        nxt[ends] = ends
        tangent = points[nxt] - points[prev]
        side = np.cross(tangent, np.array([.29,.02,1.], np.float32))
        side /= np.maximum(1e-9, np.linalg.norm(side, axis=1, keepdims=True))
        normal = np.cross(side, tangent)
        normal /= np.maximum(1e-9, np.linalg.norm(normal, axis=1, keepdims=True))
        v = np.zeros((len(points), 2), VERTEX)
        v["p"] = points[:,None,:] + side[:,None,:]*diameter[:,None,None]*np.array([[[-.5],[.5]]])
        v["n"] = normal[:,None,:]
        v["color"] = color32(color)[:,None]
        j = d[d != nxt] * 2
        idx = j[:,None] + np.array([0,1,2, 2,1,3])
        yield v.ravel(), idx.astype(np.uint32).reshape(-1,3), None
        first = last


def pages(meshes, relative):
    parts, area, tris = [], 0, 0
    def combine():
        flags, tex = surface.merge_atlases([p[2] for p in parts])
        for (v, _, _), f in zip(parts, flags):
            if f is not None:
                v["flags"] = f.ravel()
        return *join([(v,idx) for v,idx,_ in parts]), tex
    for p in meshes:
        matrix = relative(p)
        sources = [mesh_data(p, True)] if p.IsA(UsdGeom.Mesh) else ribbons(p)
        for data in sources:
            if not data:
                continue
            v, idx, tex = data
            size = tex[1].size // 4 if tex else 0
            if parts and (area+size > 512*512 or tris+len(idx) > 160000):
                yield combine()
                parts, area, tris = [], 0, 0
            if not np.array_equal(matrix, IDENTITY):
                v = transform(v, matrix)
            if len(idx) > 250000 and tex is None:
                # Sort triangles spatially before slicing large surfaces.
                order = np.argsort(morton(v["p"][idx[:,0]]), kind="stable")
                for i in range(0, len(idx), 160000):
                    yield *compact(v, idx[order[i:i+160000]]), None
            else:
                parts.append((v,idx,tex))
                area += size
                tris += len(idx)
    if parts:
        yield combine()


CARD_TEXELS = 32
# Corner order and the (u, v, fixed) axes of the three baked views in usd_geometry.cpp.
CARD_AXES = ((2, 1, 0), (0, 1, 2), (0, 2, 1))
CARD_CORNERS = np.array([[0, 0], [1, 0], [1, 1], [0, 1]], np.float32)


def cards(v, idx):
    """Bake a prototype page into up to three crossed, alpha-tested quads.

    Returns card vertices in prototype space, their triangles and the RGBA atlas,
    or None when the page is water or has no visible coverage.
    """
    if not len(idx) or np.any(v["flags"] & 1):
        return None
    lo, hi = v["p"].min(axis=0), v["p"].max(axis=0)
    size = hi - lo
    pad = np.maximum(size.max() * .02, 1e-6) - size
    lo, hi = lo - np.maximum(pad, 0) * .5, hi + np.maximum(pad, 0) * .5
    lo, hi = np.ascontiguousarray(lo, np.float32), np.ascontiguousarray(hi, np.float32)
    v, idx = np.ascontiguousarray(v), np.ascontiguousarray(idx, np.uint32)
    r = CARD_TEXELS
    pixels = np.zeros((r, 3*r, 4), np.uint8)
    lib.impostor(v.ctypes.data, idx.ctypes.data, idx.size, lo.ctypes.data, hi.ctypes.data, r, pixels.ctypes.data)
    center, half = (lo + hi) * .5, (hi - lo) * .5
    rgb = np.array([(v["color"] >> s & 255).mean() for s in (0, 8, 16)]) / 255
    out, tris = [], []
    for view, (ua, va, fixed) in enumerate(CARD_AXES):
        tile = pixels[:, view*r:(view+1)*r, 3]
        if (tile > 63).mean() < .02:
            continue  # seen edge-on, this card would be an invisible sliver
        q = np.zeros(4, VERTEX)
        q["p"] = center
        q["p"][:, ua] = lo[ua] + CARD_CORNERS[:, 0] * (hi[ua] - lo[ua])
        q["p"][:, va] = lo[va] + CARD_CORNERS[:, 1] * (hi[va] - lo[va])
        # Round normals shade a card like the volume it stands for.
        n = (q["p"] - center) / np.maximum(half, 1e-9) + [0, .6, 0]
        q["n"] = n / np.linalg.norm(n, axis=1, keepdims=True)
        q["color"] = color32(rgb)
        # Half a texel inside the tile, so filtering never reads its neighbour.
        u = (view*r + .5 + CARD_CORNERS[:, 0] * (r - 1)) / (3*r)
        t = (.5 + CARD_CORNERS[:, 1] * (r - 1)) / r
        q["flags"] = surface._pack(u, t)
        tris.append(np.array([[0, 1, 2], [2, 3, 0]], np.uint32) + 4*len(out))
        out.append(q)
    if not out:
        return None
    return np.concatenate(out), np.concatenate(tris), pixels


def direct(writer, root, meshes, relative, transforms, budget):
    # Base geometry lives once on disk, even for millions of placements.
    # Keep only a small temporary reduction per page for distant clusters.
    proto = []
    for v, idx, texture in pages(meshes, relative):
        mesh_id = writer.mesh(v, idx, texture)
        center, radius = bounds(v)
        low, tri = simplify(v, idx, min(5000, max(64, budget//len(transforms))))
        low = low.copy()
        low["flags"] &= 1
        proto.append((mesh_id, len(idx), center, radius, low, tri))
    if not proto:
        return
    tri_total = sum(p[1] for p in proto)
    for mesh_id, tris, pivot, extent, v, idx in proto:
        page_budget = max(4, int(budget*tris/tri_total))
        target = max(4, page_budget//len(transforms))
        # Far stand-in for instanced prototypes. Simplifying a leaf or frond to a
        # handful of triangles leaves floating fragments, so bake cards instead.
        card = cards(v, idx) if len(transforms) >= 8 and target < len(idx) else None
        atlas = None
        if card:
            v, idx, pixels = card
            atlas = writer.atlas(pixels)
        else:
            v, idx = simplify(v, idx, target)
        chunk_size = max(1, min(4096, 2000000//tris))
        cells = (len(transforms)+chunk_size-1)//chunk_size
        samples = max(1, page_budget//cells//len(idx))
        for i in range(0, len(transforms), chunk_size):
            m = transforms[i:i+chunk_size]
            inst = np.empty(len(m), INSTANCE)
            inst["id"], inst["m"] = mesh_id, m[:,:3]
            centers = m[:,:3,:3] @ pivot + m[:,:3,3]
            radius = extent * np.linalg.norm(m[:,:3,:3], axis=1).max(axis=1)
            lo = (centers-radius[:,None]).min(axis=0)
            hi = (centers+radius[:,None]).max(axis=0)
            center = (lo + hi) * .5
            r = np.linalg.norm(centers-center,axis=1) + radius
            # A regular sample over the spatially ordered group avoids noisy
            # per-frame points and persists while detail pages are unavailable.
            selected = np.linspace(0,len(m)-1,min(len(m),samples),dtype=int)
            shown = v
            if card and len(selected) < len(m):
                # Enlarge the survivors so the group keeps its coverage and silhouette.
                shown = v.copy()
                grow = min(3., (len(m)/len(selected))**.5)
                shown["p"] = pivot + (v["p"] - pivot) * grow
            coarse = join([(transform(shown, m[k]),idx) for k in selected])
            error = max(.0001, radius.max()/max(1., len(idx)**.5))
            writer.cell(center, r.max(), error, writer.mesh(*coarse, impostor=atlas), inst)


class Compiler:
    def __init__(self, stage, basis, writer):
        self.stage, self.basis, self.writer = stage, basis, writer
        self.xf = UsdGeom.XformCache()
        self.targets = set()
        for p in Usd.PrimRange.Stage(stage, Usd.TraverseInstanceProxies()):
            if p.IsA(UsdGeom.PointInstancer):
                self.targets.update(UsdGeom.PointInstancer(p).GetPrototypesRel().GetTargets())

    def world(self, prim):
        return np.asarray(self.xf.GetLocalToWorldTransform(prim)).T

    def points(self, prim, transforms, budget, ancestors):
        pi = UsdGeom.PointInstancer(prim)
        targets = pi.GetPrototypesRel().GetTargets()
        ids = np.asarray(pi.GetProtoIndicesAttr().Get())
        if not ids.size:
            return
        if ids.min() < 0 or ids.max() >= len(targets):
            raise ValueError(f"bad PointInstancer indices {prim.GetPath()}")
        mask = np.asarray(pi.ComputeMaskAtTime(DEFAULT))
        # Let USD handle orientationsf, scale and the prototype root transform
        # in source order. Apply the same inactive/invisible mask to both arrays.
        matrices = np.asarray(pi.ComputeInstanceTransformsAtTime(DEFAULT, DEFAULT))
        if mask.size:
            ids = ids[mask]
        if not ids.size:
            return
        if len(ids) != len(matrices):
            raise ValueError(f"inconsistent instance mask {prim.GetPath()}")
        self.writer.counts["placements"] += len(ids)*len(transforms)
        for i, path in enumerate(targets):
            proto = self.stage.GetPrimAtPath(path)
            if not proto:
                raise ValueError(f"invalid PointInstancer target {path}")
            selected = matrices[ids == i].transpose(0,2,1).astype(np.float32)
            if not len(selected):
                continue
            selected = selected[np.argsort(morton(selected[:,:3,3]), kind="stable")]
            # Compose nested instance transforms in bounded slabs, never
            # replicate their triangle data.
            stride = max(1, 1500000//len(selected))
            for j in range(0,len(transforms),stride):
                parents = transforms[j:j+stride]
                combined = (parents[:,None] @ selected).reshape(-1,4,4)
                share = max(8,int(budget*len(parents)/len(transforms)/len(targets)))
                self.group(proto, combined, share, ancestors)

    def group(self, root, transforms, budget, ancestors=()):
        if root.GetPath() in ancestors or len(ancestors)>64:
            raise ValueError(f"recursive prototype {root.GetPath()}")
        ancestors += (root.GetPath(),)
        inv = np.linalg.pinv(self.world(root))
        def relative(p):
            return IDENTITY if p == root else inv @ self.world(p)
        meshes, instancers, nested = [], [], {}
        iterator = iter(Usd.PrimRange(root, Usd.TraverseInstanceProxies()))
        for p in iterator:
            if (p != root and p.GetPath() in self.targets) or p.GetTypeName() in ("Material", "Shader"):
                iterator.PruneChildren()
                continue
            if p.IsA(UsdGeom.Imageable):
                image = UsdGeom.Imageable(p)
                if image.ComputeVisibility() == "invisible" or image.ComputePurpose() in ("guide", "proxy"):
                    iterator.PruneChildren()
                    continue
            if p.IsInstance() and p != root:
                nested.setdefault(p.GetPrototype(),[]).append(p)
                iterator.PruneChildren()
            elif p.IsA(UsdGeom.PointInstancer):
                instancers.append(p)
            elif p.IsA(UsdGeom.Mesh) or p.IsA(UsdGeom.BasisCurves):
                meshes.append(p)
        branches = len(nested)+len(instancers)
        base_budget = budget if not branches else int(budget*.55)
        if meshes:
            direct(self.writer, root, meshes, relative, transforms, base_budget)
        share = max(8, (budget - base_budget if meshes else budget)//max(1,branches))
        for copies in nested.values():
            worlds = (transforms[:,None] @ np.array([relative(x) for x in copies])).reshape(-1,4,4)
            self.group(copies[0], worlds.astype(np.float32),share,ancestors)
        for p in instancers:
            self.points(p, (transforms @ relative(p)).astype(np.float32), share, ancestors)

def stamp(p):
    try:
        s = Path(p).stat()
        return [s.st_size, s.st_mtime_ns]
    except OSError:
        return None


def dependencies(stage):
    files = {x.realPath for x in stage.GetUsedLayers() if x.realPath}
    files.update(getattr(surface, "dependencies", []))
    files.update(str(x) for x in TOOLS.glob("usd_*.py"))
    files.update(str(x) for x in SOURCES)
    return {p: stamp(p) for p in files}


def snapshot(writer, stage, complete):
    manifest = writer.dest.read_bytes()
    state = writer.state
    state.update(groups=writer.groups, counts=writer.counts, complete=complete,
                 sha=hashlib.sha256(manifest).hexdigest(), mesh_id=writer.mesh_id)
    state.setdefault("dependencies", {}).update(dependencies(stage))
    state["sizes"] = {s:stamp(str(writer.dest)+s) for s in (".tex",".geo",".inst",".sky")}
    atomic(Path(str(writer.dest)+".state"), json.dumps(state,sort_keys=True))


def resume(writer, source):
    try:
        state = json.loads(Path(str(writer.dest)+".state").read_text())
        if state["source"] != source or state["usd"] != list(Usd.GetVersion()):
            return False
        if any(stamp(p) != info for p, info in state["dependencies"].items()):
            return False
        if hashlib.sha256(writer.dest.read_bytes()).hexdigest() != state["sha"]:
            return False
        for suffix, info in state["sizes"].items():
            actual = stamp(str(writer.dest)+suffix)
            if actual != info and (state["complete"] or not actual or not info or actual[0] < info[0]):
                return False
        for f in (writer.geometry, writer.instances, writer.texture):
            size = state["sizes"][Path(f.name).suffix][0]
            if f.tell() > size:
                f.truncate(size)
                f.seek(size)
        lines = writer.dest.read_text().splitlines()
        writer.state = state
        writer.rerun = True
        writer.mesh_id = state["mesh_id"]
        writer.groups = state["groups"]
        writer.counts = state["counts"]
        writer.revision = int(lines[0].split()[1])
        writer.total = int(lines[1].split()[2])
        for line in lines[2:]:
            (writer.records if line.split()[0] in ("mesh","cell","texture","impostor") else writer.metadata).append(line)
        writer.signal()
        return True
    except (FileNotFoundError, ValueError, IndexError, KeyError):
        return False


def build(stage, basis, writer, island, only_preview):
    stage.Load()
    root = stage.GetPrimAtPath("/island") if island else stage.GetPseudoRoot()
    groups = list(root.GetChildren())
    if island:
        groups = [p for p in groups if p.GetName() not in ("lights","cam")]
        # Authoring order starts with the costliest tree groups. Favor objects
        # closest to the opening camera while the rest of the stage converts.
        priority = ["isPalmRig", "isPalmDead", "isPandanusA", "isLavaRocks", "isDunesA",
                    "isGardeniaA", "isKava", "isIronwoodA1", "isBeach", "osOcean"]
        groups.sort(key=lambda p: priority.index(p.GetName()) if p.GetName() in priority else len(priority))
    writer.total = len(groups)
    if not writer.state.get("sky_ready"):
        writer.metadata = surface.metadata(stage, basis, writer.dest)
        writer.state["sky_ready"] = True
    if island:
        if not writer.groups:
            writer.publish()
    compiler = Compiler(stage,basis,writer)
    for group in groups:
        name = str(group.GetPath())
        if name in writer.groups:
            continue
        now = time.monotonic()
        if group.GetPath() not in compiler.targets:
            matrix = basis @ compiler.world(group)
            budget = 110000 if island else max(20000, 2000000//len(groups))
            compiler.group(group, matrix[None].astype(np.float32), budget)
        if island and group.GetName() in TERRAIN+["osOcean"]:
            # Retire this group's startup proxy only when its replacement is ready.
            old = (TERRAIN+["osOcean"]).index(group.GetName()) + 1
            writer.records = [x for x in writer.records if not
                              (x.startswith('cell ') and int(x.split()[6]) == old)]
        writer.groups.append(name)
        if not any(line.startswith('cell ') for line in writer.records):
            continue
        if not any(line.startswith('camera ') for line in writer.metadata):
            cell = next(x for x in writer.records if x.startswith("cell ")).split()
            x,y,z,r = map(float, cell[1:5])
            writer.metadata.append(f"camera defaultCam {x} {y} {z+r*3} {x} {y} {z} 0 1 0 50 {max(.00001,r/1000)} {max(1,r*1000)}")
        done = len(writer.groups) == writer.total
        writer.publish(done)
        snapshot(writer, stage, done)
        print(f"[{len(writer.groups)}/{writer.total}] {name}: {time.monotonic()-now:.2f}s, "
              f"{writer.mesh_id} pages, {writer.counts}", file=sys.stderr, flush=True)
        if only_preview:
            return
    if not writer.records:
        raise ValueError("stage has no visible renderable geometry")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("dest", type=Path)
    parser.add_argument("--preview", action="store_true")
    parser.add_argument("--ready", type=Path)
    args = parser.parse_args()
    if not args.source.is_file() or args.dest.suffix != ".vera":
        parser.error("expected a local USD file and a .vera output path")
    args.dest.parent.mkdir(exist_ok=True, parents=True)
    source = str(args.source.resolve())
    lock = Path(str(args.dest)+".lock").open("a+b")
    if os.name != "nt":
        import fcntl
        fcntl.flock(lock,fcntl.LOCK_EX)
    else:
        import msvcrt
        msvcrt.locking(lock.fileno(), msvcrt.LK_LOCK, 1)
    writer = Writer(args.dest, args.ready, {"source":source, "usd":list(Usd.GetVersion())})
    writer.counts = {"placements":0}
    cached = resume(writer,source)
    if cached and (writer.state["complete"] or args.preview):
        return
    global lib
    lib = native()
    stage = Usd.Stage.Open(source, load=Usd.Stage.LoadNone)
    basis = np.eye(4)
    if UsdGeom.GetStageUpAxis(stage) == 'Z':
        basis[1:3, 1:3] = [[0, 1], [-1, 0]]
    basis[:3, :3] *= UsdGeom.GetStageMetersPerUnit(stage)
    island = all(stage.GetPrimAtPath("/island/"+x) for x in TERRAIN+["osOcean"])
    if island and not cached:
        writer.metadata = surface.metadata(stage, basis)
        writer.total = 20
        preview(stage, basis, writer)
        snapshot(writer, stage, False)
        if args.preview:
            return
    build(stage, basis, writer, island, args.preview)


if __name__ == "__main__":
    main()
