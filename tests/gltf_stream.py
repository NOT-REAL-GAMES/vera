"""Import glTF scenes with MSFT_lod and EXT_mesh_gpu_instancing as streamed scenes and render them.

Usage: gltf_stream.py VERA_STREAM VERA_BENCH [--keep DIR]
"""

import csv
import json
import os
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
python = os.getenv("VERA_USD_PYTHON")
if not python:
    local = ROOT / ".deps/assets-venv/bin/python"
    python = str(local) if local.is_file() else sys.executable
if os.path.abspath(sys.executable) != os.path.abspath(python) and not os.getenv("_VERA_USD_TEST"):
    sys.exit(subprocess.call([python, "-B", __file__, *sys.argv[1:]], env=dict(os.environ, _VERA_USD_TEST="1")))
try:
    import numpy as np
    from PIL import Image
    import pxr  # noqa: F401  The page writer is shared with the USD importer.
except ImportError:
    print("importer dependencies unavailable")
    sys.exit(77)

TREES, SHRUBS = 36, 30000
COVERAGE = [0.25, 0.01]
INSTANCE = np.dtype([("id", "<u4"), ("m", "<f4", (3, 4))])


class Builder:
    """Collects accessors into one GLB buffer."""

    def __init__(self):
        self.data = bytearray()
        self.doc = {"asset": {"version": "2.0"}, "bufferViews": [], "accessors": [], "meshes": [],
                    "materials": [], "nodes": [], "scenes": [{"nodes": []}],
                    "extensionsUsed": ["MSFT_lod", "EXT_mesh_gpu_instancing"]}

    def accessor(self, array, kind, component=5126):
        array = np.ascontiguousarray(array, {5126: "<f4", 5125: "<u4"}[component])
        self.data += bytes(-len(self.data) % 4)
        self.doc["bufferViews"].append({"buffer": 0, "byteOffset": len(self.data), "byteLength": array.nbytes})
        self.data += array.tobytes()
        self.doc["accessors"].append({"bufferView": len(self.doc["bufferViews"]) - 1, "componentType": component,
                                      "type": kind, "count": len(array)})
        return len(self.doc["accessors"]) - 1

    def material(self, rgb, **extra):
        self.doc["materials"].append({"pbrMetallicRoughness": {"baseColorFactor": [*rgb, 1]}, **extra})
        return len(self.doc["materials"]) - 1

    def mesh(self, points, triangles, material, uv=None):
        attributes = {"POSITION": self.accessor(points, "VEC3")}
        if uv is not None:
            attributes["TEXCOORD_0"] = self.accessor(uv, "VEC2")
        self.doc["meshes"].append({"primitives": [{
            "attributes": attributes, "material": material,
            "indices": self.accessor(np.asarray(triangles).ravel(), "SCALAR", 5125)}]})
        return len(self.doc["meshes"]) - 1

    def node(self, root=True, **fields):
        self.doc["nodes"].append(fields)
        if root:
            self.doc["scenes"][0]["nodes"].append(len(self.doc["nodes"]) - 1)
        return len(self.doc["nodes"]) - 1

    def instancing(self, translation, scale=None):
        attributes = {"TRANSLATION": self.accessor(translation, "VEC3")}
        if scale is not None:
            attributes["SCALE"] = self.accessor(scale, "VEC3")
        return {"EXT_mesh_gpu_instancing": {"attributes": attributes}}

    def save(self, path):
        path.parent.mkdir(parents=True, exist_ok=True)
        self.doc["buffers"] = [{"byteLength": len(self.data)}]
        text = json.dumps(self.doc).encode()
        text += b" " * (-len(text) % 4)
        data = bytes(self.data) + bytes(-len(self.data) % 4)
        path.write_bytes(struct.pack("<4sIII4s", b"glTF", 2, 28 + len(text) + len(data), len(text), b"JSON") +
                         text + struct.pack("<I4s", len(data), b"BIN\0") + data)
        return path


def cone(sides, radius, height, base=0.0):
    """An open cone. Returns points and triangles."""
    t = np.linspace(0, 2 * np.pi, sides, endpoint=False)
    points = np.vstack([np.stack([radius * np.cos(t), np.full(sides, base), radius * np.sin(t)], 1),
                        [[0, base + height, 0]]])
    k = np.arange(sides)
    return points, np.stack([(k + 1) % sides, k, np.full(sides, sides)], 1)


def quad(size, y=0.0):
    points = np.array([[-size, y, -size], [-size, y, size], [size, y, size], [size, y, -size]], float)
    return points, np.array([[0, 1, 2], [0, 2, 3]])


