"""Build a two-actor pack separated on screen and run the C host API test."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools'))
sys.path.insert(0, str(root / 'tests'))

try:
    import numpy as np
    from asset_import import import_scene
    from asset_pack import pack
    from actors_test import Builder, scene
except ImportError:
    print('Converter dependencies not installed, skipping optional actor host test')
    sys.exit(77)

binary, = sys.argv[1:]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        builder = Builder()
        doc = scene(builder, False)
        path = builder.write(tmp / 'actors.gltf', doc)
        tiles, actors = import_scene(path)
        if tiles or len(actors) != 2 or [a.name for a in actors] != ['skinned', 'morph']:
            raise AssertionError('Unexpected actor import result')
        # Move the morphing mesh away from the skinned strip so both are
        # independently visible in the C host test's fixed camera.
        morph = actors[1]
        shift = np.array([3, 0, 0], dtype='<f4')
        morph.vertices[:, 0:3] += shift
        morph.bind_center = np.asarray(morph.bind_center) + shift
        morph.animated_center = np.asarray(morph.animated_center) + shift
        pack_path = tmp / 'actors.vera'
        pack(pack_path, tiles, raw=False, actors=actors)
        result = subprocess.run([binary, str(pack_path)], capture_output=True, text=True)
        if result.returncode != 0:
            raise AssertionError(f'actor host test failed: {result.stdout}{result.stderr}')
    print('actor host API test passed')


if __name__ == '__main__':
    main()
