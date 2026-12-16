"""Material, light and camera extraction for the independent USD importer."""

import ctypes as ct
import math
import os
import struct
import warnings
from functools import lru_cache
from pathlib import Path

import numpy as np
from pxr import UsdGeom, UsdShade

# Populated for the background importer's dependency journal.
dependencies: set[str] = set()


def _unit(v):
    return v / max(1e-14, np.linalg.norm(v))


def _line(key, *columns):
    return " ".join([key, *(f"{x:.10g}" for x in columns)])


def metadata(stage, basis, dest=None):
    """Read composed world transforms. The basis converts USD units and up axis once."""
    result, domes = [], []
    xf = UsdGeom.XformCache()
    scale = UsdGeom.GetStageMetersPerUnit(stage)
    for prim in stage.Traverse():
        kind = prim.GetTypeName()
        if kind not in ("Camera", "RectLight", "DistantLight", "DomeLight"):
            continue
        if UsdGeom.Imageable(prim).ComputeVisibility() == UsdGeom.Tokens.invisible:
            continue
        matrix = basis @ np.asarray(xf.GetLocalToWorldTransform(prim)).T
        pos, z = matrix[:3, 3], _unit(matrix[:3, 2])
        name = prim.GetName()
        if kind == "Camera":
            camera = UsdGeom.Camera(prim)
            lens = camera.GetFocalLengthAttr().Get()
            aperture = camera.GetVerticalApertureAttr().Get()
            fov = math.degrees(2 * math.atan2(aperture, 2 * lens))
            near, far = camera.GetClippingRangeAttr().Get()
            up = _unit(matrix[:3, 1])
            result.append(
                _line(f"camera {name}", *pos, *(pos - z), *up, fov, max(1e-4, near * scale), far * scale)
            )
            continue

        def value(attr, default, prim=prim):
            val = prim.GetAttribute("inputs:" + attr).Get()
            return default if val is None else val

        rgb = (
            np.array(value("color", (1.0, 1.0, 1.0))) * value("intensity", 1.0) * 2 ** value("exposure", 0.0)
        )
        if kind == "DomeLight":
            tex = value("texture:file", None)
            if tex and tex.resolvedPath:
                dependencies.add(tex.resolvedPath)
                domes.append((tex.resolvedPath, matrix[:3, :3], rgb))
        elif kind == "DistantLight":
            result.append(_line("sun", *z, *rgb))
        else:
            width, height = np.linalg.norm(matrix[:3, :2], axis=0) * [
                value("width", 1.0),
                value("height", 1.0),
            ]
            if "sun_quad" in name.lower():
                # The island authors use a distant rectangle for the key. Integrate its
                # apparent solid angle at the stage origin into directional irradiance.
                solid = width * height * max(0.0, np.dot(_unit(pos), z)) / max(np.dot(pos, pos), 1e-8)
                result.append(_line("sun", *z, *(rgb * solid)))
            else:
                result.append(_line(f"rect {name}", *pos, *(-z), width, height, *rgb))

    if dest is not None and domes:
        _sky(Path(str(dest) + ".sky"), domes)
        result.append("sky")
    return result


def _linear(rgb):
    return np.where(rgb < 0.04045, rgb / 12.92, ((rgb + 0.055) / 1.055) ** 2.4)