def grove(folder):
    """Trees with an authored low level and screen coverage, placed by EXT_mesh_gpu_instancing."""
    b = Builder()
    green, dull, sand, red = (b.material(c) for c in [(.1, .5, .1), (.2, .35, .15), (.7, .6, .4), (.8, .1, .1)])
    Image.new("RGBA", (4, 4), (40, 90, 200, 255)).save(folder / "blue.png")
    b.doc["images"], b.doc["textures"] = [{"uri": "blue.png"}], [{"source": 0}]
    blue = b.material((1, 1, 1))
    b.doc["materials"][blue]["pbrMetallicRoughness"]["baseColorTexture"] = {"index": 0}
    ground, tris = quad(60)
    b.node(mesh=b.mesh(ground, tris, sand))
    tree = b.mesh(*cone(96, 1.5, 6), green)
    low = b.mesh(*cone(4, 1.5, 6), dull)
    rng = np.random.default_rng(5)
    spots = np.stack([rng.uniform(-50, 50, TREES), np.zeros(TREES), rng.uniform(-50, 50, TREES)], 1)
    spots[0] = [0, 0, 0]
    sizes = np.ones((TREES, 3))
    sizes[1] = 2
    stand_in = b.node(root=False, name="tree_low", mesh=low)
    b.node(name="tree", mesh=tree, translation=[0, 0, 0],
           extensions={"MSFT_lod": {"ids": [stand_in]}, **b.instancing(spots, sizes)},
           extras={"MSFT_screencoverage": COVERAGE})
    # The same mesh on two ordinary nodes is two more placements of one page.
    post = b.mesh(*cone(12, .3, 2), red)
    for x in (-8, 8):
        b.node(mesh=post, translation=[x, 0, 20])
    # A textured sign whose UVs stay inside the image keeps its texture.
    sign, tris = quad(1.5)
    b.node(mesh=b.mesh(sign[:, [0, 2, 1]] + [0, 3, -30], tris, blue, uv=[[0, 1], [0, 0], [1, 0], [1, 1]]))
    b.doc["cameras"] = [{"type": "perspective", "name": name, "perspective": {"yfov": 0.8, "znear": 0.1, "zfar": 5000}}
                        for name in ("near view", "far")]
    b.node(camera=0, translation=[0, 3, 6])
    b.node(camera=1, translation=[0, 60, 260], rotation=[-0.1045285, 0, 0, 0.9945219])
    return b.save(folder / "grove.glb")


def field(folder):
    """More copies than the stand-in budget can hold exactly, so cards take over."""
    b = Builder()
    ground, tris = quad(400)
    b.node(mesh=b.mesh(ground, tris, b.material((.6, .5, .3))))
    leaf = b.material((.1, .55, .1))
    rng = np.random.default_rng(9)
    spots = np.stack([rng.uniform(-380, 380, SHRUBS), np.zeros(SHRUBS), rng.uniform(-380, 380, SHRUBS)], 1)
    stand_in = b.node(root=False, mesh=b.mesh(*cone(120, .8, 1.6), leaf))
    b.node(mesh=b.mesh(*cone(400, .8, 1.6), leaf),
           extensions={"MSFT_lod": {"ids": [stand_in]}, **b.instancing(spots)})
    b.doc["cameras"] = [{"type": "perspective", "name": "overview", "perspective": {"yfov": 0.6, "znear": 0.1}}]
    b.node(camera=0, translation=[0, 12, 60], rotation=[-0.0871557, 0, 0, 0.9961947])
    return b.save(folder / "field.glb")


def records(cache, kind):
    return [line.split()[1:] for line in cache.read_text().splitlines() if line.startswith(kind + " ")]


def run(*args, optional=(), **kw):
    """Return stdout, or None when the failure names an optional capability this machine lacks."""
    proc = subprocess.run([str(a) for a in args], capture_output=True, text=True,
                          env=dict(os.environ, VERA_USD_PYTHON=python), **kw)
    if proc.returncode and any(text in proc.stdout + proc.stderr for text in optional):
        return None
    assert proc.returncode == 0, f"{args} exited {proc.returncode}\n{proc.stdout}\n{proc.stderr}"
    return proc.stdout


def render(bench, scene, camera, image, *extra, optional=()):
    out = run(bench, "--scene", scene, "--camera", camera, "--width", 192, "--height", 108, "--fixed",
              "--frames", 3, "--warmup", 3, "--settle-ms", 500, "--ram-mib", 2048, "--vram-mib", 1024,
              "--image", image, *extra, optional=optional)
    if out is None:
        return None
    return np.frombuffer(image.read_bytes()[-192 * 108 * 3:], "u1").reshape(108, 192, 3).astype(int)


