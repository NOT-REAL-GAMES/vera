"""Build a miniature stage with the Moana Island layout and run it through the importer and renderer.

The real dataset cannot be redistributed. This fixture reproduces its prim
paths, payloads, native instances, nested point instancers, curves, cameras
and lights at toy scale, so the island code path has a regression test.
Usage: usd_island.py VERA_STREAM VERA_BENCH [--keep DIR]
"""

import csv
import os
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
    from pxr import Gf, Sdf, Usd, UsdGeom, UsdLux, Vt
except ImportError:
    print("USD importer dependencies unavailable")
    sys.exit(77)

TERRAIN = ["isBeach", "isCoastline", "isMountainA", "isMountainB", "isDunesA", "isDunesB"]
CAMERAS = ["shotCam", "birdseyeCam", "beachCam", "dunesACam", "grassCam", "palmsCam", "rootsCam"]
PALMS, FRONDS, ROCKS, BOULDERS = 12, 6, 40, 14


def grid(stage, path, origin, size, n, height, color, scheme="catmullClark"):
    """A quad heightfield in centimeters, Y up."""
    x, z = np.meshgrid(np.linspace(0, size, n + 1), np.linspace(0, size, n + 1), indexing="ij")
    y = height * np.sin(x / size * 3.1) * np.cos(z / size * 2.3)
    points = np.stack([x + origin[0], y + origin[1], z + origin[2]], -1).reshape(-1, 3)
    i, j = np.meshgrid(np.arange(n), np.arange(n), indexing="ij")
    a = (i * (n + 1) + j).ravel()
    quads = np.stack([a, a + 1, a + n + 2, a + n + 1], 1)
    mesh = UsdGeom.Mesh.Define(stage, path)
    mesh.CreatePointsAttr(Vt.Vec3fArray.FromNumpy(points.astype("f")))
    mesh.CreateFaceVertexCountsAttr(Vt.IntArray.FromNumpy(np.full(len(quads), 4, "i4")))
    mesh.CreateFaceVertexIndicesAttr(Vt.IntArray.FromNumpy(quads.ravel().astype("i4")))
    mesh.CreateSubdivisionSchemeAttr(scheme)
    mesh.CreateDisplayColorPrimvar("constant").Set([color])
    return mesh


def layer(folder, name, root):
    stage = Usd.Stage.CreateNew(str(folder / name))
    stage.SetDefaultPrim(UsdGeom.Xform.Define(stage, root).GetPrim())
    UsdGeom.SetStageUpAxis(stage, "Y")
    UsdGeom.SetStageMetersPerUnit(stage, 0.01)
    return stage


