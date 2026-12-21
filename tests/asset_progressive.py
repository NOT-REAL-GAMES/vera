"""Small synthetic imports exercise immutable, independently usable revisions."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from asset_import import import_scene
from asset_pack import pack
from asset_progressive import block, convert, packed_tiles, preserve_source
import actors_test
import assets_import


def pages(path):
    with path.open('rb') as f:
        magic, count, version = struct.unpack('<8sII', f.read(16))
        if magic != b'VERAAS01':
            raise ValueError('Not a pack')
        f.seek(32 if version == 3 else 16)
        directory = f.read(64 * count)
        return [[block(f, fields[i:i+3]) for i in (4, 7, 10)]
                for fields in struct.iter_unpack('<4f' + 'QII'*3, directory)]


def actor_blocks(path):
    with path.open('rb') as f:
        return [list(actor.blocks()) for actor in packed_tiles(f)[1]]


def positions(page):
    n, = struct.unpack_from('<I', page)
    return np.frombuffer(page, dtype='<f4', offset=16, count=9*n).reshape(n, 9)[:, :3]


def triangles(page):
    return struct.unpack_from('<I', page, 4)[0] // 3


class ProgressiveImport(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = Path(tmp.name)

    def test_whole_shape_before_fine_pages(self):
        b = actors_test.Builder()
        n = 40
        grid = [[x, y, (x + y) % 4] for y in range(n) for x in range(n)]
        triangles2 = [[v, v+1, v+n, v+1, v+n+1, v+n]
                      for v in range(n*(n-1)) if (v+1) % n]
        primitive = {'attributes': {'POSITION': b.accessor(grid, 5126, 'VEC3')},
                     'indices': b.accessor(triangles2, 5123, 'SCALAR')}
        doc = {'meshes': [{'primitives': [primitive]}],
               'nodes': [{'mesh': 0}, {'mesh': 0, 'translation': [80, 0, 0]}],
               'scenes': [{'nodes': [0, 1]}], 'scene': 0}
        source = b.write(self.d / 'two.gltf', doc)
        revisions = convert(source, self.d)
        preview = next(revisions)
        first = preview.read_bytes()
        self.assertFalse((self.d / 'detail.vera').exists())
        self.assertFalse((self.d / 'final.vera').exists())
        detail = next(revisions)
        self.assertFalse((self.d / 'final.vera').exists())
        final = next(revisions)
        self.assertEqual(preview.read_bytes(), first)
        self.assertEqual([p.name for p in (preview, detail, final)],
                         ['preview.vera', 'detail.vera', 'final.vera'])
        for revision in (preview, detail, final):
            left, right = pages(revision)
            for level in range(3):
                self.assertGreater(triangles(left[level]), 12)
                np.testing.assert_allclose(positions(right[level]), positions(left[level]) + [80, 0, 0])
        coarse_count = triangles(pages(preview)[0][0])
        detail_count = triangles(pages(detail)[0][0])
        self.assertLess(coarse_count, detail_count)
        self.assertLess(detail_count, triangles(pages(final)[0][2]))
        self.assertEqual(triangles(pages(final)[0][0]), coarse_count)
        with self.assertRaisesRegex(ValueError, 'already contains'):
            next(convert(source, self.d))

        # Legacy packs can store an actual box at level zero.
        legacy = self.d / 'old.vera'
        pack(legacy, import_scene(source)[0])
        original = legacy.read_bytes()
        self.assertEqual(triangles(pages(legacy)[0][0]), 12)
        restored = list(convert(legacy, self.d / 'converted'))
        self.assertEqual(legacy.read_bytes(), original)
        self.assertEqual(pages(legacy)[0][1:], pages(restored[-1])[0][1:])
        for revision in restored:
            self.assertGreater(triangles(pages(revision)[0][0]), 12)

    def test_skin_and_morph(self):
        b = actors_test.Builder()
        source = b.write(self.d / 'skin.gltf', actors_test.scene(b))
        preview, detail, final = convert(source, self.d)
        baked, _ = import_scene(source, bake_pose=True)
        self.assertEqual(len(pages(preview)), 3)
        for actual, (_, _, make) in zip(pages(preview), baked):
            np.testing.assert_allclose(positions(actual[0]), positions(make(2).serialize()))
        _, expected = import_scene(source)
        self.assertEqual(len(expected), 2)
        for revision in (detail, final, *convert(final, self.d / 'again')):
            self.assertEqual(actor_blocks(revision), [actor.blocks() for actor in expected])

    def test_glb_and_late_error(self):
        fixtures = assets_import.ImportTests()
        fixtures.d = self.d
        source = fixtures.make_gltf(True)
        copy = preserve_source(source, self.d / 'project')
        self.assertTrue((copy.parent / 'test.png').is_file())
        preview, detail, final = convert(copy, self.d)
        self.assertEqual(struct.unpack_from('<I', pages(preview)[0][2], 12)[0], 0)
        self.assertEqual(pages(detail)[0][2], pages(final)[0][2])
        (copy.parent / 'test.png').unlink()
        interrupted = convert(copy, self.d / 'late')
        preview = next(interrupted)
        with self.assertRaises(FileNotFoundError):
            next(interrupted)
        self.assertTrue(preview.exists())
        self.assertFalse(preview.with_name('final.vera').exists())

    def test_snapshot_after_preview(self):
        fixtures = assets_import.ImportTests()
        fixtures.d = self.d
        source = fixtures.make_gltf(False)
        project = self.d / 'attempt'
        revisions = convert(source, project, keep_source=True)
        self.assertTrue(next(revisions).exists())
        self.assertFalse((project / 'source').exists())
        self.assertTrue(next(revisions).exists())
        self.assertEqual(source.read_bytes(), (project / 'source' / source.name).read_bytes())
        self.assertTrue((project / 'source' / 'test.png').is_file())
        self.assertTrue(next(revisions).exists())

        changed = convert(source, self.d / 'interrupted', keep_source=True)
        first = next(changed)
        source.write_text(source.read_text() + ' ')
        with self.assertRaisesRegex(ValueError, 'changed during import'):
            next(changed)
        self.assertFalse(first.with_name('final.vera').exists())

        changed_texture = convert(source, self.d / 'texture_changed', keep_source=True)
        first = next(changed_texture)
        (self.d / 'test.png').write_bytes(b'replaced after preview')
        with self.assertRaisesRegex(ValueError, 'changed during import'):
            next(changed_texture)
        self.assertFalse(first.with_name('final.vera').exists())

        # Refuse to retain unrelated files outside a source's directory.
        folder = self.d / 'subdir'
        folder.mkdir()
        isolated = folder / 'source.gltf'
        isolated.write_text(source.read_text().replace('test.png', '../test.png'))
        with self.assertRaisesRegex(ValueError, 'outside the asset folder'):
            preserve_source(isolated, self.d / 'unsafe')
        self.assertFalse((self.d / 'unsafe').exists())
        with self.assertRaisesRegex(ValueError, 'outside the asset folder'):
            next(convert(isolated, self.d / 'invalid', keep_source=True))
        self.assertFalse((self.d / 'invalid' / 'preview.vera').exists())

    def test_stage_placements_and_sidecars(self):
        src = self.d / 'world.vera'
        src.write_text('VERAAS03 1 1\nmesh 1 0 3 3\ntexture 1 0 1 1\ncell 0 0 0 5 1 0 0 2\n')
        vertex = lambda x, y: struct.pack('<6fII', x, y, 0, 0, 0, 1, 0xffffffff, 2)
        src.with_suffix('.vera.geo').write_bytes(vertex(0,0) + vertex(1,0) + vertex(0,1) + struct.pack('<3I',0,1,2))
        src.with_suffix('.vera.inst').write_bytes(b''.join(
            struct.pack('<I12f', 1, 1,0,0,x, 0,1,0,0, 0,0,1,0) for x in (0, 4)))
        src.with_suffix('.vera.tex').write_bytes(bytes((255, 0, 0, 255)))
        copy = preserve_source(src, self.d / 'snapshot')
        for revision in convert(copy, self.d):
            a, b = pages(revision)
            np.testing.assert_allclose(positions(a[0]) + [4,0,0], positions(b[0]))
            texels = struct.unpack_from('<I', b[0], 12)[0]
            self.assertEqual(texels > 0, revision.name != 'preview.vera')
        src.with_suffix('.vera.geo').unlink()
        with self.assertRaises(FileNotFoundError):
            next(convert(src, self.d / 'bad'))

    def test_usd_and_materialx(self):
        layer = self.d / 'model.usda'
        layer.write_text('''#usda 1.0
def Mesh "Sample" {
    point3f[] points = [(0,0,0), (1,0,0), (0,1,0)]
    int[] faceVertexCounts = [3]
    int[] faceVertexIndices = [0,1,2]
}
''')
        mtlx = self.d / 'panel.mtlx'
        mtlx.write_text('''<materialx version="1.39">
          <open_pbr_surface name="surface" type="surfaceshader">
            <input name="base_color" type="color3" value="0.5, 0.3, 0.1"/>
          </open_pbr_surface>
        </materialx>''')
        for source in (layer, mtlx):
            copy = preserve_source(source, self.d / 'saved')
            revisions = list(convert(copy, self.d / source.stem))
            self.assertEqual(len(revisions), 3)
            for revision in revisions:
                self.assertEqual(len(pages(revision)), 1)


if __name__ == '__main__':
    unittest.main()
