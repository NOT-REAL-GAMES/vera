"""Ray denoising accepts skinned actors without changing static denoising."""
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
    print('Converter dependencies not installed, skipping optional actor denoise tests')
    sys.exit(77)

bench, = sys.argv[1:]


def render(args, image, env=None):
    result = subprocess.run([bench, *args, '--image', str(image)], capture_output=True, text=True,
                            env={**os.environ, **(env or {})})
    if result.returncode != 0:
        raise AssertionError(f'render failed: {" ".join(args)}\n{result.stdout}{result.stderr}')
    if ('denoise=1' in result.stdout) != ('--denoise' in args):
        raise AssertionError(f'benchmark did not report the requested denoise state:\n{result.stdout}')
    return np.asarray(Image.open(image)).astype(float)


def detail(image):
    """Absolute Laplacian of luminance, excluding the border."""
    g = image.mean(axis=2)
    return np.abs(4 * g[1:-1, 1:-1] - g[:-2, 1:-1] - g[2:, 1:-1] - g[1:-1, :-2] - g[1:-1, 2:])


def inner(image):
    return image[1:-1, 1:-1]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        builder = Builder()
        path = builder.write(tmp / 'actors.gltf', scene(builder, False))
        _, actors = import_scene(path)
        floor = Mesh()
        image = (1024, 1024, b'\xff' * (4 * 1024 * 1024))
        white = floor.add(material((.82, .82, .82), alpha_cutoff=0), image)
        floor.box(0, -.55, 0, 8, .1, 8, white)

        def make_floor(level):
            return floor

        live = tmp / 'live.vera'
        pack(live, [((0, 0, 0), 12, make_floor)], raw=False, actors=actors)
        static = tmp / 'static.vera'
        pack(static, [((0, 0, 0), 12, make_floor)], raw=False)
        lights = tmp / 'lights.lights'
        lights.write_text(
            '2.5 2.0 8.0 2.0 3 2.5 2\n'
            '1.0 1.5 7.5 2.0 2 3 4\n'
            '3.5 1.2 7.0 2.5 4 3 2\n')
        common = ['--rt', '15', '--resident', '--deferred', '--temporal', '2', '--fixed',
                  '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                  '--width', '320', '--height', '180', '--frames', '1', '--warmup', '1',
                  '--time', '0.5']
        modes = {'daylight': ['--daylight'],
                 'night': ['--lights', str(lights), '--restir-di', '--restir-fast']}
        for label, mode in modes.items():
            def shot(scene_path, name, denoise):
                extra = ['--denoise'] if denoise else []
                return render(['--scene', str(scene_path), *common, *mode, *extra],
                              tmp / f'{label}_{name}.ppm')

            actor_denoised = shot(live, 'actor_denoised', True)
            actor_raw = shot(live, 'actor_raw', False)
            static_denoised = shot(static, 'static_denoised', True)
            static_raw = shot(static, 'static_raw', False)
            if actor_denoised.std() < 1.0:
                raise AssertionError(f'{label}: denoised actor render is empty')
            if np.abs(actor_denoised - shot(live, 'actor_repeat', True)).max() != 0:
                raise AssertionError(f'{label}: denoised actor render is not reproducible')

            # Pixels covered by actors differ from the same floor without them.
            mask = inner(np.abs(actor_raw - static_raw).max(axis=2) > 12)
            if mask.sum() < 60:
                raise AssertionError(f'{label}: actors cover only {mask.sum()} pixels')
            rest = ~mask

            # Actor surfaces carry a ray guide, so the filter smooths them.
            # Without one the filter leaves every actor pixel untouched.
            actor_change = np.abs(inner(actor_denoised - actor_raw))[mask].mean()
            denoised_detail = detail(actor_denoised)[mask].mean()
            raw_detail = detail(actor_raw)[mask].mean()
            if actor_change < 0.5 or denoised_detail > 0.92 * raw_detail:
                raise AssertionError(f'{label}: denoiser did not filter actor pixels: change '
                                     f'{actor_change:.3f}, detail {denoised_detail:.3f} vs {raw_detail:.3f}')

            # Static pixels around the actors keep the static denoiser result.
            static_gap = np.abs(inner(actor_denoised - static_denoised))[rest].mean()
            if static_gap > 0.25:
                raise AssertionError(f'{label}: static pixels changed by {static_gap:.3f} with actors present')
            if detail(static_denoised).mean() > detail(static_raw).mean():
                raise AssertionError(f'{label}: static denoising increased detail noise')
            print(f'{label}: actor pixels {mask.sum()}, change {actor_change:.3f}, detail '
                  f'{denoised_detail:.3f}/{raw_detail:.3f}, static gap {static_gap:.4f}')

            # KRU after the denoiser reprojects moving actors with internal
            # object motion; the comparison mode resets their history instead.
            moving = ['--scene', str(live), '--rt', '15', '--resident', '--deferred',
                      '--temporal', '2', '--fixed', '--denoise', '--jitter', *mode,
                      '--eye', '2.5', '2.5', '9', '--target', '0.8', '0', '0',
                      '--width', '160', '--height', '90', '--step', '0.04', '--dolly', '0', '0', '0',
                      '--frames', '12', '--warmup', '2', '--time', '0.5']
            motion = render(moving, tmp / f'{label}_motion.ppm')
            again = render(moving, tmp / f'{label}_motion_again.ppm')
            reset = render(moving, tmp / f'{label}_reset.ppm', env={'VERA_ACTOR_MOTION_RESET': '1'})
            if np.abs(motion - again).max() != 0:
                raise AssertionError(f'{label}: moving denoised actors are not reproducible')
            if np.abs(motion - reset).max() <= 2:
                raise AssertionError(f'{label}: internal actor motion did not affect denoised history')
            if motion.std() < 1.0:
                raise AssertionError(f'{label}: moving denoised actor render is empty')
    print('ray denoising filters actors and keeps static denoising and actor motion')


if __name__ == '__main__':
    main()
