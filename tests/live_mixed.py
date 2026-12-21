"""Use the same tiny textured box and flat floor for both live render paths."""
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from asset_pack import Mesh, material, pack


def box(level):
    mesh = Mesh()
    blue = mesh.add(material((1, 1, 1)), (2, 2, bytes((100, 160, 255, 255)) * 4))
    mesh.box(0, 0, 0, 2, 2, 2, blue, repeat=2)
    # A fully cut out red card in front must not obscure the box or cast a shadow.
    mask = mesh.add(material((1, 0, 0), alpha_cutoff=.5), (1, 1, bytes((255, 0, 0, 0))))
    mesh.quad((-4, -1, 2), (4, -1, 2), (4, 3, 2), (-4, 3, 2), mask)
    return mesh


def floor(path):
    path.write_text("VERAAS03 1 1\ngroups 1 1\n"
                    "camera shotCam 17 5 -16 17 1 -23 0 1 0 68 0.06 1000\n"
                    "mesh 1 0 4 6\ncell 17 0 -23 45 0 1 0 0\n")
    with path.with_suffix(".vera.geo").open("wb") as file:
        for x, z in [(-30, 30), (30, 30), (30, -30), (-30, -30)]:
            file.write(struct.pack("<6f2I", x + 17, 0, z - 23, 0, 1, 0, 0xff999999, 0))
        file.write(struct.pack("<6I", 0, 1, 2, 0, 2, 3))
    for suffix in (".vera.inst", ".vera.tex"):
        path.with_suffix(suffix).touch()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        asset = Path(tmp) / "box.vera"
        stage = Path(tmp) / "floor.vera"
        pack(asset, [((0, 0, 0), 6, box)], raw=True)
        floor(stage)
        subprocess.run([sys.argv[1], asset, stage, *sys.argv[2:]], check=True)
