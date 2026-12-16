"""Exercise the public USD importer CLI and v3 cache without the island or a GPU."""

import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
STREAM = Path(sys.argv.pop(1)).absolute()
sys.path.insert(0, str(ROOT / "tools"))

# Use the converter's interpreter even when ctest invoked the system Python.
python = os.getenv("VERA_USD_PYTHON")
if not python:
    local = ROOT / ".deps/assets-venv/bin/python"
    python = str(local) if local.is_file() else sys.executable
if os.path.abspath(sys.executable) != os.path.abspath(python) and not os.getenv("_VERA_USD_TEST"):
    sys.exit(
        subprocess.call(
            [python, "-B", __file__, STREAM, *sys.argv[1:]], env=dict(os.environ, _VERA_USD_TEST="1")
        )
    )

try:
    import numpy as np
    from PIL import Image
    from pxr import Gf, Usd, UsdGeom, UsdLux
except ImportError:
    print("USD importer dependencies unavailable")
    sys.exit(77)

import usd_surface
from usd_subdivide import catmull_clark


def run(*args, ok=True, **env):
    proc = subprocess.run(
        [STREAM, *args],
        check=False,
        capture_output=True,
        text=True,
        env=dict(os.environ, VERA_USD_PYTHON=python) | env,
    )
    if (proc.returncode == 0) != ok:
        raise AssertionError(f"{args!r} exited {proc.returncode}\n{proc.stdout}\n{proc.stderr}")
    return proc.stdout


def quad(stage, name):
    m = UsdGeom.Mesh.Define(stage, name)
    m.CreatePointsAttr([(0, 0, 0), (100, 0, 0), (100, 100, 0), (0, 100, 0)])
    m.CreateFaceVertexCountsAttr([4])
    m.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
    m.CreateSubdivisionSchemeAttr("none")
    m.CreateDisplayColorPrimvar("faceVarying").Set([(1, 0, 0), (0, 1, 0), (0, 0, 1), (1, 1, 1)])
    return m


def create_scene(folder):
    # Reuse an external layer as both a native instance and point prototype.
    payload = Usd.Stage.CreateNew(str(folder / "geometry.usda"))
    root = UsdGeom.Xform.Define(payload, "/Panel")
    payload.SetDefaultPrim(root.GetPrim())
    quad(payload, "/Panel/Quad")
    payload.GetRootLayer().Save()
    source = folder / "test stage.usda"
    stage = Usd.Stage.CreateNew(str(source))
    UsdGeom.SetStageMetersPerUnit(stage, 0.01)
    UsdGeom.SetStageUpAxis(stage, "Z")
    native = UsdGeom.Xform.Define(stage, "/Native")
    native.AddTranslateOp().Set((100, 200, 300))
    native.AddScaleOp().Set((-1, 1, 1))
    native.GetPrim().GetPayloads().AddPayload("./geometry.usda")
    native.GetPrim().SetInstanceable(True)
    copies = UsdGeom.PointInstancer.Define(stage, "/Copies")
    proto = UsdGeom.Xform.Define(stage, "/Copies/Prototype")
    proto.GetPrim().GetReferences().AddReference("./geometry.usda")
    proto.AddTranslateOp().Set((50, 0, 0))
    copies.CreatePrototypesRel().SetTargets([proto.GetPath()])
    copies.CreateProtoIndicesAttr([0, 0, 0])
    copies.CreatePositionsAttr([(300, 0, 0), (999900, 0, 0), (500, 0, 0)])
    copies.CreateIdsAttr([5, 7, 9])
    copies.CreateInvisibleIdsAttr([7])
    camera = UsdGeom.Camera.Define(stage, "/TestCam")
    camera.AddTranslateOp().Set((100, 200, 300))
    camera.CreateFocalLengthAttr(25)
    camera.CreateVerticalApertureAttr(50)
    camera.CreateClippingRangeAttr(Gf.Vec2f(5, 5000))
    UsdLux.RectLight.Define(stage, "/Key").CreateIntensityAttr(3.0)
    Image.new("RGB", (4, 2), (255, 0, 0)).save(folder / "diffuse.png")
    sky = UsdLux.DomeLight.Define(stage, "/Sky")
    sky.CreateTextureFileAttr("./diffuse.png")
    stage.GetRootLayer().Save()
    return source


def records(cache, kind):
    return [line.split()[1:] for line in cache.read_text().splitlines() if line.startswith(kind + " ")]


def shard(path, suffix):
    return Path(str(path) + "." + suffix)


def instances(cache):
    stride = struct.Struct("<I12f")
    binary = shard(cache, "inst").read_bytes()
    result = []
    for *_, offset, count in records(cache, "cell"):
        for i in range(int(count)):
            mesh, *transform = stride.unpack_from(binary, int(offset) + i * stride.size)
            result.append((mesh, np.array(transform).reshape(3, 4)))
    return result


