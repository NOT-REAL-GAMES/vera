"""Tiny source scenes check the writer, actual packed bytes and conversion errors."""
import base64
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools'))

try:
    import numpy as np
    from PIL import Image
except ImportError:
    print('Converter dependencies not installed, skipping optional import tests')
    sys.exit(77)

from asset_import import MAX_JOINTS, MAX_TARGETS, import_scene, import_tiles
from asset_pack import Mesh, material, pack, profile_tiles
from asset_pack import texture as profile_texture

try:
    from pxr import Usd
except ImportError:
    Usd = None
try:
    import MaterialX
except ImportError:
    MaterialX = None


_COMPONENT_DTYPES = {5120: '<i1', 5121: 'u1', 5122: '<i2', 5123: '<u2', 5125: '<u4', 5126: '<f4'}
_TYPE_WIDTHS = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}


class GltfBuilder:
    """Small embedded-buffer glTF writer for skinned and morphing scenes."""
    def __init__(self):
        self.buf = bytearray()
        self.views = []
        self.accessors = []

    def view(self, data):
        data = bytes(data)
        self.buf += bytes((-len(self.buf)) % 4)
        offset = len(self.buf)
        self.buf += data
        self.views.append({'buffer': 0, 'byteOffset': offset, 'byteLength': len(data)})
        return len(self.views) - 1

    def accessor(self, values, component_type, type_, normalized=False, count=None):
        arr = np.ascontiguousarray(values, dtype=_COMPONENT_DTYPES[component_type])
        width = _TYPE_WIDTHS[type_]
        if count is None:
            count = arr.size // width
        entry = {'bufferView': self.view(arr.reshape(-1).tobytes()),
                 'componentType': component_type, 'count': int(count), 'type': type_}
        if normalized:
            entry['normalized'] = True
        self.accessors.append(entry)
        return len(self.accessors) - 1

    def sparse_accessor(self, count, component_type, type_, indices, values):
        width = _TYPE_WIDTHS[type_]
        idx = np.ascontiguousarray(indices, dtype='<u2')
        vals = np.ascontiguousarray(values, dtype=_COMPONENT_DTYPES[component_type])
        self.accessors.append({
            'componentType': component_type, 'count': int(count), 'type': type_,
            'sparse': {
                'count': len(idx),
                'indices': {'bufferView': self.view(idx.tobytes()), 'componentType': 5123},
                'values': {'bufferView': self.view(vals.reshape(-1).tobytes())},
            }})
        return len(self.accessors) - 1

    def write(self, path, doc):
        doc = dict(doc)
        doc['asset'] = {'version': '2.0'}
        doc['buffers'] = [{'byteLength': len(self.buf),
                           'uri': 'data:application/octet-stream;base64,' +
                                  base64.b64encode(self.buf).decode()}]
        doc['bufferViews'] = self.views
        doc['accessors'] = self.accessors
        Path(path).write_text(json.dumps(doc))
        return Path(path)


class ImportTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_bistro_hedge_normals(self):
        from bistro_pack import repair_hedge_normals

        # Two vertical cards share the same bad imported normals. Only the
        # hedge material should change. Keep authored and degenerate cases.
        card = np.array([[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 0]], dtype=np.float32)
        pos = np.vstack((card, card, card, np.zeros_like(card)))
        up = np.array([-1, 255, -1], dtype=np.float32)
        norm = np.tile(up / np.linalg.norm(up), (len(pos), 1))
        norm[8:12] = [0, .6, .8]
        initial = norm.copy()
        tri = np.vstack([np.array([[0, 1, 2], [0, 2, 3]]) + k for k in range(0, 16, 4)])
        data = dict(pos=pos, norm=norm, tri=tri, mat=np.repeat([1, 0, 1, 1], 2),
                    names=np.array(['Unrelated', 'Foliage_Bux_Hedges46.DoubleSided']))
        repair_hedge_normals(data)
        np.testing.assert_array_equal(norm[:4], np.tile([0, 0, 1], (4, 1)))
        np.testing.assert_array_equal(norm[4:], initial[4:])

    def test_bistro_planes(self):
        from bistro_materials import load_material
        from bistro_pack import Page

        textures = self.d / 'Textures'
        textures.mkdir()
        # A dielectric has zero in the packed detail alpha channel. Resizing
        # must preserve the normals and roughness even at this zero alpha.
        for name, color in [('BaseColor', (55, 80, 90, 255)), ('Normal', (127, 152, 230, 255)),
                            ('Specular', (27, 130, 0, 255))]:
            Image.new('RGBA', (64, 64), color).save(textures / f'Test_{name}.tga')
        geometry = dict(pos=np.eye(3), norm=np.eye(3), uv=np.zeros((3, 2)),
                        vert_mat=np.ones(3), mat=np.ones(1), tri=np.array([[0, 1, 2]]))
        page = Page(geometry, 1, 2, lambda i: load_material(self.d, 'Test'), 1)
        for level, size in [(0, 32), (2, 64)]:
            verts, params, pixels = self.read_tile([((0, 0, 0), 1, page.make)], level)
            self.assertTrue(np.all(verts[:, 8] == 0))
            self.assertEqual(params[67:], (0, 0, size, size, -1))
            self.assertEqual(pixels[:4], bytes((55, 80, 90, 255)))
            self.assertEqual(pixels[size*size*4:][:4], bytes((127, 152, 130, 0)))

    def test_profile_parallel(self):
        # Keep one forest page large enough to exercise the NumPy RGBA path.
        tiles = profile_tiles('small')
        for i,(_,_,make) in enumerate(tiles):
            make.keywords['size'] = 1024 if i == 4 else 16
        serial, parallel = self.d/'serial.vera', self.d/'parallel.vera'
        pack(serial, tiles, raw=True, profile=True)
        pack(parallel, tiles, raw=True, profile=True, workers=3)
        self.assertEqual(serial.read_bytes(), parallel.read_bytes())

    def read_tile(self, tiles, level=2):
        file = self.d / 'check.vera'
        pack(file, tiles)
        buf = file.read_bytes()
        self.assertEqual(buf[:8], b'VERAAS01')
        offset,size,raw = struct.unpack_from('<QII',buf,32+level*16)
        page = buf[offset:offset+size]
        if size != raw:
            page = zlib.decompress(page)
        self.assertEqual(len(page),raw)
        v,i,m,t = struct.unpack_from('<4I',page)
        self.assertEqual(16+v*36+i*4+m*288+t*4,len(page))
        verts = np.frombuffer(page,dtype='<f4',offset=16,count=v*9).reshape(-1,9)
        mats = struct.unpack_from('<72f',page,16+v*36+i*4)
        return verts,mats,page[16+v*36+i*4+m*288:]

    def make_gltf(self, glb):
        positions = [0,0,0,1,0,0,0,1,0]
        buf = struct.pack('<9f6f2f6f',*positions,0,0,1,0,0,1,0,1, 0,0,0,2,0,0)
        doc = {'asset':{'version':'2.0'}, 'buffers':[{'byteLength':len(buf)}],
               'bufferViews':[{'buffer':0,'byteLength':len(buf)}],
               'accessors':[{'bufferView':0,'componentType':5126,'type':ty,'count':n,'byteOffset':offset}
                            for ty,n,offset in [('VEC3',3,0),('VEC2',3,36),('SCALAR',2,60),('VEC3',2,68)]],
               'nodes':[{'children':[1],'translation':[0,2,0]},{'mesh':0}], 'scenes':[{'nodes':[0]}],
               'meshes':[{'primitives':[{'attributes':{'POSITION':0,'TEXCOORD_0':1},'material':0}]}],
               'materials':[{'pbrMetallicRoughness':{'baseColorTexture':{'index':0}},
                             'extensions':{'KHR_materials_volume':{'attenuationDistance':2,'thicknessFactor':1},
                                           'KHR_materials_transmission':{'transmissionFactor':.75}}}],
               'animations':[{'channels':[{'sampler':0,'target':{'node':1,'path':'translation'}}],
                              'samplers':[{'input':2,'output':3}]}],
               'textures':[{'source':0}], 'images':[{'uri':'test.png'}]}
        Image.new('RGBA',(2,2),(255,0,3,70)).save(self.d/'test.png')
        path = self.d / ('scene.glb' if glb else 'scene.gltf')
        if glb:
            encoded = json.dumps(doc).encode()
            encoded += b' '*((-len(encoded))%4)
            path.write_bytes(struct.pack('<4sIII4s',b'glTF',2,len(encoded)+len(buf)+28,len(encoded),b'JSON') +
                             encoded + struct.pack('<I4s',len(buf),b'BIN\0') + buf)
        else:
            doc['buffers'][0]['uri'] = 'data:;base64,' + base64.b64encode(buf).decode()
            path.write_text(json.dumps(doc))
        return path

    def skinned_scene(self):
        """Four vertices on a strip bound to a two-joint skin with a bend clip."""
        b = GltfBuilder()
        pos = np.array([[0,0,0],[.5,0,0],[1,0,0],[1.5,0,0]], dtype='<f4')
        nrm = np.tile([0,0,1], (4,1)).astype('<f4')
        uv = np.zeros((4,2), dtype='<f4')
        joints = np.array([[0,0,0,0],[0,0,0,0],[1,0,0,0],[1,0,0,0]], dtype='<u1')
        weights = np.array([[255,0,0,0]]*4, dtype='<u1')
        ibm = np.stack([np.eye(4), [[1,0,0,-1],[0,1,0,0],[0,0,1,0],[0,0,0,1]]])
        attrs = {
            'POSITION': b.accessor(pos, 5126, 'VEC3'),
            'NORMAL': b.accessor(nrm, 5126, 'VEC3'),
            'TEXCOORD_0': b.accessor(uv, 5126, 'VEC2'),
            'JOINTS_0': b.accessor(joints, 5121, 'VEC4'),
            'WEIGHTS_0': b.accessor(weights, 5121, 'VEC4', normalized=True),
        }
        q = math.sin(math.pi / 4)
        anim_t = b.accessor([0., 1.], 5126, 'SCALAR')
        anim_r = b.accessor([[0,0,0,1],[0,0,q,q]], 5126, 'VEC4')
        doc = {
            'scene': 0, 'scenes': [{'nodes': [0, 2]}],
            'nodes': [
                {'name': 'root', 'children': [1]},
                {'name': 'joint', 'translation': [1, 0, 0]},
                {'name': 'mesh', 'mesh': 0, 'skin': 0},
            ],
            'meshes': [{'primitives': [{
                'attributes': attrs,
                'indices': b.accessor(np.array([0,1,2,1,2,3], dtype='<u2'), 5123, 'SCALAR'),
                'material': 0}]}],
            'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [.5, .25, .125, 1]}}],
            'skins': [{'joints': [0, 1],
                       'inverseBindMatrices': b.accessor(ibm.transpose(0,2,1).reshape(2,16), 5126, 'MAT4'),
                       'skeleton': 0}],
            'animations': [{'name': 'bend',
                            'channels': [{'sampler': 0, 'target': {'node': 1, 'path': 'rotation'}}],
                            'samplers': [{'input': anim_t, 'output': anim_r, 'interpolation': 'LINEAR'}]}],
        }
        return b, doc

    def morph_scene(self):
        """A triangle with a dense normal delta target and a sparse position target."""
        b = GltfBuilder()
        pos = np.array([[0,0,0],[1,0,0],[0,1,0]], dtype='<f4')
        nrm = np.tile([0,0,1], (3,1)).astype('<f4')
        uv = np.zeros((3,2), dtype='<f4')
        attrs = {
            'POSITION': b.accessor(pos, 5126, 'VEC3'),
            'NORMAL': b.accessor(nrm, 5126, 'VEC3'),
            'TEXCOORD_0': b.accessor(uv, 5126, 'VEC2'),
        }
        doc = {
            'scene': 0, 'scenes': [{'nodes': [0]}],
            'nodes': [{'name': 'shape', 'mesh': 0, 'translation': [10, 0, 0], 'scale': [2, 2, 2]}],
            'meshes': [{'weights': [.25, .5], 'primitives': [{
                'attributes': attrs,
                'indices': b.accessor(np.array([0,1,2], dtype='<u2'), 5123, 'SCALAR'),
                'material': 0,
                'targets': [
                    {'POSITION': b.accessor([[1,0,0],[0,1,0],[0,0,1]], 5126, 'VEC3'),
                     'NORMAL': b.accessor([[1,0,0],[0,0,0],[0,0,0]], 5126, 'VEC3')},
                    {'POSITION': b.sparse_accessor(3, 5126, 'VEC3', [1], [[0,0,2]])},
                ]}]}],
            'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [1, 1, 1, 1]}}],
        }
        return b, doc

    def test_gltf_skin_actor(self):
        b, doc = self.skinned_scene()
        path = b.write(self.d / 'skin.gltf', doc)
        tiles, actors = import_scene(path)
        self.assertEqual(tiles, [])
        self.assertEqual(len(actors), 1)
        a = actors[0]
        self.assertEqual(a.name, 'mesh')
        self.assertEqual(len(a.vertices), 4)
        self.assertEqual(a.indices.shape, (2, 3))
        self.assertEqual(a.joints.shape, (4, 4))
        self.assertEqual(a.weights.shape, (4, 4))
        self.assertEqual(a.nodes[a.mesh_node].gltf_index, 2)
        self.assertEqual(a.gltf_joint_nodes, [0, 1])
        np.testing.assert_allclose(a.weights, [[1,0,0,0]]*4)
        self.assertEqual(len(a.clips), 1)
        self.assertEqual(a.clips[0].name, 'bend')
        self.assertEqual(a.clips[0].channels[0].path, 'rotation')
        self.assertEqual(a.clips[0].samplers[0].interpolation, 'LINEAR')
        base = np.array([[0,0,0],[.5,0,0],[1,0,0],[1.5,0,0]], dtype=float)
        rest, weights = a.sample_clip(-1, 0)
        pos, nrm = a.deform(rest, weights)
        np.testing.assert_allclose(pos, base, atol=1e-6)
        np.testing.assert_allclose(nrm, np.tile([0,0,1], (4,1)), atol=1e-6)
        bent, weights = a.sample_clip(0, 1.0)
        pos, nrm = a.deform(bent, weights)
        np.testing.assert_allclose(pos[:2], base[:2], atol=1e-6)
        np.testing.assert_allclose(pos[2:], [[1,0,0],[1,.5,0]], atol=1e-6)
        np.testing.assert_allclose(nrm, np.tile([0,0,1], (4,1)), atol=1e-6)
        half, weights = a.sample_clip(0, .5)
        pos, _ = a.deform(half, weights)
        np.testing.assert_allclose(pos[3], [1 + .5*math.cos(math.pi/4), .5*math.sin(math.pi/4), 0],
                                   atol=1e-6)
        with self.assertRaisesRegex(ValueError, 'deforming actors'):
            import_tiles(path)
        baked, baked_actors = import_scene(path, 1.0, True)
        self.assertEqual(baked_actors, [])
        self.assertEqual(len(baked), 1)
        verts, _, _ = self.read_tile(baked, 2)
        np.testing.assert_allclose(verts[3, :3], [1, .5, 0], atol=1e-5)

    def test_gltf_morph_actor(self):
        b, doc = self.morph_scene()
        t = b.accessor([0., 2.], 5126, 'SCALAR')
        out = b.accessor([0., 0., 1., .5], 5126, 'SCALAR')
        doc['animations'] = [{'name': 'weights',
                              'channels': [{'sampler': 0, 'target': {'node': 0, 'path': 'weights'}}],
                              'samplers': [{'input': t, 'output': out, 'interpolation': 'LINEAR'}]}]
        path = b.write(self.d / 'morph.gltf', doc)
        tiles, actors = import_scene(path)
        self.assertEqual(tiles, [])
        a = actors[0]
        self.assertEqual(len(a.targets), 2)
        np.testing.assert_allclose(a.default_weights, [.25, .5])
        self.assertEqual(a.targets[1][0].tolist(), [1])
        np.testing.assert_allclose(a.targets[1][1], [[0, 0, 2]])
        base = np.array([[0,0,0],[1,0,0],[0,1,0]], dtype=float)
        d0 = np.array([[1,0,0],[0,1,0],[0,0,1]], dtype=float)
        d1 = np.array([[0,0,0],[0,0,2],[0,0,0]], dtype=float)
        n0 = np.array([[1,0,0],[0,0,0],[0,0,0]], dtype=float)
        base_n = np.tile([0,0,1], (3,1)).astype(float)
        def expected(weights):
            pos = (base + weights[0]*d0 + weights[1]*d1) * 2 + [10, 0, 0]
            n = base_n + weights[0]*n0
            n = n / np.linalg.norm(n, axis=1, keepdims=True)
            return pos, n
        g, w = a.sample_clip(-1, 0)
        pos, nrm = a.deform(g, w)
        epos, enrm = expected([.25, .5])
        np.testing.assert_allclose(pos, epos, atol=1e-5)
        np.testing.assert_allclose(nrm, enrm, atol=1e-5)
        g, w = a.sample_clip(0, 1.0)
        np.testing.assert_allclose(w, [.5, .25], atol=1e-6)
        pos, nrm = a.deform(g, w)
        epos, enrm = expected([.5, .25])
        np.testing.assert_allclose(pos, epos, atol=1e-5)
        np.testing.assert_allclose(nrm, enrm, atol=1e-5)
        baked, baked_actors = import_scene(path, 1.0, True)
        self.assertEqual(baked_actors, [])
        verts, _, _ = self.read_tile(baked, 2)
        np.testing.assert_allclose(verts[:, :3], epos, atol=1e-5)
        # Node weights override the mesh defaults.
        doc2 = json.loads(json.dumps(doc))
        doc2['nodes'][0]['weights'] = [.1, .2]
        a2 = import_scene(b.write(self.d / 'morph_node.gltf', doc2))[1][0]
        np.testing.assert_allclose(a2.default_weights, [.1, .2], atol=1e-6)

    def test_gltf_actor_animation_modes(self):
        b, doc = self.morph_scene()
        doc['nodes'][0].pop('translation')
        doc['nodes'][0].pop('scale')
        t_tr = b.accessor([0., 2.], 5126, 'SCALAR')
        o_tr = b.accessor([[0,0,0],[2,0,0]], 5126, 'VEC3')
        t_rot = b.accessor([0., 1., 2.], 5126, 'SCALAR')
        q = math.sin(math.pi / 4)
        o_rot = b.accessor([[0,0,0,1],[0,0,q,q],[0,0,1,0]], 5126, 'VEC4')
        t_sc = b.accessor([0., 1.], 5126, 'SCALAR')
        sc = np.zeros((6, 3))
        sc[1] = [1, 1, 1]
        sc[4] = [3, 3, 3]
        o_sc = b.accessor(sc, 5126, 'VEC3')
        t2 = b.accessor([0., 1.], 5126, 'SCALAR')
        o2 = b.accessor([[0,0,0],[0,5,0]], 5126, 'VEC3')
        doc['animations'] = [
            {'name': 'mixed',
             'channels': [
                 {'sampler': 0, 'target': {'node': 0, 'path': 'translation'}},
                 {'sampler': 1, 'target': {'node': 0, 'path': 'rotation'}},
                 {'sampler': 2, 'target': {'node': 0, 'path': 'scale'}}],
             'samplers': [
                 {'input': t_tr, 'output': o_tr, 'interpolation': 'LINEAR'},
                 {'input': t_rot, 'output': o_rot, 'interpolation': 'STEP'},
                 {'input': t_sc, 'output': o_sc, 'interpolation': 'CUBICSPLINE'}]},
            {'name': 'second',
             'channels': [{'sampler': 0, 'target': {'node': 0, 'path': 'translation'}}],
             'samplers': [{'input': t2, 'output': o2, 'interpolation': 'STEP'}]},
        ]
        path = b.write(self.d / 'modes.gltf', doc)
        a = import_scene(path)[1][0]
        self.assertEqual(len(a.clips), 2)
        self.assertEqual([c.path for c in a.clips[0].channels], ['translation', 'rotation', 'scale'])
        g, w = a.sample_clip(0, .25)
        np.testing.assert_allclose(np.diag(g[0])[:3], [1.3125]*3, atol=1e-6)
        np.testing.assert_allclose(g[0][:3, 3], [.25, 0, 0], atol=1e-6)
        g, w = a.sample_clip(0, 1.5)
        np.testing.assert_allclose(g[0][:3, 3], [1.5, 0, 0], atol=1e-6)
        r = np.array([[0, -1, 0], [1, 0, 0], [0, 0, 1]]) * 3
        np.testing.assert_allclose(g[0][:3, :3], r, atol=1e-5)
        np.testing.assert_allclose(a.sample_clip(1, .5)[0][0][:3, 3], [0, 0, 0], atol=1e-6)
        np.testing.assert_allclose(a.sample_clip(1, 1.0)[0][0][:3, 3], [0, 5, 0], atol=1e-6)

    def test_gltf_morph_weights_interpolation(self):
        b, doc = self.morph_scene()
        t = b.accessor([0., 1.], 5126, 'SCALAR')
        step_out = b.accessor([0., 0., 1., .75], 5126, 'SCALAR')
        doc['animations'] = [{'name': 'step_weights',
                              'channels': [{'sampler': 0, 'target': {'node': 0, 'path': 'weights'}}],
                              'samplers': [{'input': t, 'output': step_out, 'interpolation': 'STEP'}]}]
        a = import_scene(b.write(self.d / 'step_weights.gltf', doc))[1][0]
        self.assertEqual(a.clips[0].samplers[0].width, 2)
        np.testing.assert_allclose(a.sample_clip(0, .5)[1], [0, 0])
        np.testing.assert_allclose(a.sample_clip(0, 1.0)[1], [1, .75])

        # CUBICSPLINE weights: each key stores in-tangent, value, out-tangent
        # for every target, flattened as scalar accessor elements.
        b, doc = self.morph_scene()
        t = b.accessor([0., 1.], 5126, 'SCALAR')
        cubic = [0, 0, 0, 0, 2, 0, 0, 4, 1, 2, 0, 0]
        cubic_out = b.accessor(cubic, 5126, 'SCALAR')
        doc['animations'] = [{'name': 'cubic_weights',
                              'channels': [{'sampler': 0, 'target': {'node': 0, 'path': 'weights'}}],
                              'samplers': [{'input': t, 'output': cubic_out,
                                            'interpolation': 'CUBICSPLINE'}]}]
        a = import_scene(b.write(self.d / 'cubic_weights.gltf', doc))[1][0]
        g, w = a.sample_clip(0, .25)
        np.testing.assert_allclose(w, [.4375, .125], atol=1e-6)
        pos, _ = a.deform(g, w)
        np.testing.assert_allclose(pos[0], [10.875, 0, 0], atol=1e-5)
        np.testing.assert_allclose(pos[1], [12, .875, .5], atol=1e-5)

        # Weights animation must use a SCALAR accessor; a VEC2 carrying the
        # same total element count is rejected.
        doc['animations'][0]['samplers'][0]['interpolation'] = 'LINEAR'
        doc['animations'][0]['samplers'][0]['output'] = b.accessor([[0, 0], [1, 1]], 5126, 'VEC2')
        with self.assertRaisesRegex(ValueError, 'Invalid weights animation output'):
            import_scene(b.write(self.d / 'bad_weights_shape.gltf', doc))

        # Weights channels must target a node carrying a morphing mesh.
        b, doc = self.morph_scene()
        t = b.accessor([0., 1.], 5126, 'SCALAR')
        out = b.accessor([0., 1.], 5126, 'SCALAR')
        doc['nodes'].append({'name': 'empty'})
        doc['scenes'][0]['nodes'].append(1)
        doc['animations'] = [{'name': 'bad_weights_node',
                              'channels': [{'sampler': 0, 'target': {'node': 1, 'path': 'weights'}}],
                              'samplers': [{'input': t, 'output': out, 'interpolation': 'LINEAR'}]}]
        with self.assertRaisesRegex(ValueError, 'Weights animation target has no mesh'):
            import_scene(b.write(self.d / 'weights_no_mesh.gltf', doc))

    def test_gltf_skinned_morph_actor(self):
        b, doc = self.skinned_scene()
        prim = doc['meshes'][0]['primitives'][0]
        prim['targets'] = [
            {'POSITION': b.accessor([[0,0,0],[0,0,0],[0,1,0],[0,1,0]], 5126, 'VEC3'),
             'NORMAL': b.accessor([[0,0,0],[0,0,0],[1,0,0],[1,0,0]], 5126, 'VEC3')},
            {'POSITION': b.accessor([[0,0,0],[0,0,0],[0,0,1],[0,0,1]], 5126, 'VEC3')},
        ]
        doc['meshes'][0]['weights'] = [.5, .5]
        # A skinned mesh ignores its own node transform; animation drives the
        # node's weights. Combine both in one clip.
        doc['nodes'][2]['translation'] = [10, 0, 0]
        wtimes = b.accessor([0., 1.], 5126, 'SCALAR')
        wout = b.accessor([0., 0., 1., 1.], 5126, 'SCALAR')
        doc['animations'][0]['samplers'].append(
            {'input': wtimes, 'output': wout, 'interpolation': 'LINEAR'})
        doc['animations'][0]['channels'].append(
            {'sampler': 1, 'target': {'node': 2, 'path': 'weights'}})
        path = b.write(self.d / 'skinned_morph.gltf', doc)
        a = import_scene(path)[1][0]
        self.assertEqual(len(a.targets), 2)
        np.testing.assert_allclose(a.default_weights, [.5, .5])
        self.assertEqual([c.path for c in a.clips[0].channels], ['rotation', 'weights'])

        rest, w = a.sample_clip(-1, 0)
        np.testing.assert_allclose(w, [.5, .5])
        pos, nrm = a.deform(rest, w)
        np.testing.assert_allclose(pos[2:], [[1, .5, .5], [1.5, .5, .5]], atol=1e-5)
        np.testing.assert_allclose(nrm[2:], [[.4472136, 0, .8944272]] * 2, atol=1e-5)

        bent, w = a.sample_clip(0, 1.0)
        np.testing.assert_allclose(w, [1, 1])
        pos, nrm = a.deform(bent, w)
        # Vertex 2 is at (1,0,0) and does not move around the x=1 joint origin;
        # vertex 3 at x=1.5 lands at y=0.5 after the 90 degree bend.
        np.testing.assert_allclose(pos[2], [0, 0, 1], atol=1e-5)
        np.testing.assert_allclose(pos[3], [0, .5, 1], atol=1e-5)
        np.testing.assert_allclose(nrm[2:], [[0, .70710678, .70710678]] * 2, atol=1e-5)

        baked, baked_actors = import_scene(path, 1.0, True)
        self.assertEqual(baked_actors, [])
        verts, _, _ = self.read_tile(baked, 2)
        np.testing.assert_allclose(verts[2:4, :3], [[0, 0, 1], [0, .5, 1]], atol=1e-5)

    def test_gltf_weights_channel_scoped_to_mesh_node(self):
        # A joint/ancestor node may carry its own morphing mesh. Its weights
        # channel must stay on that actor, not leak into the skinned child's clip.
        b, doc = self.skinned_scene()
        pos = np.array([[0,0,0],[1,0,0],[0,1,0]], dtype='<f4')
        nrm = np.tile([0,0,1], (3,1)).astype('<f4')
        uv = np.zeros((3,2), dtype='<f4')
        doc['meshes'].append({'weights': [0.], 'primitives': [{
            'attributes': {'POSITION': b.accessor(pos, 5126, 'VEC3'),
                           'NORMAL': b.accessor(nrm, 5126, 'VEC3'),
                           'TEXCOORD_0': b.accessor(uv, 5126, 'VEC2')},
            'indices': b.accessor([0,1,2], 5123, 'SCALAR'), 'material': 0,
            'targets': [{'POSITION': b.accessor([[0,0,0],[0,0,0],[0,0,1]], 5126, 'VEC3')}]}]})
        doc['nodes'][1]['mesh'] = 1
        t = b.accessor([0., 1.], 5126, 'SCALAR')
        out = b.accessor([0., 1.], 5126, 'SCALAR')
        doc['animations'][0]['samplers'].append(
            {'input': t, 'output': out, 'interpolation': 'LINEAR'})
        doc['animations'][0]['channels'].append(
            {'sampler': 1, 'target': {'node': 1, 'path': 'weights'}})
        actors = import_scene(b.write(self.d / 'joint_morph.gltf', doc))[1]
        by_name = {a.name: a for a in actors}
        self.assertEqual(set(by_name), {'joint', 'mesh'})
        self.assertEqual([c.path for c in by_name['mesh'].clips[0].channels], ['rotation'])
        self.assertEqual([c.path for c in by_name['joint'].clips[0].channels],
                         ['rotation', 'weights'])

    def test_gltf_actor_limits(self):
        b, doc = self.skinned_scene()
        del doc['meshes'][0]['primitives'][0]['attributes']['JOINTS_0']
        with self.assertRaisesRegex(ValueError, 'missing JOINTS_0'):
            import_scene(b.write(self.d / 'no_joints.gltf', doc))

        b, doc = self.skinned_scene()
        zero = b.accessor(np.zeros((4,4), dtype='<u1'), 5121, 'VEC4', normalized=True)
        doc['meshes'][0]['primitives'][0]['attributes']['WEIGHTS_0'] = zero
        with self.assertRaisesRegex(ValueError, 'zero skin weight'):
            import_scene(b.write(self.d / 'zero_weights.gltf', doc))

        b, doc = self.skinned_scene()
        bad = b.accessor(np.full((4,4), 2, dtype='<u1'), 5121, 'VEC4')
        doc['meshes'][0]['primitives'][0]['attributes']['JOINTS_0'] = bad
        with self.assertRaisesRegex(ValueError, 'Joint index out of range'):
            import_scene(b.write(self.d / 'bad_joint.gltf', doc))

        b, doc = self.skinned_scene()
        attrs = doc['meshes'][0]['primitives'][0]['attributes']
        attrs['JOINTS_1'] = b.accessor(np.zeros((4,4), dtype='<u1'), 5121, 'VEC4')
        attrs['WEIGHTS_1'] = b.accessor(np.zeros((4,4), dtype='<u1'), 5121, 'VEC4', normalized=True)
        wdata = np.zeros((4,4), dtype='<u1')
        wdata[:, :2] = 128
        attrs['WEIGHTS_0'] = b.accessor(wdata, 5121, 'VEC4', normalized=True)
        with self.assertWarnsRegex(UserWarning, 'JOINTS_1/WEIGHTS_1 dropped'):
            a = import_scene(b.write(self.d / 'influences.gltf', doc))[1][0]
        np.testing.assert_allclose(a.weights, [[.5,.5,0,0]]*4, atol=1e-6)

        b, doc = self.skinned_scene()
        doc['meshes'][0]['primitives'][0]['attributes']['WEIGHTS_0'] = b.accessor(
            np.array([[65535,0,0,0]]*4, dtype='<u2'), 5123, 'VEC4')
        a = import_scene(b.write(self.d / 'u16_weights.gltf', doc))[1][0]
        np.testing.assert_allclose(a.weights, [[1,0,0,0]]*4, atol=1e-6)

        b, doc = self.skinned_scene()
        doc['skins'][0]['joints'] = [0] * (MAX_JOINTS + 1)
        with self.assertRaisesRegex(ValueError, f'{MAX_JOINTS} joint limit'):
            import_scene(b.write(self.d / 'too_many_joints.gltf', doc))

        b, doc = self.morph_scene()
        d0 = b.accessor(np.zeros((3,3), dtype='<f4'), 5126, 'VEC3')
        prim = doc['meshes'][0]['primitives'][0]
        prim['targets'] = [{'POSITION': d0}] * (MAX_TARGETS + 1)
        doc['meshes'][0]['weights'] = [0.] * (MAX_TARGETS + 1)
        with self.assertRaisesRegex(ValueError, f'{MAX_TARGETS} morph target limit'):
            import_scene(b.write(self.d / 'too_many_targets.gltf', doc))

        b, doc = self.morph_scene()
        prim = doc['meshes'][0]['primitives'][0]
        doc['meshes'][0]['primitives'].append(dict(prim, targets=[]))
        with self.assertRaisesRegex(ValueError, 'same target count'):
            import_scene(b.write(self.d / 'mismatch.gltf', doc))

        b, doc = self.morph_scene()
        prim = doc['meshes'][0]['primitives'][0]
        prim['attributes']['JOINTS_0'] = b.accessor(np.zeros((3,4), dtype='<u1'), 5121, 'VEC4')
        prim['attributes']['WEIGHTS_0'] = b.accessor(np.ones((3,4), dtype='<u1'), 5121, 'VEC4', normalized=True)
        with self.assertRaisesRegex(ValueError, 'Skin attributes without a skin'):
            import_scene(b.write(self.d / 'no_skin.gltf', doc))

        b, doc = self.skinned_scene()
        doc['nodes'][2]['skin'] = 5
        with self.assertRaisesRegex(ValueError, 'Invalid skin index'):
            import_scene(b.write(self.d / 'bad_skin.gltf', doc))

        b, doc = self.morph_scene()
        doc['nodes'][0]['extensions'] = {'EXT_mesh_gpu_instancing': {
            'attributes': {'TRANSLATION': b.accessor([[0,0,0]], 5126, 'VEC3')}}}
        with self.assertRaisesRegex(ValueError, 'Instancing is not supported'):
            import_scene(b.write(self.d / 'instanced_actor.gltf', doc))

    def test_gltf_actor_pack_v3(self):
        b, doc = self.skinned_scene()
        path = b.write(self.d / 'actor.gltf', doc)
        tiles, actors = import_scene(path)
        for raw in (False, True):
            out = self.d / f'actor_{raw}.vera'
            pack(out, tiles, raw=raw, actors=actors)
            buf = out.read_bytes()
            self.assertEqual(struct.unpack_from('<8sII', buf), (b'VERAAS01', 0, 3))
            self.assertEqual(struct.unpack_from('<QII', buf, 16), (32, 1, 0))
        with self.assertRaisesRegex(ValueError, 'Expected 1 to'):
            pack(self.d / 'empty.vera', [])
        baked, baked_actors = import_scene(path, 0, True)
        out = self.d / 'baked.vera'
        pack(out, baked, raw=False)
        self.assertEqual(struct.unpack_from('<I', out.read_bytes(), 12)[0], 1)
        self.assertEqual(baked_actors, [])
        cli = self.d / 'cli_actor.vera'
        subprocess.run([sys.executable, str(root / 'tools/assets.py'), 'convert', str(path), str(cli),
                        '--raw'], check=True)
        self.assertEqual(struct.unpack_from('<8sII', cli.read_bytes()), (b'VERAAS01', 0, 3))
        cli_baked = self.d / 'cli_baked.vera'
        subprocess.run([sys.executable, str(root / 'tools/assets.py'), 'convert', str(path), str(cli_baked),
                        '--bake-pose', '--seconds', '1', '--raw'], check=True)
        self.assertEqual(struct.unpack_from('<8sII', cli_baked.read_bytes()), (b'VERAAS01', 1, 1))

    def test_settled_cutoff(self):
        # Cutoff 0 promises that no sample is rejected. Only provable cases may claim it.
        solid, holes = (1,1,bytes([9,9,9,255])), (2,1,bytes([9,9,9,255,9,9,9,254]))
        cases = [(dict(), None, 0), (dict(), solid, 0), (dict(), holes, -1),
                 (dict(alpha_cutoff=.5), solid, 0), (dict(alpha_cutoff=.5), holes, .5),
                 (dict(alpha_cutoff=.5), None, 0), (dict(geometry_opacity=.4), None, -1),
                 (dict(alpha_cutoff=.5,geometry_opacity=.4), solid, .5),
                 (dict(alpha_cutoff=.25,geometry_opacity=.4), solid, 0),
                 (dict(transmission_weight=.75), solid, 0)]
        for params,image,expected in cases:
            mesh = Mesh()
            mesh.add(material(**params),image)
            self.assertEqual(struct.unpack_from('<72f',mesh.materials)[67],expected,(params,image))
        # The large profile texture arrives as a strided view of 32-bit texels.
        for leaves,expected in [(False,0),(True,.5)]:
            mesh = Mesh()
            mesh.add(material(alpha_cutoff=.5),profile_texture(1024,3,leaves))
            self.assertEqual(struct.unpack_from('<72f',mesh.materials)[67],expected)

    def test_gltf_glb(self):
        for glb in [True, False]:
            path = self.make_gltf(glb)
            verts,mats,texels = self.read_tile(import_tiles(path,.5))
            np.testing.assert_allclose(verts[0,:6],[1,2,0,0,0,1])
            self.assertEqual(mats[13],.75)
            self.assertEqual(mats[17],200)
            self.assertEqual(mats[54],0)
            self.assertEqual(mats[68:71],(0,2,2))
            self.assertEqual(texels[:4],bytes([255,0,3,255]))
            subprocess.run([sys.executable,str(root/'tools/assets.py'),'convert',str(path),
                            str(self.d/'cli.vera'),'--raw'],check=True)

    def lod_gltf(self):
        doc = json.loads(self.make_gltf(False).read_text())
        del doc['animations']
        doc['materials'] += [{'pbrMetallicRoughness':{'baseColorFactor':rgb+[1]}} for rgb in ([1,0,0],[0,0,1])]
        doc['meshes'] += [{'primitives':[{'attributes':{'POSITION':0},'material':m}]} for m in (1,2)]
        return doc

    def base_colors(self, tiles):
        from asset_pack import SLOTS
        at = SLOTS['base_color'][0]
        return [self.read_tile(tiles,level)[1][at:at+3] for level in range(3)]

    def test_gltf_node_lods(self):
        doc = self.lod_gltf()
        # Lower levels are separate nodes. Listing one in the scene must not draw it twice.
        doc['nodes'][1].update(extensions={'MSFT_lod':{'ids':[2,3]}},extras={'MSFT_screencoverage':[.5,.2,.01]})
        doc['nodes'] += [{'mesh':1,'translation':[0,0,5]},{'mesh':2}]
        doc['nodes'][0]['children'] += [2]
        doc['scenes'][0]['nodes'] += [3]
        path = self.d/'lod.gltf'
        path.write_text(json.dumps(doc))
        tiles = import_tiles(path)
        self.assertEqual(len(tiles),1)
        # Coarse, middle and detail pages hold the lowest, middle and highest level.
        self.assertEqual(self.base_colors(tiles),[(0,0,1),(1,0,0),(1,1,1)])
        # A level keeps its own node transform under the shared parent.
        np.testing.assert_allclose(self.read_tile(tiles,1)[0][0,:3],[0,2,5])
        np.testing.assert_allclose(self.read_tile(tiles,0)[0][0,:3],[0,2,0])
        doc['nodes'][1]['extensions']['MSFT_lod']['ids'] = [2]
        path.write_text(json.dumps(doc))
        self.assertEqual(self.base_colors(import_tiles(path))[:2],[(1,0,0),(1,0,0)])
        doc['nodes'][1]['extensions']['MSFT_lod']['ids'] = [9]
        path.write_text(json.dumps(doc))
        with self.assertRaisesRegex(ValueError,'MSFT_lod'):
            import_tiles(path)

    def test_gltf_material_lods(self):
        doc = self.lod_gltf()
        doc['materials'][0]['extensions']['MSFT_lod'] = {'ids':[1,2]}
        path = self.d/'material.gltf'
        path.write_text(json.dumps(doc))
        tiles = import_tiles(path)
        self.assertEqual(self.base_colors(tiles),[(0,0,1),(1,0,0),(1,1,1)])
        np.testing.assert_array_equal(self.read_tile(tiles,0)[0][:,:3],self.read_tile(tiles,2)[0][:,:3])

    def test_gltf_instancing(self):
        doc = self.lod_gltf()
        # Accessor 3 holds two VEC3 values, (0,0,0) and (2,0,0).
        attributes = {'TRANSLATION':3}
        doc['nodes'][1]['extensions'] = {'EXT_mesh_gpu_instancing':{'attributes':attributes}}
        path = self.d/'instances.gltf'
        doc['accessors'].append(dict(doc['accessors'][3],type='VEC4',count=1,byteOffset=60))
        path.write_text(json.dumps(doc))
        tiles = import_tiles(path)
        self.assertEqual(len(tiles),2)
        np.testing.assert_allclose([t[0] for t in tiles],[[.5,2.5,0],[2.5,2.5,0]])
        attributes['ROTATION'] = 4
        path.write_text(json.dumps(doc))
        with self.assertRaisesRegex(ValueError,'differ in count'):
            import_tiles(path)

    def test_bad_gltf(self):
        path = self.make_gltf(False)
        doc = json.loads(path.read_text())
        doc['bufferViews'][0]['byteLength'] = 2
        path.write_text(json.dumps(doc))
        with self.assertRaisesRegex(ValueError, 'accessor range'):
            import_tiles(path)

    def test_sparse_gltf(self):
        path = self.make_gltf(False)
        doc = json.loads(path.read_text())
        # Byte zero of 0.0 is the sparse vertex index, VEC3 at offset 12 is replacement.
        doc['accessors'][0]['sparse'] = {'count':1,'indices':{'bufferView':0,'componentType':5121},
                                          'values':{'bufferView':0,'byteOffset':12}}
        path.write_text(json.dumps(doc))
        verts,_,_ = self.read_tile(import_tiles(path))
        self.assertEqual(verts[0,0],1)


    @unittest.skipUnless(Usd,'requires usd-core')
    def test_usd_composition(self):
        layer = self.d / 'base.usda'
        layer.write_text('''#usda 1.0
def Xform "Part" {
    def Material "Glass" {
        token outputs:mtlx:surface.connect = </Part/Glass/Sh.outputs:out>
        def Shader "Sh" {
            uniform token info:id = "ND_open_pbr_surface_surfaceshader"
            color3f inputs:base_color = (1,0.8,0.7)
            float inputs:transmission_depth = 200
            float inputs:transmission_weight = 0.75
            token outputs:out
        }
    }
    def Mesh "Panel" (
        prepend apiSchemas = ["MaterialBindingAPI"]
    ) {
        rel material:binding = </Part/Glass>
        point3f[] points = [(0,0,0),(100,0,0),(100,0,100),(0,0,100)]
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0,1,2,3]
        texCoord2f[] primvars:st = [(0,0),(1,0),(1,1),(0,1)] (
            interpolation = "vertex"
        )
    }
}
''')
        path = self.d / 'root.usda'
        path.write_text('''#usda 1.0
(
    metersPerUnit = 0.01
    upAxis = "Z"
)
def Xform "Panel1" (
    references = @base.usda@</Part>
    instanceable = true
) {}
def Xform "Panel2" (
    references = @base.usda@</Part>
    instanceable = true
) {
    double3 xformOp:translate = (200,0,0)
    uniform token[] xformOpOrder = ["xformOp:translate"]
}
''')
        tiles = import_tiles(path)
        self.assertEqual(len(tiles),2)
        verts,mats,_ = self.read_tile(tiles)
        np.testing.assert_allclose(verts[2,0:3],[1,1,0])
        np.testing.assert_allclose(verts[2,6:8],[1,0])
        self.assertEqual(mats[13],.75)
        self.assertEqual(mats[17],200)
        self.assertAlmostEqual(tiles[1][0][0],2.5)

    @unittest.skipUnless(MaterialX,'requires MaterialX')
    def test_materialx_graph(self):
        path = self.d / 'sign.mtlx'
        path.write_text('''<materialx version="1.39">
          <time name="clock" type="float"/>
          <sin name="pulse" type="float">
            <input name="in" type="float" nodename="clock"/>
          </sin>
          <checkerboard name="tiles" type="color3">
            <input name="color1" type="color3" value="1, 0, 0"/>
            <input name="uvtiling" type="vector2" value="2, 2"/>
            <input name="color2" type="color3" value="0, 1, 0"/>
          </checkerboard>
          <open_pbr_surface name="sign" type="surfaceshader">
            <input name="emission_luminance" type="float" nodename="pulse"/>
            <input name="base_color" type="color3" nodename="tiles"/>
          </open_pbr_surface>
        </materialx>''')
        scene = import_tiles(path)
        _,mats,data = self.read_tile(scene)
        self.assertEqual(mats[68:72],(256,256,256,1))
        self.assertEqual(struct.unpack_from('<I',data)[0],3)
        self.assertEqual([data[i] for i in [4,20,36]],[1,11,81])
        self.assertEqual(data[1024:1028],bytes([0,255,0,255]))
        self.assertEqual(data[1536:1540],bytes([255,0,0,255]))
        self.assertEqual(self.read_tile(scene,0)[1][69],8)
        path.write_text(path.read_text().replace('sin ','unimplemented ').replace('</sin>','</unimplemented>'))
        with self.assertRaisesRegex(ValueError,'sign.*unimplemented'):
            import_tiles(path)

    @unittest.skipUnless(MaterialX,'requires MaterialX')
    def test_materialx_image(self):
        path = self.d / 'map.mtlx'
        image = Image.new('RGB',(2,2))
        image.putpixel((0,0),(102,0,255))
        image.save(self.d/'map.png')
        path.write_text('''<materialx version="1.39">
          <nodegraph name="gr">
            <image name="tex" type="color3"><input name="file" type="filename" value="map.png"/></image>
            <output name="color" type="color3" nodename="tex"/>
          </nodegraph>
          <open_pbr_surface name="sign" type="surfaceshader">
            <input name="base_color" type="color3" nodegraph="gr" output="color"/>
          </open_pbr_surface>
        </materialx>''')
        _,_,data = self.read_tile(import_tiles(path))
        self.assertEqual(data[:8],bytes([102,0,255,255,0,0,0,255]))


if __name__ == '__main__':
    unittest.main()
