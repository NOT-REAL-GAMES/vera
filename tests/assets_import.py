"""Tiny source scenes check the writer, actual packed bytes and conversion errors."""
import base64
import json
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

from asset_import import import_tiles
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