def test(stream, bench, folder):
    folder.mkdir(parents=True, exist_ok=True)
    source = grove(folder)
    cache = folder / "cache" / "grove.vera"
    run(stream, "prepare", source, cache)
    report = run(stream, "inspect", cache)
    assert "complete=1 groups=1/1" in report, report
    assert [c[0] for c in records(cache, "camera")] == ["near_view", "far"], report

    meshes = {int(m[0]): (int(m[2]), int(m[3]) // 3) for m in records(cache, "mesh")}
    cells = records(cache, "cell")
    placed = np.fromfile(str(cache) + ".inst", INSTANCE)
    # Four prototypes, each stored once however often it is placed.
    assert sorted(np.unique(placed["id"], return_counts=True)[1]) == [1, 1, 2, TREES], placed["id"]
    tree_page = int(np.bincount(placed["id"]).argmax())
    assert meshes[tree_page][1] == 96, meshes
    # MSFT_screencoverage splits the grove into small cells, so that each switches near
    # the distance its author asked for. Every cell's stand-in is the authored
    # four-sided level under each of its placements, not a reduction.
    offsets = np.cumsum([0] + [int(c[-1]) for c in cells])
    grove_cells = [c for c, start in zip(cells, offsets) if placed["id"][start] == tree_page]
    assert len(grove_cells) > 8 and sum(int(c[-1]) for c in grove_cells) == TREES, grove_cells
    assert all(meshes[int(c[5])][1] == 4 * int(c[-1]) for c in grove_cells), (grove_cells, meshes)
    # Placements keep their own scale and position.
    m = placed["m"][placed["id"] == tree_page]
    assert sorted(np.round(m[:, 0, 0], 4)) == [1.0] * (TREES - 1) + [2.0]
    assert np.abs(m[:, :, 3]).max() > 20
    # A tree spans a quarter of a 1080-pixel view when the two-pixel error threshold
    # is reached. The one tree of twice the size switches at twice the distance.
    radius = float(np.linalg.norm([3, 6, 3])) / 2
    errors = sorted({round(float(c[4]), 6) for c in grove_cells})
    np.testing.assert_allclose(errors, np.array([1, 2]) * 4 * radius / (COVERAGE[0] * 1080), rtol=1e-4)
    # The textured sign keeps a shared texture record. Nothing here is a cutout.
    assert len(records(cache, "texture")) == 1 and not records(cache, "impostor")

    validate = ["--validate"]
    if render(bench, cache, "far", folder / "probe.ppm", *validate, optional=["VkResult -6", "VkResult -7"]) is None:
        print("Khronos validation layer unavailable, running without it")
        validate = []
    trace = folder / "trace.csv"
    green = lambda rgb: ((rgb[..., 1] > rgb[..., 0] + 12) & (rgb[..., 1] > rgb[..., 2] + 12)).mean()
    resident = {}
    for camera in ("far", "near_view"):
        rgb = render(bench, cache, camera, folder / f"{camera}.ppm", *validate, "--csv", trace)
        assert green(rgb) > 0.002, f"{camera} shows no trees"
        with trace.open(newline="") as f:
            rows = list(csv.DictReader(f))
        assert all(int(r["upload_failures"]) == 0 for r in rows)
        resident[camera] = int(rows[-1]["resident_pages"])
    # From 260 m every cell shows its stand-in. Only the ground, which is its own
    # stand-in, loads its page. Up close the tree page is loaded and instanced.
    assert resident["far"] == len(cells) + 1, resident
    assert resident["near_view"] > resident["far"], resident
    rt = render(bench, cache, "near_view", folder / "near-rt.ppm", *validate, "--rt", 15, optional=["ray quer"])
    if rt is None:
        print("ray queries unavailable, skipping the ray traced view")
    else:
        assert green(rt) > 0.05

    # Opening the file directly reuses the finished cache without a second import.
    stamp = Path(str(cache) + ".geo").stat().st_mtime_ns
    run(bench, "--scene", source, "--scene-cache", cache, "--camera", "far", "--width", 192, "--height", 108,
        "--frames", 3, "--warmup", 1, "--fixed", "--wait-import", 60)
    assert stamp == Path(str(cache) + ".geo").stat().st_mtime_ns
    # An edited source is imported again.
    os.utime(source, ns=(1, 1))
    run(stream, "prepare", source, cache)
    assert stamp != Path(str(cache) + ".geo").stat().st_mtime_ns

    # Too many copies for the authored level: the island's crossed cards stand in.
    source = field(folder)
    cache = folder / "cache" / "field.vera"
    run(stream, "prepare", source, cache)
    placed = np.fromfile(str(cache) + ".inst", INSTANCE)
    assert len(placed) == SHRUBS + 1, len(placed)
    baked = records(cache, "impostor")
    assert baked and {tuple(r[1:]) for r in baked} == {("0", "96", "32")}, baked[:3]
    rgb = render(bench, cache, "overview", folder / "field.ppm", *validate)
    assert green(rgb) > 0.03, green(rgb)


if __name__ == "__main__":
    args = sys.argv[1:]
    if "--keep" in args:
        test(args[0], args[1], Path(args[args.index("--keep") + 1]))
    else:
        with tempfile.TemporaryDirectory(prefix="vera gltf ") as tmp:
            test(args[0], args[1], Path(tmp))
    print("glTF stream fixture ok")
