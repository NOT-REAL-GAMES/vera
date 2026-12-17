"""Full-rate daylight ray tracing for actors matches baked static geometry."""
from pathlib import Path
import os
import re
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
    print('Converter dependencies not installed, skipping optional actor RT tests')
    sys.exit(77)

bench, = sys.argv[1:]


def run(args, env=None):
    result = subprocess.run([bench, *args], capture_output=True, text=True,
                            env={**os.environ, **(env or {})})
    return result


def render(scene_path, mode, image, time=0.5, extra=(), env=None):
    result = run(['--scene', str(scene_path), f'--{mode}', '--rt', '15', '--daylight',
                  '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                  '--width', '480', '--height', '270', '--fixed', '--time', str(time),
                  '--frames', '1', '--warmup', '1', *extra, '--image', str(image)], env)
    if result.returncode != 0:
        raise AssertionError(f'{mode} render failed: {result.stdout}{result.stderr}')
    match = re.search(r'ray_build50=([0-9.eE+-]+)', result.stdout)
    if not match:
        raise AssertionError('benchmark output has no ray_build50')
    return float(match.group(1))


def compare(live_path, baked_path, label):
    live = np.asarray(Image.open(live_path)).astype(int)
    baked = np.asarray(Image.open(baked_path)).astype(int)
    diff = np.abs(live - baked)
    changed = np.count_nonzero(diff.max(axis=2) > 8)
    fraction = changed / (live.shape[0] * live.shape[1])
    if diff.mean() > 1.0 or fraction > 0.002:
        raise AssertionError(f'{label}: mae {diff.mean():.4f}, max {diff.max()}, '
                             f'changed {changed} ({fraction:.4%})')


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
    if len(tiles) != 1 or len(actors) != 2:
        raise AssertionError('Unexpected actor/static import counts')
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
        for mode in ('forward', 'prepass', 'deferred'):
            live_image = tmp / f'live_{mode}.ppm'
            baked_image = tmp / f'baked_{mode}.ppm'
            actor_build = render(live, mode, live_image, extra=('--unculled',))
            render(baked, mode, baked_image)
            compare(live_image, baked_image, f'{mode} actor RT')
            if actor_build <= 0:
                raise AssertionError('Actor BLAS/TLAS build time is missing from ray_build_ms')

        # Refit and forced rebuild must agree across a moving clip.
        for policy in ('refit', 'rebuild', 'periodic'):
            result = run(['--scene', str(live), '--deferred', '--rt', '15', '--daylight',
                          '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                          '--width', '320', '--height', '180', '--frames', '80', '--warmup', '2',
                          '--dolly', '0', '0', '0', '--step', '0.02', '--time', '0', '--fixed',
                          '--image', str(tmp / f'move_{policy}.ppm')],
                         env={'VERA_ACTOR_BLAS': policy})
            if result.returncode != 0:
                raise AssertionError(f'{policy} render failed: {result.stdout}{result.stderr}')
        for policy in ('refit', 'periodic'):
            compare(tmp / f'move_{policy}.ppm', tmp / 'move_rebuild.ppm', f'{policy} vs rebuild')

        # Coherent full-rate actor paths now run with actor BLASes and compact
        # hit caches. Check the principal variants complete and vary the frame.
        for label, extra in (('gi', ['--restir-gi']), ('fast', ['--restir-fast']),
                             ('ao', ['--independent-ao'])):
            result = run(['--scene', str(live), '--rt', '15', '--daylight', '--deferred',
                          '--temporal', '2', '--fixed', '--frames', '2', '--warmup', '1',
                          '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                          '--width', '160', '--height', '90', '--time', '0.5', *extra,
                          '--image', str(tmp / f'coherent_{label}.ppm')])
            if result.returncode != 0:
                raise AssertionError(f'actor coherent {label} failed: {result.stdout}{result.stderr}')
            pixels = np.asarray(Image.open(tmp / f'coherent_{label}.ppm'))
            if pixels.std() < 1.0:
                raise AssertionError(f'actor coherent {label} produced an empty image')
    print('actor full-rate daylight RT matches baked poses')


if __name__ == '__main__':
    main()
