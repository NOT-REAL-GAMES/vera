"""Live raster actor packs must match packs baked at the same animation time."""
from pathlib import Path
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
    print('Converter dependencies not installed, skipping optional actor raster tests')
    sys.exit(77)

bench, = sys.argv[1:]


def render(pack_path, mode, time, image, eye, target):
    command = [bench, '--scene', str(pack_path), f'--{mode}', '--daylight',
               '--eye', *map(str, eye), '--target', *map(str, target),
               '--width', '640', '--height', '360', '--frames', '1', '--warmup', '1',
               '--fixed', '--time', str(time), '--image', str(image)]
    result = subprocess.run(command, capture_output=True, text=True)
    if result.returncode != 0:
        raise AssertionError(f'{mode} render failed: {result.stdout}{result.stderr}')


def compare(live_path, baked_path, label):
    live = np.asarray(Image.open(live_path)).astype(int)
    baked = np.asarray(Image.open(baked_path)).astype(int)
    diff = np.abs(live - baked)
    changed = np.count_nonzero(diff.max(axis=2) > 8)
    fraction = changed / (live.shape[0] * live.shape[1])
    if diff.mean() > 1.0 or fraction > 0.002:
        raise AssertionError(f'{label}: mae {diff.mean():.4f}, max {diff.max()}, '
                             f'changed {changed} ({fraction:.4%})')


