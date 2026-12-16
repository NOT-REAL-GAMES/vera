"""Small fully resident GI test with visible color bleeding and sky misses."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from asset_pack import Mesh, material, pack


def room(level):
    mesh = Mesh()
    image = (1024, 1024, b'\xff' * (4 * 1024 * 1024)) if level == 2 else None
    white = mesh.add(material((.82, .82, .82), alpha_cutoff=0), image)
    red = mesh.add(material((.85, .06, .03), alpha_cutoff=0))
    mesh.box(0, -.1, 0, 12, .2, 12, white)
    mesh.box(0, 2, -3, 10, 4, .2, white)
    mesh.box(-3, 2, 0, .2, 4, 6, red)
    mesh.box(.75, .75, 0, 1.5, 1.5, 1.5, red)
    mesh.box(-1.5, 1.2, -1, 1, 2.4, 1, white)
    return mesh


if __name__ == '__main__':
    pack(sys.argv[1], [((0, 1, 0), 12, room)], raw=True)