def create(folder):
    """Write island.usda and its payload layers. Returns the root layer path."""
    folder.mkdir(parents=True, exist_ok=True)
    for k, name in enumerate(TERRAIN + ["osOcean"]):
        part = layer(folder, f"{name}.usda", "/part")
        if name == "osOcean":
            # Two authored wave sheets, slightly above the importer's temporary sea plane.
            for mesh in ("ocean_geo", "ocean_geo1"):
                grid(part, f"/part/{mesh}", (-30000, -10, -30000), 60000, 24, 6, (0.04, 0.3, 0.4), "none")
        else:
            x, z = (k % 3 - 1.5) * 4000, (k // 3 - 1) * 4000
            grid(part, "/part/terrain", (x, 40, z), 4000, 20, 150 + 250 * (k in (2, 3)), (0.7, 0.62, 0.42))
        part.GetRootLayer().Save()

    palm = layer(folder, "palm.usda", "/palm")
    trunk = UsdGeom.Mesh.Define(palm, "/palm/trunk")
    r, h = 15.0, 600.0
    ring = [(r * np.cos(t), r * np.sin(t)) for t in np.linspace(0, 2 * np.pi, 7)[:-1]]
    trunk.CreatePointsAttr([Gf.Vec3f(x, y, z) for y in (0, h) for x, z in ring])
    trunk.CreateFaceVertexCountsAttr([4] * 6)
    trunk.CreateFaceVertexIndicesAttr([v for i in range(6) for v in (i, (i + 1) % 6, 6 + (i + 1) % 6, 6 + i)])
    trunk.CreateSubdivisionSchemeAttr("none")
    trunk.CreateDisplayColorPrimvar("constant").Set([(0.3, 0.2, 0.1)])
    # Fronds are a nested point instancer whose prototype mixes a mesh and B-spline curves.
    fronds = UsdGeom.PointInstancer.Define(palm, "/palm/fronds")
    UsdGeom.Xform.Define(palm, "/palm/fronds/frond")
    leaf = UsdGeom.Mesh.Define(palm, "/palm/fronds/frond/leaf")
    leaf.CreatePointsAttr([(0, 0, -12), (220, 30, -12), (220, 30, 12), (0, 0, 12)])
    leaf.CreateFaceVertexCountsAttr([4])
    leaf.CreateFaceVertexIndicesAttr([0, 1, 2, 3])
    leaf.CreateSubdivisionSchemeAttr("none")
    leaf.CreateDisplayColorPrimvar("constant").Set([(0.1, 0.5, 0.12)])
    veins = UsdGeom.BasisCurves.Define(palm, "/palm/fronds/frond/veins")
    veins.CreateTypeAttr("cubic")
    veins.CreateBasisAttr("bspline")
    veins.CreateCurveVertexCountsAttr([5, 5])
    veins.CreatePointsAttr([(x, 2 + x * 0.14, s * 6) for s in (-1, 1) for x in (0, 50, 110, 170, 220)])
    veins.CreateWidthsAttr([2.0])
    veins.CreateDisplayColorPrimvar("constant").Set([(0.3, 0.6, 0.2)])
    fronds.CreatePrototypesRel().SetTargets([Sdf.Path("/palm/fronds/frond")])
    fronds.CreateProtoIndicesAttr([0] * (FRONDS + 1))
    fronds.CreatePositionsAttr([(0, h, 0)] * (FRONDS + 1))
    turns = [Gf.Rotation(Gf.Vec3d(0, 1, 0), 360.0 * i / FRONDS).GetQuat() for i in range(FRONDS + 1)]
    fronds.CreateOrientationsAttr([Gf.Quath(q.GetReal(), *q.GetImaginary()) for q in turns])
    fronds.CreateIdsAttr(list(range(FRONDS + 1)))
    fronds.CreateInvisibleIdsAttr([FRONDS])  # duplicates frond 0 unless masked
    palm.GetRootLayer().Save()

    # Distinct dense props ring the cameras, so a small budget cannot hold every detail page.
    boulders = layer(folder, "boulders.usdc", "/boulders")
    for i in range(BOULDERS):
        a = 2 * np.pi * (i // 2) / len(CAMERAS)
        x, z = 6000 * np.sin(a) + 2100 * (i % 2) - 2000, 6000 * np.cos(a) - 1000
        grid(boulders, f"/boulders/b{i:02d}", (x, 55, z), 2000, 160, 60 + 5 * i, (0.35, 0.33, 0.3), "none")
    boulders.GetRootLayer().Save()

    source = folder / "island.usda"
    stage = Usd.Stage.CreateNew(str(source))
    UsdGeom.SetStageUpAxis(stage, "Y")
    UsdGeom.SetStageMetersPerUnit(stage, 0.01)
    UsdGeom.Xform.Define(stage, "/island")
    for name in TERRAIN:
        UsdGeom.Xform.Define(stage, f"/island/{name}/geometry")
        part = "beach_part" if name == "isBeach" else "main_part"
        stage.DefinePrim(f"/island/{name}/geometry/{part}", "Xform").GetPayloads().AddPayload(f"./{name}.usda")
    stage.DefinePrim("/island/osOcean/geometry", "Xform").GetPayloads().AddPayload("./osOcean.usda")
    rng = np.random.default_rng(7)
    UsdGeom.Xform.Define(stage, "/island/isPalmRig")
    for i in range(PALMS):
        tree = UsdGeom.Xform.Define(stage, f"/island/isPalmRig/palm{i:02d}")
        tree.AddTranslateOp().Set(Gf.Vec3d(*(rng.uniform(-3000, 3000, 3) * [1, 0, 1] + [0, 60, 0])))
        tree.AddRotateYOp().Set(float(rng.uniform(0, 360)))
        tree.GetPrim().GetReferences().AddReference("./palm.usda")
        tree.GetPrim().SetInstanceable(True)
    hidden = UsdGeom.Xform.Define(stage, "/island/isPalmRig/hidden")
    hidden.GetPrim().GetReferences().AddReference("./palm.usda")
    hidden.CreateVisibilityAttr("invisible")
    stage.DefinePrim("/island/isIronwoodA1", "Xform").GetReferences().AddReference("./boulders.usdc")
    rocks = UsdGeom.PointInstancer.Define(stage, "/island/isLavaRocks")
    UsdGeom.Scope.Define(stage, "/island/isLavaRocks/protos")
    for k in range(2):
        rock = UsdGeom.Mesh.Define(stage, f"/island/isLavaRocks/protos/rock{k}")
        s = 30.0 + 25 * k
        rock.CreatePointsAttr([(0, s, 0), (-s, 0, -s), (s, 0, -s), (s, 0, s), (-s, 0, s)])
        rock.CreateFaceVertexCountsAttr([3, 3, 3, 3])
        rock.CreateFaceVertexIndicesAttr([0, 2, 1, 0, 3, 2, 0, 4, 3, 0, 1, 4])
        rock.CreateSubdivisionSchemeAttr("none")
        rock.CreateDisplayColorPrimvar("constant").Set([(0.12, 0.11, 0.1)])
    rocks.CreatePrototypesRel().SetTargets([f"/island/isLavaRocks/protos/rock{k}" for k in range(2)])
    rocks.CreateProtoIndicesAttr([i % 2 for i in range(ROCKS)])
    rocks.CreatePositionsAttr([Gf.Vec3f(*map(float, p)) for p in rng.uniform(-4000, 4000, (ROCKS, 3)) * [1, 0, 1] + [0, 50, 0]])
    rocks.CreateScalesAttr([Gf.Vec3f(float(s)) for s in rng.uniform(0.5, 2, ROCKS)])

    UsdGeom.Xform.Define(stage, "/island/cam")
    for i, name in enumerate(CAMERAS):
        cam = UsdGeom.Camera.Define(stage, f"/island/cam/{name}")
        angle = 360.0 * i / len(CAMERAS)
        high = 9000 if name == "birdseyeCam" else 500 + 150 * i
        cam.AddRotateYOp().Set(angle)
        cam.AddTranslateOp().Set(Gf.Vec3d(0, high, 7000 if name != "birdseyeCam" else 2000))
        cam.AddRotateXOp().Set(-70.0 if name == "birdseyeCam" else -6.0)
        cam.CreateFocalLengthAttr(20.0 + 5 * i)
        cam.CreateVerticalApertureAttr(24.0)
        cam.CreateClippingRangeAttr(Gf.Vec2f(10, 1e7))
    UsdGeom.Xform.Define(stage, "/island/lights")
    Image.new("RGB", (8, 4), (130, 170, 235)).save(folder / "sky_vis.png")
    dome = UsdLux.DomeLight.Define(stage, "/island/lights/skyDome")
    dome.CreateTextureFileAttr("./sky_vis.png")
    sun = UsdLux.RectLight.Define(stage, "/island/lights/sun_quad")
    sun.AddTranslateOp().Set(Gf.Vec3d(40000, 90000, 30000))
    sun.AddRotateYOp().Set(53.0)
    sun.AddRotateXOp().Set(-61.0)
    sun.CreateWidthAttr(8000)
    sun.CreateHeightAttr(8000)
    sun.CreateIntensityAttr(500.0)
    fill = UsdLux.RectLight.Define(stage, "/island/lights/fill")
    fill.AddTranslateOp().Set(Gf.Vec3d(0, 900, 0))
    fill.AddRotateXOp().Set(-90.0)
    fill.CreateIntensityAttr(4.0)
    stage.GetRootLayer().Save()
    return source


def meadow(folder, count=20000):
    """One tuft instanced often enough that its stand-in must be baked impostor cards."""
    folder.mkdir(parents=True, exist_ok=True)
    source = folder / "meadow.usda"
    stage = Usd.Stage.CreateNew(str(source))
    UsdGeom.SetStageUpAxis(stage, "Y")
    UsdGeom.SetStageMetersPerUnit(stage, 1)
    grid(stage, "/ground", (-60, 0, -60), 120, 4, 0, (0.5, 0.4, 0.3), "none")
    field = UsdGeom.PointInstancer.Define(stage, "/field")
    x, y = np.meshgrid(np.linspace(-0.4, 0.4, 9), np.linspace(0, 1.5, 9), indexing="ij")
    points = np.stack([x * (1.6 - y), y, 0.3 * np.sin(4 * y) + 0 * x], -1).reshape(-1, 3)
    i, j = np.meshgrid(np.arange(8), np.arange(8), indexing="ij")
    a = (i * 9 + j).ravel()
    quads = np.stack([a, a + 1, a + 10, a + 9], 1)
    tuft = UsdGeom.Mesh.Define(stage, "/field/tuft")
    tuft.CreatePointsAttr(Vt.Vec3fArray.FromNumpy(points.astype("f")))
    tuft.CreateFaceVertexCountsAttr(Vt.IntArray.FromNumpy(np.full(len(quads), 4, "i4")))
    tuft.CreateFaceVertexIndicesAttr(Vt.IntArray.FromNumpy(quads.ravel().astype("i4")))
    tuft.CreateSubdivisionSchemeAttr("none")
    tuft.CreateDisplayColorPrimvar("constant").Set([(0.1, 0.55, 0.1)])
    rng = np.random.default_rng(3)
    spots = rng.uniform(-55, 55, (count, 3)) * [1, 0, 1]
    field.CreatePrototypesRel().SetTargets(["/field/tuft"])
    field.CreateProtoIndicesAttr(Vt.IntArray.FromNumpy(np.zeros(count, "i4")))
    field.CreatePositionsAttr(Vt.Vec3fArray.FromNumpy(spots.astype("f")))
    cam = UsdGeom.Camera.Define(stage, "/overview")
    cam.AddTranslateOp().Set(Gf.Vec3d(0, 45, 110))
    cam.AddRotateXOp().Set(-22.0)
    cam.CreateFocalLengthAttr(24.0)
    cam.CreateVerticalApertureAttr(24.0)
    cam.CreateClippingRangeAttr(Gf.Vec2f(0.1, 5000))
    stage.GetRootLayer().Save()
    return source


def test_impostors(stream, bench, folder, validate):
    source = meadow(folder / "meadow")
    cache = folder / "meadow-cache" / "meadow.vera"
    run(stream, "prepare", source, cache)
    baked = records(cache, "impostor")
    assert baked, "the instanced tuft was not baked into impostor cards"
    # Every cell shares the one atlas of three 32 x 32 views.
    assert {tuple(r[1:]) for r in baked} == {("0", "96", "32")}, baked[:3]
    assert Path(str(cache) + ".tex").stat().st_size == 96 * 32 * 4
    portable = folder / "meadow-portable" / "meadow.vera"
    run(stream, "export", cache, portable)
    image = folder / "meadow.ppm"
    for mode in ([], ["--rt", 15]):
        out = run(bench, "--scene", portable, "--camera", "overview", "--width", 192, "--height", 108,
                  "--fixed", *validate, "--frames", 3, "--warmup", 3, "--settle-ms", 300, "--image", image,
                  *mode, optional=["ray quer"] if mode else ())
        if out is None:
            continue
        rgb = np.frombuffer(image.read_bytes()[-192 * 108 * 3:], "u1").reshape(108, 192, 3).astype(int)
        green = (rgb[..., 1] > rgb[..., 0] + 12) & (rgb[..., 1] > rgb[..., 2] + 12)
        ground = (rgb[..., 0] > rgb[..., 2] + 8) & ~green
        # Cutout cards show tufts with the ground visible between them. Opaque quads
        # would hide it, and a broken alpha test would leave no vegetation.
        assert green.mean() > 0.03 and ground.mean() > 0.03, (mode, green.mean(), ground.mean())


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


def test(stream, bench, folder):
    source = create(folder / "usd")
    cache = folder / "cache" / "island.vera"

    # USD-2: the preview is navigable before any vegetation is converted.
    run(stream, "prepare", source, cache, "--preview")
    report = run(stream, "inspect", cache)
    assert "complete=0" in report and "groups=0/" in report, report
    assert sorted(c[0] for c in records(cache, "camera")) == sorted(CAMERAS), report
    proxies = records(cache, "cell")
    assert len(proxies) == len(TERRAIN) + 1 and all(c[-1] == "0" for c in proxies), proxies
    assert records(cache, "sun") and [r[0] for r in records(cache, "rect")] == ["fill"]
    # shotCam is 5 m up, 70 m back from the origin, in meters.
    shot = next(c for c in records(cache, "camera") if c[0] == "shotCam")
    np.testing.assert_allclose(np.array(shot[1:4], float), [0, 5, 70], atol=1e-3)
    shot = [bench, "--scene", cache, "--camera", "shotCam", "--width", 192, "--height", 108,
            "--frames", 4, "--warmup", 2, "--fixed", "--image", folder / "preview.ppm"]
    # Validate wherever the Khronos layer is installed. Its absence is not a renderer failure.
    validate = ["--validate"]
    out = run(*shot, *validate, optional=["VkResult -6", "VkResult -7"])
    if out is None:
        print("Khronos validation layer unavailable, running without it")
        validate, out = [], run(*shot)
    assert "pipeline=streamed" in out, out

    # USD-3: every top-level group is accounted for and the startup proxies are retired.
    run(stream, "prepare", source, cache)
    report = run(stream, "inspect", cache)
    groups = len(TERRAIN) + 4
    assert f"complete=1 groups={groups}/{groups}" in report, report
    coarse = {int(c[5]) for c in records(cache, "cell")}
    assert not coarse & set(range(1, len(TERRAIN) + 2)), "startup proxy survived its replacement"
    placements = sum(int(c[-1]) for c in records(cache, "cell"))
    # Each palm places a trunk page and FRONDS masked fronds. The invisible palm contributes nothing.
    pages = -(-BOULDERS * 160 * 160 * 2 // 160000)  # merged boulder pages, one placement each
    assert placements == len(TERRAIN) + 1 + PALMS * (1 + FRONDS) + ROCKS + pages, placements
    assert (Path(str(cache) + ".sky")).stat().st_size == 8 + 20 * 1024 * 512

    # USD-5/6: every authored camera, raster and ray traced, under Khronos validation.
    base = [bench, "--scene", cache, "--width", 192, "--height", 108, "--fixed", *validate,
            "--ram-mib", 2048, "--vram-mib", 1024]
    images = set()
    for name in CAMERAS:
        image = folder / f"{name}.ppm"
        run(*base, "--camera", name, "--frames", 3, "--warmup", 3, "--settle-ms", 500, "--image", image)
        pixels = image.read_bytes()
        assert len(set(pixels[-192 * 108 * 3:])) > 8, f"{name} rendered a flat image"
        images.add(pixels)
    assert len(images) == len(CAMERAS)
    trace = folder / "cuts.csv"
    for mode in ([], ["--rt", 15]):
        out = run(*base, *mode, "--island-route", "cuts", "--frames", 14, "--warmup", 2, "--csv", trace,
                  optional=["ray quer"] if mode else ())
        if out is None:
            print("ray queries unavailable, skipping the ray traced route")
            continue
        with trace.open(newline="") as f:
            rows = list(csv.DictReader(f))
        assert len(rows) == 14 and all(r["complete"] == "1" and int(r["active_instances"]) for r in rows)
        assert all(int(r["upload_failures"]) == 0 for r in rows)

    # Bounded residency: a budget too small for every detail page must still render each
    # cut, drop pages behind the camera and read them back on return. Streaming is
    # asynchronous, so lengthen the route until a fast GPU has given it time to happen.
    frames = 28
    while True:
        run(bench, "--scene", cache, "--width", 192, "--height", 108, "--fixed", *validate,
            "--ram-mib", 48, "--vram-mib", 256, "--island-route", "cuts", "--frames", frames,
            "--warmup", 6, "--settle-ms", 1500, "--csv", trace)
        with trace.open(newline="") as f:
            rows = list(csv.DictReader(f))
        assert all(int(r["upload_failures"]) == 0 and int(r["active_instances"]) for r in rows)
        assert max(int(r["vram"]) for r in rows) <= 256 << 20
        if int(rows[-1]["evictions"]) and int(rows[-1]["reloads"]):
            break
        frames *= 4
        assert frames < 200000, "no eviction and reload under the constrained budget"

    test_impostors(stream, bench, folder, validate)

    # Opening the stage directly reuses the finished cache and needs no second import.
    stamp = Path(str(cache) + ".geo").stat().st_mtime_ns
    run(bench, "--scene", source, "--scene-cache", cache, "--camera", "rootsCam", "--width", 192,
        "--height", 108, "--frames", 3, "--warmup", 1, "--fixed", "--wait-import", 60)
    assert stamp == Path(str(cache) + ".geo").stat().st_mtime_ns
    # A cold direct open streams the conversion behind rendering and completes.
    cold = folder / "cold" / "island.vera"
    out = run(bench, "--scene", source, "--scene-cache", cold, "--camera", "shotCam", "--width", 192,
              "--height", 108, "--frames", 3, "--warmup", 1, "--fixed", "--wait-import", 120)
    assert "complete=1" in run(stream, "inspect", cold), out


if __name__ == "__main__":
    args = sys.argv[1:]
    if "--keep" in args:
        test(args[0], args[1], Path(args[args.index("--keep") + 1]))
    else:
        with tempfile.TemporaryDirectory(prefix="vera island ") as tmp:
            test(args[0], args[1], Path(tmp))
    print("island fixture ok")
