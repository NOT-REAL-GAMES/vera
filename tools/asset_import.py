"""Offline geometry, animation and OpenPBR conversion to Vera's three-LOD tiles."""
from __future__ import annotations
import base64
from dataclasses import dataclass
import io
import json
import math
from pathlib import Path
import struct
from urllib.parse import unquote, unquote_to_bytes, urlsplit
import warnings

import numpy as np
from PIL import Image

from asset_pack import Mesh, material


def check(condition, why):
    if not condition:
        raise ValueError(why)


def local_bytes(uri, base):
    if uri.startswith('data:'):
        info, data = uri.split(',', 1)
        return base64.b64decode(data, validate=True) if info.endswith(';base64') else unquote_to_bytes(data)
    path = urlsplit(uri)
    check(not path.scheme and not path.netloc, f'Only local source assets are supported: {uri}')
    return (base / unquote(path.path)).read_bytes()


def decode_image(data):
    with Image.open(io.BytesIO(data)) as im:
        check(0 < im.width * im.height <= 64 * 1024 * 1024, 'Texture dimensions out of range')
        return im.convert('RGBA')


def unit(v):
    length = np.linalg.norm(v, axis=-1, keepdims=True)
    return v / np.maximum(length, 1e-20)


@dataclass
class Appearance:
    values: list
    image: Image.Image | None = None
    uvset: int = 0
    uv_transform: dict | None = None
    program: bytes = b''

    def to_mesh(self, mesh, level):
        tex = None
        if self.image is not None:
            image = self.image
            limit = [8, 256, max(image.size)][level]
            if max(image.size) > limit:
                image = image.copy()
                image.thumbnail((limit, limit), Image.Resampling.LANCZOS)
            tex = (*image.size, image.tobytes())
        values = self.values.copy()
        if self.program:
            # Program offsets use one-based 256-word blocks, exact in float32.
            values[71] = 1 + len(mesh.texels)//1024
            mesh.texels += self.program
            mesh.texels += bytes((-len(mesh.texels))%1024)
        return mesh.add(values, tex)


def shape(positions, triangles, mat, transform, normals=None, uv=None):
    """Transform geometry into the renderer's right-handed, metre-based world."""
    p = np.asarray(positions, dtype=np.float64)
    idx = np.array(triangles, dtype=np.int64).reshape(-1,3)
    check(p.ndim == 2 and p.shape[1] == 3 and p.size and idx.size, 'Expected non-empty triangle mesh')
    check(idx.min() >= 0 and idx.max() < len(p), 'Out-of-range vertex index')
    check(np.isfinite(transform).all() and np.isfinite(p).all(), 'Non-finite mesh data')
    linear = transform[:3, :3]
    p = p @ linear.T + transform[:3, 3]
    if np.linalg.det(linear) < 0:
        idx[:, [1,2]] = idx[:, [2,1]]
    if normals is None:
        n = np.zeros_like(p)
        a,b,c = p[idx.T]
        face = np.cross(b-a, c-a)
        for corner in idx.T:
            np.add.at(n, corner, face)
    else:
        check(np.shape(normals) == p.shape, 'Wrong normal count')
        n = np.asarray(normals) @ np.linalg.inv(linear)
    n = unit(n)
    if uv is None:
        uv = np.zeros((len(p),2))
    check(np.shape(uv) == (len(p),2), 'Wrong UV count')
    if mat.uv_transform is not None:
        t = mat.uv_transform
        a = t.get('rotation',0)
        uv = (uv * t.get('scale',[1,1])) @ np.array([[math.cos(a), math.sin(a)],[-math.sin(a),math.cos(a)]])
        uv += t.get('offset',[0,0])
    vertices = np.zeros((len(p),9),dtype='<f4')
    vertices[:,0:3],vertices[:,3:6],vertices[:,6:8] = p,n,uv
    check(np.isfinite(vertices).all(), 'Non-finite vertex data')
    return vertices, idx, mat


