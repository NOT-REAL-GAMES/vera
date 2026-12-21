"""Small independent packs exercise live changes in a regular mesh world."""
from pathlib import Path
import subprocess
import sys
import tempfile

from actors_test import Builder, scene, import_scene
from asset_pack import pack
from live_mixed import box

with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    cube = path / 'box.vera'
    actor = path / 'actor.vera'
    pack(cube, [((0, 0, 0), 6, box)], raw=True)
    b = Builder()
    tiles, actors = import_scene(b.write(path / 'actor.gltf', scene(b, False)))
    pack(actor, tiles, actors=actors, raw=True)
    large = path / 'large.vera'
    pack(large, [((i, 0, 0), 6, box) for i in range(768)], raw=True, repeat_level=True)
    subprocess.run([sys.argv[1], cube, actor, large], check=True)