class CacheTests(unittest.TestCase):
    def test_resume_export_and_invalidation(self):
        with tempfile.TemporaryDirectory(prefix="vera usd ") as tmp:
            folder = Path(tmp)
            source = create_scene(folder)
            cache = folder / "test.vera"
            run("prepare", source, cache, "--preview")
            self.assertIn("complete=0", run("inspect", cache))
            run("export", cache, folder / "early.vera", ok=False)
            partial = shard(cache, "geo").read_bytes()
            self.assertTrue(partial)
            # Simulate a crash in the middle of appending a new chunk.
            with shard(cache, "geo").open("ab") as f:
                f.write(b"unpublished data")
            run("prepare", source, cache)
            report = run("inspect", cache)
            self.assertIn("complete=1", report)
            self.assertIn("camera TestCam", report)
            self.assertIn("rects=1", report)
            blob = shard(cache, "geo").read_bytes()
            self.assertTrue(blob.startswith(partial))
            self.assertNotIn(b"unpublished data", blob)
            self.assertTrue(json.loads(shard(cache, "state").read_text())["complete"])

            # The mirrored native placement, camera and clipped range are in meters.
            cam = records(cache, "camera")[0]
            np.testing.assert_allclose(
                np.array(cam[1:], float), [1, 3, -2, 1, 2, -2, 0, 0, -1, 90, 0.05, 50], atol=1e-5
            )
            self.assertTrue(records(cache, "rect"))
            sky = shard(cache, "sky").read_bytes()
            w, h = struct.unpack_from("<II", sky)
            self.assertEqual(len(sky), 8 + 20 * w * h)
            self.assertEqual(sky[8:12], bytes([255, 0, 0, 255]))
            # The masked id 7 would make this extent span almost 10 km.
            for cell in records(cache, "cell"):
                self.assertLess(max(abs(float(x)) for x in cell[:4]), 20)
            native, a, b = sorted(instances(cache), key=lambda item: item[1][0, 3])
            self.assertLess(np.linalg.det(native[1][:, :3]), 0)
            np.testing.assert_allclose(native[1][:, 3], [1, 3, -2])
            self.assertEqual(a[0], b[0])
            np.testing.assert_allclose([a[1][0, 3], b[1][0, 3]], [3.5, 5.5])

            # Warm opens leave completed shards in place. Editing a payload alone
            # must invalidate linked data, even if the root file is untouched.
            mtime = shard(cache, "geo").stat().st_mtime_ns
            run("prepare", source, cache)
            self.assertEqual(mtime, shard(cache, "geo").stat().st_mtime_ns)
            payload = Usd.Stage.Open(str(folder / "geometry.usda"))
            m = UsdGeom.Mesh(payload.GetPrimAtPath("/Panel/Quad"))
            m.GetDisplayColorAttr().Set([(0, 0.25, 0)] * 4)
            payload.GetRootLayer().Save()
            run("prepare", source, cache)
            self.assertNotEqual(blob, shard(cache, "geo").read_bytes())
            Image.new("RGB", (4, 2), (0, 255, 0)).save(folder / "diffuse.png")
            run("prepare", source, cache)
            self.assertEqual(shard(cache, "sky").read_bytes()[8:12], bytes([0, 255, 0, 255]))

            portable = folder / "portable" / "new.vera"
            run("export", cache, portable)
            source.unlink()
            self.assertIn("complete=1", run("inspect", portable, VERA_USD_PYTHON="/missing/python"))
            self.assertFalse(shard(portable, "state").exists())
            for suffix in ("geo", "inst", "tex", "sky"):
                self.assertEqual(shard(portable, suffix).read_bytes(), shard(cache, suffix).read_bytes())
            # A truncated geometry file must fail before a GPU allocation.
            shard(portable, "geo").write_bytes(b"")
            run("inspect", portable, ok=False)

    def test_nested_implicit_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, cache = Path(tmp) / "nested.usdc", Path(tmp) / "nested.vera"
            stage = Usd.Stage.CreateNew(str(source))
            UsdGeom.SetStageMetersPerUnit(stage, 1)
            UsdGeom.SetStageUpAxis(stage, "Y")
            parent = UsdGeom.PointInstancer.Define(stage, "/Parent")
            child = UsdGeom.PointInstancer.Define(stage, "/Parent/Child")
            leaf = quad(stage, "/Parent/Child/Leaf")
            leaf.AddTranslateOp().Set((1, 0, 0))
            child.AddTranslateOp().Set((2, 0, 0))
            for instancer, prototype, offsets in [(parent, child, (10, 20)), (child, leaf, (500, 4))]:
                instancer.CreatePrototypesRel().SetTargets([prototype.GetPath()])
                instancer.CreateProtoIndicesAttr([0, 0])
                instancer.CreatePositionsAttr([(x, 0, 0) for x in offsets])
            child.CreateInvisibleIdsAttr([0])
            stage.GetRootLayer().Save()
            run("prepare", source, cache)
            a, b = instances(cache)
            self.assertEqual(a[0], b[0])
            np.testing.assert_allclose(sorted([a[1][0, 3], b[1][0, 3]]), [17, 27])

    def test_subdivision_and_texture_corners(self):
        # A quad followed by a triangle is four subquads followed by
        # three Ptex faces. The shared edge must have one midpoint.
        points = [[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0], [2, 0.5, 0]]
        counts, ids = np.array([4, 3]), np.array([0, 1, 2, 3, 1, 4, 2])
        rgb = np.array([[1, 0, 0]] * 4 + [[0, 1, 0]] * 3)
        pts, indices, colors = catmull_clark(points, counts, ids, rgb)
        self.assertEqual(pts.shape, (13, 3))
        self.assertEqual(indices.shape, (28,))
        self.assertEqual(indices[5], indices[25])
        np.testing.assert_array_equal(colors, np.repeat(rgb, 4, axis=0))
        image = np.zeros((12, 12, 4), dtype="u1")
        with (
            patch.object(usd_surface, "_surface_map", return_value="sample.ptx"),
            patch.object(usd_surface, "_tiles", return_value=(image, 2, 6)),
        ):
            page = usd_surface.atlas(None, counts, ids, True)
            u, v = usd_surface._unpack(page[0])
            np.testing.assert_allclose(u[:, 0] * 12, [1, 5, 5, 1, 7, 1, 7], atol=1e-3)
            np.testing.assert_allclose(v[:, 0] * 12, [1, 1, 5, 5, 1, 7, 7], atol=1e-3)
            flags, out = usd_surface.merge_atlases([page, None, page])
            self.assertIsNone(flags[1])
            self.assertEqual(out.shape, (12, 24, 4))
            u2, v2 = usd_surface._unpack(flags[2])
            np.testing.assert_allclose(u2, (u + 1) / 2, atol=1e-4)
            np.testing.assert_allclose(v2, v, atol=1e-4)

    def test_impostor_cards(self):
        import usd_stream

        usd_stream.lib = usd_stream.native()
        # A flat green leaf in the XZ plane with a hole-free top view. Seen along X
        # or Z it is edge-on, so only the top card may survive.
        v = np.zeros(4, usd_stream.VERTEX)
        v["p"] = [[0, 0, 0], [2, 0, 0], [2, 0, 1], [0, 0, 1]]
        v["n"][:, 1] = 1
        v["color"] = usd_stream.color32(np.array([0.0, 0.5, 0.0]))
        idx = np.array([[0, 1, 2], [2, 3, 0]], np.uint32)
        quads, tris, pixels = usd_stream.cards(v, idx)
        r = usd_stream.CARD_TEXELS
        self.assertEqual(pixels.shape, (r, 3 * r, 4))
        self.assertEqual((len(quads), tris.shape), (4, (2, 3)))
        top = pixels[:, 2 * r :]
        self.assertTrue((top[1:-1, 1:-1, 3] == 255).all())
        self.assertGreater(int(top[r // 2, r // 2, 1]), 150)  # sRGB-encoded linear 0.5
        self.assertEqual(int(top[r // 2, r // 2, 0]), 0)
        np.testing.assert_allclose(quads["p"][:, 1], 0, atol=0.05)
        u, t = usd_surface._unpack(quads["flags"])
        self.assertTrue((u > 2 / 3).all() and (u < 1).all() and (t > 0).all() and (t < 1).all())
        # A tetrahedron is visible from every axis and keeps all three cards.
        v = np.zeros(4, usd_stream.VERTEX)
        v["p"] = [[0, 0, 0], [1, 0, 0], [0, 1, 0], [0, 0, 1]]
        v["color"] = 0xFF808080
        quads, tris, pixels = usd_stream.cards(v, np.array([[0, 2, 1], [0, 1, 3], [0, 3, 2], [1, 2, 3]], np.uint32))
        self.assertEqual((len(quads), len(tris)), (12, 6))
        for view in range(3):
            alpha = pixels[:, view * r : (view + 1) * r, 3]
            self.assertTrue(0.3 < (alpha > 127).mean() < 0.7)  # a triangle fills half its tile
        # Water keeps its real surface.
        v["flags"] = 1
        self.assertIsNone(usd_stream.cards(v, idx))


if __name__ == "__main__":
    unittest.main()
