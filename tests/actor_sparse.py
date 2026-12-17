"""Sparse RT and night actor rendering matches full-rate actors and uses internal motion."""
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
    from asset_pack import Mesh, material, pack
    from actors_test import Builder, scene
except ImportError:
    print('Converter dependencies not installed, skipping optional actor sparse tests')
    sys.exit(77)

bench, = sys.argv[1:]


def run(args, env=None):
    return subprocess.run([bench, *args], capture_output=True, text=True,
                          env={**os.environ, **(env or {})})


def render(args, image, env=None):
    result = run([*args, '--image', str(image)], env)
    if result.returncode != 0:
        raise AssertionError(f'render failed: {result.stdout}{result.stderr}')
    return np.asarray(Image.open(image)).astype(float)


def compare(a, b, label, mae=2.0, changed_limit=0.06):
    diff = np.abs(a - b)
    fraction = np.count_nonzero(diff.max(axis=2) > 8) / (a.shape[0] * a.shape[1])
    if diff.mean() > mae or fraction > changed_limit:
        raise AssertionError(f'{label}: mae {diff.mean():.4f}, max {diff.max()}, changed {fraction:.4%}')


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        builder = Builder()
        doc = scene(builder, False)
        path = builder.write(tmp / 'actors.gltf', doc)
        _, actors = import_scene(path)
        floor = Mesh()
        image = (1024, 1024, b'\xff' * (4 * 1024 * 1024))
        white = floor.add(material((.82, .82, .82), alpha_cutoff=0), image)
        floor.box(0, -.55, 0, 8, .1, 8, white)

        def make_floor(level):
            return floor

        live = tmp / 'live.vera'
        pack(live, [((0, 0, 0), 12, make_floor)], raw=False, actors=actors)
        lights = tmp / 'lights.lights'
        lights.write_text(
            '2.5 2.0 8.0 2.0 3 2.5 2\n'
            '1.0 1.5 7.5 2.0 2 3 4\n'
            '3.5 1.2 7.0 2.5 4 3 2\n')
        common = ['--scene', str(live), '--deferred', '--temporal', '2', '--fixed',
                  '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                  '--width', '320', '--height', '180', '--frames', '2', '--warmup', '1',
                  '--time', '0.5']

        sparse_day = render([*common, '--daylight', '--sparse-rt'], tmp / 'sparse_day.ppm')
        full_day = render([*common, '--daylight', '--rt', '15'], tmp / 'full_day.ppm')
        compare(sparse_day, full_day, 'sparse daylight actors')

        sparse_night = render([*common, '--lights', str(lights), '--sparse-rt'],
                              tmp / 'sparse_night.ppm')
        full_night = render([*common, '--lights', str(lights), '--rt', '15', '--resident',
                             '--restir-di', '--restir-fast'], tmp / 'full_night.ppm')
        compare(sparse_night, full_night, 'sparse night actors', changed_limit=0.12)

        # Actor-only packs have no static tiles and use a placeholder texture array.
        only = tmp / 'actor_only.vera'
        pack(only, [], raw=False, actors=actors)
        only_args = ['--scene', str(only), '--deferred', '--temporal', '2', '--fixed',
                     '--daylight', '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                     '--width', '160', '--height', '90', '--frames', '2', '--warmup', '1',
                     '--time', '0.5']
        only_sparse = render([*only_args, '--sparse-rt'], tmp / 'only_sparse.ppm')
        if only_sparse.std() < 1.0:
            raise AssertionError('actor-only sparse render produced an empty image')

        # Moving actors need internal motion vectors to keep sparse history.
        moving = ['--scene', str(live), '--deferred', '--temporal', '2', '--fixed',
                  '--daylight', '--sparse-rt', '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                  '--width', '160', '--height', '90', '--step', '0.04', '--dolly', '0', '0', '0',
                  '--frames', '18', '--warmup', '2', '--time', '0.5']
        motion = render(moving, tmp / 'motion.ppm')
        reset = render(moving, tmp / 'reset.ppm', env={'VERA_ACTOR_MOTION_RESET': '1'})
        if np.abs(motion - reset).max() <= 2:
            raise AssertionError('internal actor motion did not affect sparse reprojection')

        # ReSTIR DI/GI receiver reprojection follows the same moving actor.
        restir = ['--scene', str(live), '--rt', '15', '--resident', '--deferred',
                  '--temporal', '2', '--fixed', '--lights', str(lights),
                  '--restir-di', '--restir-fast', '--eye', '2.5', '2.5', '9',
                  '--target', '0.8', '0', '0', '--width', '160', '--height', '90',
                  '--step', '0.04', '--dolly', '0', '0', '0', '--frames', '12',
                  '--warmup', '2', '--time', '0.5']
        rmotion = render(restir, tmp / 'restir_motion.ppm')
        rreset = render(restir, tmp / 'restir_reset.ppm', env={'VERA_ACTOR_MOTION_RESET': '1'})
        if np.abs(rmotion - rreset).max() <= 2:
            raise AssertionError('internal actor motion did not affect ReSTIR receiver reuse')
    print('actor sparse RT and night paths match full-rate actors')


if __name__ == '__main__':
    main()