# The coarse page of every tile stays resident, so an authored lowest level
# larger than this is replaced by a box like any other heavy mesh.
AUTHORED_COARSE_TRIANGLES = 4096


def make_lod_tile(levels):
    """One tile from up to three authored levels, finest first.

    Each level is a list of shaped parts. The finest fills the detail page,
    the lowest the permanent coarse page and the middle one the page between.
    """
    check(levels and all(levels), 'Expected geometry at every level of detail')
    fine = np.concatenate([v[:,:3] for v,_,_ in levels[0]])
    lo, hi = fine.min(axis=0), fine.max(axis=0)
    center = (lo+hi)/2
    radius = float(np.linalg.norm(hi-center))
    authored = len(levels) > 1
    pages = [levels[-1], levels[len(levels)//2], levels[0]]

    def generate(level):
        mesh = Mesh()
        parts = pages[level]
        triangles = sum(len(idx) for _,idx,_ in parts)
        # Conservative permanent proxy for large batches. Tiny meshes cost
        # less to retain exactly than to replace with a box.
        if level == 0 and triangles > (AUTHORED_COARSE_TRIANGLES if authored else 48):
            mesh.box(*center, *np.maximum(hi-lo, .0001), parts[0][2].to_mesh(mesh, level))
            return mesh
        offset = 0
        for vertices, idx, mat in parts:
            # The ninth vertex word is an integer material index.
            vertices = vertices.copy()
            vertices.view('<u4')[:,8] = mat.to_mesh(mesh, level)
            mesh.verts += vertices.tobytes()
            mesh.indices += (idx+offset).astype('<u4').tobytes()
            offset += len(vertices)
        return mesh
    return tuple(center), radius, generate


def make_tile(positions, triangles, mat, transform, normals=None, uv=None):
    return make_lod_tile([[shape(positions, triangles, mat, transform, normals, uv)]])


def quat_matrices(q):
    """Rotation matrices for an (N,4) array of xyzw quaternions."""
    q = np.asarray(q, dtype=float)
    check(q.ndim == 2 and q.shape[1] == 4 and np.all(np.linalg.norm(q,axis=1)>1e-8), 'Invalid rotation quaternion')
    x,y,z,w = unit(q).T
    return np.stack([1-2*(y*y+z*z), 2*(x*y-w*z), 2*(x*z+w*y),
                     2*(x*y+w*z), 1-2*(x*x+z*z), 2*(y*z-w*x),
                     2*(x*z-w*y), 2*(y*z+w*x), 1-2*(x*x+y*y)],axis=1).reshape(-1,3,3)


def quat_matrix(q):
    q = np.array(q, dtype=float)
    check(q.shape == (4,) and np.linalg.norm(q)>1e-8, 'Invalid rotation quaternion')
    x,y,z,w = unit(q)
    return np.array([[1-2*(y*y+z*z), 2*(x*y-w*z), 2*(x*z+w*y)],
                     [2*(x*y+w*z), 1-2*(x*x+z*z), 2*(y*z-w*x)],
                     [2*(x*z-w*y), 2*(y*z+w*x), 1-2*(x*x+y*y)]])


def transform(node):
    if 'matrix' in node:
        return np.array(node['matrix'],dtype=float).reshape(4,4).T
    t = np.eye(4)
    t[:3,:3] = quat_matrix(node.get('rotation',[0,0,0,1])) * node.get('scale',[1]*3)
    t[:3,3] = node.get('translation',[0]*3)
    return t


def sample(times, data, when, kind, rotation):
    times = times.ravel()
    check(len(times) and np.all(np.diff(times)>0), 'Animation keys must increase')
    check(len(data)==len(times)*(3 if kind=='CUBICSPLINE' else 1), 'Invalid animation output count')
    if len(times) == 1:
        return data[int(kind=='CUBICSPLINE')]
    i = int(np.clip(np.searchsorted(times,when,side='right')-1,0,len(times)-2))
    dt = float(times[i+1]-times[i])
    u = float(np.clip((when-times[i])/dt,0,1))
    if kind == 'STEP':
        return data[i+int(u==1)]
    if kind == 'CUBICSPLINE':
        p,m,q,l = data[i*3+1:i*3+5]
        return (2*u**3-3*u**2+1)*p + (u**3-2*u**2+u)*dt*m + (3*u**2-2*u**3)*l + (u**3-u**2)*dt*q
    check(kind == 'LINEAR', 'Unsupported animation interpolation '+kind)
    p,q = data[i:i+2]
    if rotation:
        dot = float(np.dot(p,q))
        if dot < 0:
            dot, q = -dot, -q
        if dot < .9995:
            a = math.acos(dot)
            return (math.sin((1-u)*a)*p + math.sin(u*a)*q)/math.sin(a)
    return p + u*(q-p)


class Gltf:
    def __init__(self, path):
        self.path = path
        binary = None
        raw = path.read_bytes()
        if raw.startswith(b'glTF'):
            magic,version,length = struct.unpack_from('<4sII',raw)
            check(version == 2 and length == len(raw), 'Invalid GLB header')
            start = 12
            doc = None
            while start < length:
                size,kind = struct.unpack_from('<I4s',raw,start)
                start += 8
                check(size%4==0 and start+size<=length, 'Invalid GLB chunk')
                if kind == b'JSON':
                    check(doc is None and start==20,'Invalid GLB JSON chunk order')
                    doc = json.loads(raw[start:start+size])
                elif kind == b'BIN\0':
                    check(binary is None,'Duplicate GLB BIN')
                    binary = raw[start:start+size]
                start += size
            check(doc is not None, 'Missing GLB JSON')
        else:
            doc = json.loads(raw)
        self.doc = doc
        check(doc['asset']['version']=='2.0', 'Expected glTF 2.0')
        self.buffers = []
        for i,b in enumerate(doc.get('buffers',[])):
            data = local_bytes(b['uri'],path.parent) if 'uri' in b else binary if i==0 else None
            check(data is not None and 0<=b['byteLength']<=len(data), 'Invalid glTF buffer')
            self.buffers.append(memoryview(data)[:b['byteLength']])
        self.materials = {}

    def view(self, i):
        v = self.doc['bufferViews'][i]
        buf = self.buffers[v['buffer']]
        start,length = v.get('byteOffset',0),v['byteLength']
        check(start>=0 and length>0 and start+length<=len(buf), 'Invalid glTF bufferView range')
        return buf[start:start+length]

    def array(self, source, count, width, dtype):
        i = source['bufferView']
        buf = self.view(i)
        size = np.dtype(dtype).itemsize
        stride = self.doc['bufferViews'][i].get('byteStride', width*size)
        check(stride>=width*size and stride%size==0, 'Invalid glTF byteStride')
        offset = source.get('byteOffset',0)
        check(offset>=0 and offset+(count-1)*stride+width*size<=len(buf), 'Invalid glTF accessor range')
        return np.ndarray((count,width),dtype,buf,offset,(stride,size))

    def accessor(self, i):
        a = self.doc['accessors'][i]
        types = {5120:'i1',5121:'u1',5122:'<i2',5123:'<u2',5125:'<u4',5126:'<f4'}
        width = {'SCALAR':1,'VEC2':2,'VEC3':3,'VEC4':4,'MAT4':16}[a['type']]
        dtype = types[a['componentType']]
        count = a['count']
        check(isinstance(count,int) and 0<count and count*width<=64*1024*1024,'Invalid accessor count')
        arr = self.array(a,count,width,dtype) if 'bufferView' in a else np.zeros((count,width),dtype=dtype)
        if 'sparse' in a:
            s = a['sparse']
            check(0<s['count']<=count and s['indices']['componentType'] in (5121,5123,5125),'Invalid sparse accessor')
            ids = self.array(s['indices'],s['count'],1,types[s['indices']['componentType']]).ravel()
            check(np.all(ids<count) and np.all(ids[:-1]<ids[1:]),'Invalid sparse indices')
            arr = arr.copy()
            arr[ids] = self.array(s['values'],s['count'],width,dtype)
        if a.get('normalized'):
            arr = np.maximum(arr.astype(float)/np.iinfo(arr.dtype).max,-1)
        return arr

    def get_material(self, i):
        if i in self.materials:
            return self.materials[i]
        m = {} if i is None else self.doc['materials'][i]
        pbr = m.get('pbrMetallicRoughness', {})
        rgb = pbr.get('baseColorFactor',[1]*4)
        ex = m.get('extensions', {})
        volume = ex.get('KHR_materials_volume', {})
        transmission = ex.get('KHR_materials_transmission', {})
        coat = ex.get('KHR_materials_clearcoat', {})
        sheen = ex.get('KHR_materials_sheen', {})
        film = ex.get('KHR_materials_iridescence', {})
        specular = ex.get('KHR_materials_specular', {})
        emission = m.get('emissiveFactor',[0,0,0])
        alpha = m.get('alphaMode','OPAQUE')
        depth = volume.get('attenuationDistance')
        dispersion = ex.get('KHR_materials_dispersion',{}).get('dispersion',0)
        mat = material(
            color=rgb[:3], base_metalness=pbr.get('metallicFactor',1),
            specular_roughness=pbr.get('roughnessFactor',1),
            specular_weight=specular.get('specularFactor',1),
            specular_color=specular.get('specularColorFactor',[1]*3),
            specular_ior=ex.get('KHR_materials_ior',{}).get('ior',1.5),
            specular_roughness_anisotropy=ex.get('KHR_materials_anisotropy',{}).get('anisotropyStrength',0),
            geometry_opacity=rgb[3] if alpha!='OPAQUE' else 1,
            alpha_cutoff=m.get('alphaCutoff',.5) if alpha=='MASK' else -1,
            emission_color=emission, emission_luminance=ex.get('KHR_materials_emissive_strength',{}).get('emissiveStrength',1),
            transmission_weight=transmission.get('transmissionFactor',0),
            transmission_color=volume.get('attenuationColor',[1]*3) if depth is not None else [1]*3,
            transmission_depth=0 if depth is None else depth*100,
            transmission_dispersion_scale=dispersion,
            geometry_thin_walled=volume.get('thicknessFactor',0)==0,
            fuzz_weight=1 if sheen else 0,fuzz_color=sheen.get('sheenColorFactor',[0]*3),
            fuzz_roughness=sheen.get('sheenRoughnessFactor',0),
            thin_film_weight=film.get('iridescenceFactor',0),
            thin_film_thickness=film.get('iridescenceThicknessMaximum',400)*.001,
            thin_film_ior=film.get('iridescenceIor',1.3),
            coat_weight=coat.get('clearcoatFactor',0),coat_roughness=coat.get('clearcoatRoughnessFactor',0))
        result = Appearance(mat)
        if 'baseColorTexture' in pbr:
            texinfo = pbr['baseColorTexture']
            tex = self.doc['textures'][texinfo['index']]
            image = self.doc['images'][tex['source']]
            data = local_bytes(image['uri'],self.path.parent) if 'uri' in image else self.view(image['bufferView'])
            result.image = decode_image(data)
            if alpha=='OPAQUE':
                result.image.putalpha(255)
            result.uv_transform = texinfo.get('extensions',{}).get('KHR_texture_transform',{})
            result.uvset = result.uv_transform.get('texCoord',texinfo.get('texCoord',0))
        skipped = sorted(key for group in (pbr,m,*ex.values()) for key in group
                         if key.endswith('Texture') and key!='baseColorTexture')
        if skipped:
            warnings.warn(f'{self.path} material {i}: unsupported texture inputs {", ".join(skipped)}')
        self.materials[i] = result
        return result

    def pose(self, seconds):
        """Write the first animation's values at one time into the nodes."""
        doc = self.doc
        nodes = doc.get('nodes',[])
        if doc.get('animations'):
            anim = doc['animations'][0]
            for channel in anim['channels']:
                target = channel['target']
                key = target['path']
                check(key in ('translation','rotation','scale'),f'Unsupported animation target {key}')
                s = anim['samplers'][channel['sampler']]
                nodes[target['node']][key] = sample(self.accessor(s['input']),self.accessor(s['output']),
                                                    seconds,s.get('interpolation','LINEAR'),key=='rotation')

    def roots(self):
        doc = self.doc
        nodes = doc.get('nodes',[])
        if doc.get('scenes'):
            return doc['scenes'][doc.get('scene',0)].get('nodes',[])
        children = {c for n in nodes for c in n.get('children',[])}
        return [i for i in range(len(nodes)) if i not in children]

    def lods(self, item, count, what):
        """Indices of an object's lower MSFT_lod levels, highest quality first."""
        ids = item.get('extensions',{}).get('MSFT_lod',{}).get('ids',[])
        check(isinstance(ids,list) and all(isinstance(i,int) and not isinstance(i,bool) and 0<=i<count for i in ids),
              f'Invalid MSFT_lod ids on a {what}')
        return ids

    def lod_nodes(self):
        """Nodes that only stand in for another node at a distance."""
        nodes = self.doc.get('nodes',[])
        return {j for n in nodes for j in self.lods(n,len(nodes),'node')}

    def coverage(self, node):
        """MSFT_screencoverage switching hints, or [] when absent or unusable."""
        values = node.get('extras')
        values = values.get('MSFT_screencoverage') if isinstance(values,dict) else None
        if values is None:
            return []
        if not (isinstance(values,list) and all(isinstance(c,(int,float)) and not isinstance(c,bool)
                                                and math.isfinite(c) and 0<=c<=1 for c in values)):
            warnings.warn(f'{self.path}: ignoring invalid MSFT_screencoverage {values!r}')
            return []
        return values

    def instances(self, node):
        """EXT_mesh_gpu_instancing placements as (N,4,4) matrices in node space, or None."""
        ext = node.get('extensions',{}).get('EXT_mesh_gpu_instancing')
        if ext is None:
            return None
        attrs = ext.get('attributes',{})
        parts = {k:self.accessor(attrs[k]).astype(float) for k in ('TRANSLATION','ROTATION','SCALE') if k in attrs}
        check(parts, 'EXT_mesh_gpu_instancing without TRANSLATION, ROTATION or SCALE')
        count = {len(a) for a in parts.values()}
        check(len(count)==1, 'EXT_mesh_gpu_instancing attributes differ in count')
        for key,width in (('TRANSLATION',3),('ROTATION',4),('SCALE',3)):
            check(key not in parts or parts[key].shape[1]==width, f'Invalid instancing {key} accessor')
        m = np.tile(np.eye(4),(count.pop(),1,1))
        if 'ROTATION' in parts:
            m[:,:3,:3] = quat_matrices(parts['ROTATION'])
        if 'SCALE' in parts:
            m[:,:3,:3] *= parts['SCALE'][:,None,:]
        if 'TRANSLATION' in parts:
            m[:,:3,3] = parts['TRANSLATION']
        check(np.isfinite(m).all(), 'Non-finite instance transform')
        return m

    def primitive(self, prim, material_level=0):
        """Triangles and appearance of one primitive: points, indices, appearance, normals, uv.

        material_level picks a lower MSFT_lod material, clamped to the lowest one authored.
        """
        attrs = prim['attributes']
        points = self.accessor(attrs['POSITION'])
        if 'indices' in prim:
            ids = self.accessor(prim['indices'])
            check(ids.shape[1]==1 and ids.dtype.kind=='u', 'Expected unsigned scalar indices')
            ids = ids.ravel()
        else:
            ids = np.arange(len(points))
        mode = prim.get('mode',4)
        if mode == 5:
            ids = np.stack([ids[:-2],ids[1:-1],ids[2:]],axis=1)
            ids[1::2,:2] = ids[1::2,1::-1]
        elif mode == 6:
            ids = np.stack([np.full(len(ids)-2,ids[0]),ids[1:-1],ids[2:]],axis=1)
        else:
            check(mode==4, f'Unsupported primitive mode {mode}')
        index = prim.get('material')
        if material_level and index is not None:
            materials = self.doc['materials']
            chain = [index, *self.lods(materials[index],len(materials),'material')]
            index = chain[min(material_level,len(chain)-1)]
        appearance = self.get_material(index)
        key = f'TEXCOORD_{appearance.uvset}'
        uv = self.accessor(attrs[key]) if key in attrs else None
        check(appearance.image is None or uv is not None, f'Missing {key} for base texture')
        normals = self.accessor(attrs['NORMAL']) if 'NORMAL' in attrs else None
        return points, ids, appearance, normals, uv

    def material_levels(self, mesh):
        """How many material levels of detail a mesh's primitives offer."""
        materials = self.doc.get('materials',[])
        return 1+max((len(self.lods(materials[p['material']],len(materials),'material'))
                      for p in mesh['primitives'] if p.get('material') is not None),default=0)

    def tiles(self, seconds):
        doc = self.doc
        nodes = doc.get('nodes',[])
        self.pose(seconds)
        stand_ins = self.lod_nodes()

        def parts(node, world, material_level=0):
            check('mesh' in node, 'MSFT_lod level without a mesh')
            result = []
            for prim in doc['meshes'][node['mesh']]['primitives']:
                points, ids, appearance, normals, uv = self.primitive(prim, material_level)
                result.append(shape(points, ids, appearance, world, normals, uv))
            return result

        def visit(i, parent, ancestors):
            check(i not in ancestors and len(ancestors)<256, 'glTF scene cycle or excessive nesting')
            n = nodes[i]
            world = parent @ transform(n)
            check('skin' not in n, 'Skinning is not supported by the static pack')
            for j in n.get('children',[]):
                if j not in stand_ins:
                    yield from visit(j,world,ancestors|{i})
            if 'mesh' not in n:
                return
            # This pack has no instance records, so each placement becomes geometry.
            placed = self.instances(n)
            lower = [nodes[j] for j in self.lods(n,len(nodes),'node')]
            for local in [np.eye(4)] if placed is None else placed:
                if lower:
                    # Lower levels are siblings: they share the parent and the placements.
                    yield make_lod_tile([parts(n, world @ local)] +
                                        [parts(low, parent @ transform(low) @ local) for low in lower])
                    continue
                materials = self.material_levels(doc['meshes'][n['mesh']])
                if materials > 1:
                    yield make_lod_tile([parts(n, world @ local, level) for level in range(materials)])
                    continue
                for part in parts(n, world @ local):
                    yield make_lod_tile([[part]])
        for i in self.roots():
            if i not in stand_ins:
                yield from visit(i,np.eye(4),set())


def import_tiles(path, seconds=0):
    path = Path(path)
    check(math.isfinite(seconds),'Non-finite animation time')
    ext = path.suffix.lower()
    if ext in ('.gltf','.glb'):
        tiles = list(Gltf(path).tiles(seconds))
    elif ext in ('.usd','.usda','.usdc','.usdz','.mtlx'):
        from asset_usd import surface_tiles
        tiles = list(surface_tiles(path,seconds))
    else:
        raise ValueError(f'Unsupported asset format {ext}')
    check(tiles,f'{path}: no renderable surfaces')
    return tiles
