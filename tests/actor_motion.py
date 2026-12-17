"""Internal actor motion vectors must drive KRU without resetting history."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools'))
sys.path.insert(0, str(root / 'tests'))

try:
    import numpy as np
    from PIL import Image
    from asset_import import import_scene
    from asset_pack import pack
    from actors_test import Builder, scene
except ImportError:
    print('Converter dependencies not installed, skipping optional actor motion tests')
    sys.exit(77)

bench, = sys.argv[1:]


def run(args, env=None):
    return subprocess.run([bench, *args], capture_output=True, text=True,
                          env={**os.environ, **(env or {})})


def build_scene(directory):
    builder = Builder()
    doc = scene(builder, False)
    floor_pos = np.array([[-4, -0.5, -4], [4, -0.5, -4], [4, -0.5, 4], [-4, -0.5, 4]], dtype='<f4')
    floor_nrm = np.tile([0, 1, 0], (4, 1)).astype('<f4')
    floor_uv = np.zeros((4, 2), dtype='<f4')
    floor_idx = np.array([[0, 1, 2], [0, 2, 3]], dtype='<u2')
    a_pos = builder.accessor(floor_pos, 5126, 'VEC3')
    a_nrm = builder.accessor(floor_nrm, 5126, 'VEC3')
    a_uv = builder.accessor(floor_uv, 5126, 'VEC2')
    a_idx = builder.accessor(floor_idx.reshape(-1), 5123, 'SCALAR')
    doc['meshes'].append({'primitives': [{
        'attributes': {'POSITION': a_pos, 'NORMAL': a_nrm, 'TEXCOORD_0': a_uv},
        'indices': a_idx, 'material': 0}]})
    doc['nodes'].append({'mesh': 3, 'name': 'floor'})
    doc['scenes'][0]['nodes'].append(4)
    path = builder.write(directory / 'floor.gltf', doc)
    tiles, actors = import_scene(path)
    live = directory / 'live.vera'
    pack(live, tiles, raw=False, actors=actors)
    baked_tiles, _ = import_scene(path, 0.5, True)
    baked = directory / 'baked.vera'
    pack(baked, baked_tiles, raw=False)
    return live, baked


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        live, baked = build_scene(tmp)
        common = ['--daylight', '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                  '--width', '320', '--height', '180', '--temporal', '2', '--scale', '50',
                  '--jitter', '--time', '0.5', '--frames', '10', '--warmup', '2', '--fixed']
        # A static actor pose under a lateral camera pan must match the baked
        # static pack that uses camera reprojection, in both deferred and forward KRU.
        for mode in ('deferred', 'forward'):
            live_image = tmp / f'pan_live_{mode}.ppm'
            baked_image = tmp / f'pan_baked_{mode}.ppm'
            args = [*common, f'--{mode}', '--step', '0', '--dolly', '0.35', '0', '0', '--image']
            for path, image in ((live, live_image), (baked, baked_image)):
                result = run(['--scene', str(path), *args, str(image)])
                if result.returncode != 0:
                    raise AssertionError(f'{mode} pan failed: {result.stdout}{result.stderr}')
            a = np.asarray(Image.open(live_image)).astype(int)
            b = np.asarray(Image.open(baked_image)).astype(int)
            diff = np.abs(a - b)
            changed = np.count_nonzero(diff.max(axis=2) > 8)
            if diff.mean() > 1.0 or changed / (a.shape[0] * a.shape[1]) > 0.004:
                raise AssertionError(f'{mode} pan mismatch: mae={diff.mean():.4f}, changed={changed}')

        # A moving actor with a still camera exercises internal object motion;
        # disabling it must restore the old reset-every-frame behavior.
        args = ['--scene', str(live), '--deferred', *common, '--step', '0.04',
                '--dolly', '0', '0', '0']
        motion_image = tmp / 'move_motion.ppm'
        reset_image = tmp / 'move_reset.ppm'
        r1 = run([*args, '--image', str(motion_image)])
        r2 = run([*args, '--image', str(reset_image)], env={'VERA_ACTOR_MOTION_RESET': '1'})
        if r1.returncode != 0 or r2.returncode != 0:
            raise AssertionError(f'moving actor failed: {r1.stderr}{r2.stderr}')
        a = np.asarray(Image.open(motion_image)).astype(int)
        b = np.asarray(Image.open(reset_image)).astype(int)
        if np.array_equal(a, b) or np.abs(a - b).mean() < 0.01:
            raise AssertionError('Internal actor motion did not change KRU history')
    print('actor KRU motion vectors match baked static motion')


if __name__ == '__main__':
    main()