def main():
    eye, target = (3, 1, 12), (3, 0, 0)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        builder = Builder()
        mixed_doc = scene(builder, True)
        actor_doc = scene(builder, False)
        mixed_path = builder.write(tmp / 'mixed.gltf', mixed_doc)
        actor_path = builder.write(tmp / 'actor.gltf', actor_doc)

        mixed_tiles, mixed_actors = import_scene(mixed_path)
        actor_tiles, actors = import_scene(actor_path)
        if len(mixed_tiles) != 1 or len(mixed_actors) != 2 or actor_tiles or len(actors) != 2:
            raise AssertionError('Unexpected actor import counts')
        live = tmp / 'mixed.vera'
        pack(live, mixed_tiles, raw=False, actors=mixed_actors)
        actor_live = tmp / 'actor_only.vera'
        pack(actor_live, actor_tiles, raw=False, actors=actors)

        modes = ('forward', 'prepass', 'deferred')
        for time in (0.25, 0.75):
            baked_tiles, baked_actors = import_scene(mixed_path, time, True)
            if baked_actors:
                raise AssertionError('Baked import returned actors')
            baked = tmp / f'baked_{time}.vera'
            pack(baked, baked_tiles, raw=False)
            for mode in modes:
                live_image = tmp / f'live_{mode}_{time}.ppm'
                baked_image = tmp / f'baked_{mode}_{time}.ppm'
                render(live, mode, time, live_image, eye, target)
                render(baked, mode, time, baked_image, eye, target)
                compare(live_image, baked_image, f'{mode} t={time}')

        for mode in ('forward', 'deferred'):
            baked_tiles, _ = import_scene(actor_path, 0.5, True)
            baked = tmp / 'actor_baked.vera'
            pack(baked, baked_tiles, raw=False)
            live_image = tmp / f'actor_live_{mode}.ppm'
            baked_image = tmp / f'actor_baked_{mode}.ppm'
            render(actor_live, mode, 0.5, live_image, (0.75, 0.5, 3), (0.75, 0.35, 0))
            render(baked, mode, 0.5, baked_image, (0.75, 0.5, 3), (0.75, 0.35, 0))
            compare(live_image, baked_image, f'actor-only {mode}')

        # Textured alpha-cutout and transmissive actors exercise independent
        # material and texel storage plus the separate glass pass.
        mat_builder = Builder()
        texture = Image.new('RGBA', (2, 2))
        texture.putdata([(255, 0, 0, 255), (0, 255, 0, 0),
                         (0, 0, 255, 255), (255, 255, 255, 128)])
        texture.save(tmp / 'tex.png')
        mat_pos = np.array([[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]], dtype='<f4')
        mat_nrm = np.tile([0, 0, 1], (4, 1)).astype('<f4')
        mat_uv = np.array([[0, 0], [1, 0], [1, 1], [0, 1]], dtype='<f4')
        mat_idx = np.array([0, 1, 2, 0, 2, 3], dtype='<u2')
        zero = mat_builder.accessor(np.zeros((4, 3), dtype='<f4'), 5126, 'VEC3')

        def primitive(material):
            return {
                'attributes': {
                    'POSITION': mat_builder.accessor(mat_pos, 5126, 'VEC3'),
                    'NORMAL': mat_builder.accessor(mat_nrm, 5126, 'VEC3'),
                    'TEXCOORD_0': mat_builder.accessor(mat_uv, 5126, 'VEC2')},
                'indices': mat_builder.accessor(mat_idx, 5123, 'SCALAR'),
                'material': material,
                'targets': [{'POSITION': zero}]}
        mat_doc = {
            'scene': 0, 'scenes': [{'nodes': [0, 1]}],
            'nodes': [{'mesh': 0}, {'mesh': 1, 'translation': [1.5, 0, 0]}],
            'meshes': [{'primitives': [primitive(0)]}, {'primitives': [primitive(1)]}],
            'materials': [
                {'pbrMetallicRoughness': {'baseColorTexture': {'index': 0}},
                 'alphaMode': 'MASK', 'alphaCutoff': 0.5},
                {'pbrMetallicRoughness': {'baseColorFactor': [0.25, 0.8, 0.9, 1]},
                 'extensions': {'KHR_materials_transmission': {'transmissionFactor': 0.8}}}],
            'textures': [{'source': 0}], 'images': [{'uri': 'tex.png'}],
        }
        mat_path = mat_builder.write(tmp / 'materials.gltf', mat_doc)
        mat_tiles, mat_actors = import_scene(mat_path)
        mat_live = tmp / 'materials_live.vera'
        pack(mat_live, mat_tiles, raw=False, actors=mat_actors)
        mat_baked_tiles, _ = import_scene(mat_path, 0.5, True)
        mat_baked = tmp / 'materials_baked.vera'
        pack(mat_baked, mat_baked_tiles, raw=False)
        for mode in modes:
            live_image = tmp / f'materials_live_{mode}.ppm'
            baked_image = tmp / f'materials_baked_{mode}.ppm'
            render(mat_live, mode, 0.5, live_image, (1.25, 0.5, 4), (1.25, 0.5, 0))
            render(mat_baked, mode, 0.5, baked_image, (1.25, 0.5, 4), (1.25, 0.5, 0))
            compare(live_image, baked_image, f'materials {mode}')
        mat_image = np.asarray(Image.open(tmp / 'materials_live_deferred.ppm'))
        if len(np.unique(mat_image.reshape(-1, 3), axis=0)) < 32:
            raise AssertionError('Textured actor did not render distinct surface colours')

        # Combined actor texel offsets exceed float32 exact integer range.
        huge = import_scene(mat_path)[1]
        for actor, color, words in zip(huge, (b'\xff\x00\x00\xff', b'\x00\xff\x00\xff'),
                                       (17_000_000, 4)):
            m = list(actor.materials[0])
            m[53] = 1.0
            m[67] = -1.0
            m[13] = 0.0
            m[68] = 0.0
            m[69] = 1.0
            m[70] = 1.0
            actor.materials = [m]
            pixels = bytearray(4 * words)
            pixels[:4] = color
            actor.texels = bytes(pixels)
        huge_pack = tmp / 'huge_texels.vera'
        pack(huge_pack, [], raw=False, actors=huge)
        huge_image = tmp / 'huge_texels.ppm'
        render(huge_pack, 'forward', 0.5, huge_image, (1.25, 0.5, 4), (1.25, 0.5, 0))
        huge_pixels = np.asarray(Image.open(huge_image)).astype(int)
        red = ((huge_pixels[:, :, 0] > 120) & (huge_pixels[:, :, 0] > huge_pixels[:, :, 1] + 40)).sum()
        green = ((huge_pixels[:, :, 1] > 120) & (huge_pixels[:, :, 1] > huge_pixels[:, :, 0] + 40)).sum()
        if red == 0 or green == 0:
            raise AssertionError('Actors with texel offsets above 2^24 did not render')

    print('actor raster images match baked poses')


if __name__ == '__main__':
    main()