def _sky(dest, domes, w=1024, h=512):
    """Bake world-space equirectangular maps. Camera sky is sRGB, lighting remains HDR."""
    from PIL import Image

    def decode(dome):
        path, frame, gain = dome
        if path.lower().endswith(".exr"):
            import OpenEXR

            with OpenEXR.File(path, separate_channels=True) as file:
                image = np.stack(
                    [
                        np.asarray(
                            Image.fromarray(file.channels()[c].pixels.astype("f")).resize(
                                (w, h), Image.Resampling.BOX
                            )
                        )
                        for c in "RGB"
                    ],
                    axis=-1,
                )
        else:
            # The supplied camera map is 16k, above Pillow's warning threshold.
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", Image.DecompressionBombWarning)
                with Image.open(path) as source:
                    image = _linear(
                        np.asarray(source.convert("RGB").resize((w, h), Image.Resampling.BOX), dtype="f")
                        / 255
                    )
        u = ((np.arange(w) + 0.5) / w - 0.5) * (2 * np.pi)
        v = ((np.arange(h) + 0.5) / h)[:, None] * np.pi
        world = np.stack(np.broadcast_arrays(np.sin(u) * np.sin(v), np.cos(v), -np.cos(u) * np.sin(v)), -1)
        local = world @ (frame / np.linalg.norm(frame, axis=0))
        # Pixar lat-long convention: center +Z, north +Y.
        x = np.floor((np.arctan2(-local[:, :, 0], local[:, :, 2]) / (2 * np.pi) + 0.5) * w).astype(int) % w
        y = np.clip(np.arccos(np.clip(local[:, :, 1], -1, 1)) * h / np.pi, 0, h - 1).astype(int)
        return np.maximum(image[y, x] * gain, 0)

    light = next((d for d in domes if d[0].lower().endswith(".exr")), domes[0])
    camera = next((d for d in domes if "vis" in Path(d[0]).stem.lower()), light)
    try:
        env = decode(light)
    except ImportError:
        if camera is light:
            raise RuntimeError("OpenEXR is required for this environment map")
        warnings.warn("OpenEXR unavailable, using visible sky as lighting")
        env = decode(camera)
    sky = env if camera is light else decode(camera)
    rgb = np.where(sky < 0.0031308, sky * 12.92, 1.055 * sky ** (1 / 2.4) - 0.055)
    out = np.full((h, w, 4), 255, dtype="u1")
    out[:, :, :3] = np.rint(np.clip(rgb, 0, 1) * 255)
    hdr = np.ones((h, w, 4), dtype="<f4")
    hdr[:, :, :3] = env
    temp = dest.with_suffix(".sky.tmp")
    with temp.open("wb") as f:
        f.write(struct.pack("<II", w, h))
        out.tofile(f)
        hdr.tofile(f)
    temp.replace(dest)


def _binding(mesh):
    return UsdShade.MaterialBindingAPI(mesh.GetPrim()).ComputeBoundMaterial()[0]


def _constant(mesh):
    material = _binding(mesh)
    if material:
        for context in ("", "glslfx"):
            shader = material.ComputeSurfaceSource(context)[0]
            if shader:
                val = shader.GetInput("diffuseColor")
                if val and val.Get() is not None:
                    return np.asarray(val.Get(), dtype="f")
        color = material.GetInput("baseColor")
        if color and color.Get() is not None:
            return np.asarray(color.Get(), dtype="f")
    return np.full(3, 0.5, dtype="f")


def colors(mesh, counts, ids):
    """Resolve displayColor in original USD face-corner order."""
    prim = mesh.GetPrim()
    if "ocean_geo" in prim.GetName() or "/osOcean/" in str(prim.GetPath()):
        return np.broadcast_to(np.array([0.04, 0.36, 0.32], dtype="f"), (len(ids), 3)), 1
    pv = mesh.GetDisplayColorPrimvar()
    values = pv.ComputeFlattened() if pv else None
    if values is None or not len(values):
        return np.broadcast_to(_constant(mesh), (len(ids), 3)), 0
    rgb = np.asarray(values, dtype="f")
    # The island primvars use the same sRGB values as its Ptex preview shader.
    if prim.HasAttribute("primvars:surfaceMap") or prim.HasAttribute("primvars:baseColor"):
        rgb = _linear(np.maximum(rgb, 0))
    interpolation = pv.GetInterpolation()
    if interpolation == "uniform":
        rgb = np.repeat(rgb, counts, axis=0)
    elif interpolation in ("varying", "vertex"):
        rgb = rgb[ids]
    elif interpolation == "constant":
        rgb = np.broadcast_to(rgb[0], (len(ids), 3))
    if rgb.shape != (len(ids), 3):
        raise ValueError(f"{prim.GetPath()}: invalid {interpolation} displayColor")
    return rgb, 0


def _surface_map(mesh):
    value = mesh.GetPrim().GetAttribute("primvars:surfaceMap").Get()
    if not value:
        material = _binding(mesh)
        slot = material and material.GetInput("surfaceMap")
        value = slot and slot.Get()
    if value and getattr(value, "resolvedPath", "") and value.resolvedPath.lower().endswith(".ptx"):
        dependencies.add(value.resolvedPath)
        return value.resolvedPath
    return None


@lru_cache(maxsize=1)
def _decoder():
    name = "vera_ptex.dll" if os.name == "nt" else "vera_ptex.so"
    default = Path(__file__).resolve().parents[1] / ".deps" / "ptex" / "lib" / name
    try:
        decode = ct.CDLL(os.getenv("VERA_PTEX_LIBRARY", str(default))).vera_ptex_atlas
    except OSError:
        warnings.warn("Ptex unavailable. Run tools/build_ptex.sh to enable fine texture pages.")
        return None
    decode.argtypes = [ct.c_char_p, ct.c_int, ct.c_int, ct.c_int, ct.c_void_p]
    decode.restype = ct.c_int
    return decode


@lru_cache(maxsize=16)
def _tiles(path, faces):
    decode = _decoder()
    if not decode:
        return None
    columns = math.ceil(math.sqrt(faces))
    rows = (faces + columns - 1) // columns
    for level in (3, 2, 1, 0):
        pitch = (1 << level) + 2
        if pitch * columns <= 1024:
            break
    else:
        return None
    pixels = np.zeros((rows * pitch, columns * pitch, 4), dtype="u1")
    error = decode(os.fsencode(path), faces, columns, level, pixels.ctypes.data)
    if error:
        warnings.warn(f"Ptex conversion failed for {path} (code {error}), using baked colors")
        return None
    return pixels, columns, pitch


def _pack(u, v):
    return (np.rint(u * 32767).astype("u4") << 1) | (np.rint(v * 65535).astype("u4") << 16)


def _unpack(flags):
    return ((flags >> 1) & 32767) / 32767.0, (flags >> 16) / 65535.0


def atlas(mesh, counts, ids, subdivided=False):
    """Return packed corner UVs and a Ptex atlas at the highest mip that fits a page.

    A quad has a single Ptex face. Each non-quad corner has a separate face,
    addressed in the original order before any winding conversion.
    """
    path = _surface_map(mesh)
    if not path or not len(counts):
        return None
    counts = np.asarray(counts, dtype="i4")
    quad = counts == 4
    end = np.cumsum(np.where(quad, 1, counts))
    decoded = _tiles(path, int(end[-1]))
    if decoded is None:
        return None
    pixels, columns, pitch = decoded
    corners = np.array([[0.0, 0.0], [1.0, 0.0], [1.0, 1.0], [0.0, 1.0]])
    if subdivided:
        # Each subquad starts at the old vertex and runs via the following edge
        # midpoint and face center to the preceding edge midpoint.
        mid = (corners + np.roll(corners, -1, axis=0)) * 0.5
        sub = np.stack([corners, mid, np.full_like(mid, 0.5), np.roll(mid, 1, axis=0)], axis=1)
        uv = np.broadcast_to(corners, (len(ids), 4, 2)).copy()
        face = np.arange(len(ids)) - np.repeat(np.cumsum(counts) - end, counts)
        mask = np.repeat(quad, counts)
        uv[mask] = np.tile(sub, (quad.sum(), 1, 1))
        face[mask] = np.repeat(end[quad] - 1, 4)
        face = face[:, None]
    else:
        mask = np.repeat(quad, counts)
        uv = np.zeros((len(ids), 2))
        uv[mask] = np.tile(corners, (quad.sum(), 1))
        face = np.repeat(end - 1, counts)
    x = (face % columns) * pitch + 1 + uv[..., 0] * (pitch - 2)
    y = (face // columns) * pitch + 1 + uv[..., 1] * (pitch - 2)
    flags = _pack(x / pixels.shape[1], y / pixels.shape[0])
    if not subdivided:
        flags[~mask] = 0
    return flags, pixels


def merge_atlases(parts):
    """Shelf-pack individual square-ish mesh tiles into a page, remapping UVs."""
    pages = [i for i in range(len(parts)) if parts[i] is not None]
    flags = [None] * len(parts)
    if not pages:
        return flags, None
    if len(pages) == 1:
        flags[pages[0]], pixels = parts[pages[0]]
        return flags, pixels
    pages.sort(key=lambda i: parts[i][1].shape[0], reverse=True)
    x = y = right = bottom = 0
    locations = {}
    for i in pages:
        h, w = parts[i][1].shape[:2]
        if x + w > 1024:
            x, y = 0, bottom
        if y + h > 1024:
            warnings.warn("Ptex group exceeded 1024x1024 atlas, using baked colors for overflow")
            continue
        locations[i] = x, y
        x += w
        right, bottom = max(right, x), max(bottom, y + h)
    out = np.zeros((bottom, right, 4), dtype="u1")
    for i, (x, y) in locations.items():
        old, pixels = parts[i]
        h, w = pixels.shape[:2]
        out[y : y + h, x : x + w] = pixels
        u, v = _unpack(old)
        flags[i] = _pack((u * w + x) / right, (v * h + y) / bottom)
        flags[i][old == 0] = 0
    return flags, out
