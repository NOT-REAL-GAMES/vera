"""Offline geometry, animation and OpenPBR conversion to Vera's three-LOD tiles."""
from __future__ import annotations
import base64
from dataclasses import dataclass, field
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

    def generate(level, *, proxy=True):
        mesh = Mesh()
        parts = pages[level]
        triangles = sum(len(idx) for _,idx,_ in parts)
        # Conservative permanent proxy for large batches. Tiny meshes cost
        # less to retain exactly than to replace with a box.
        if proxy and level == 0 and triangles > (AUTHORED_COARSE_TRIANGLES if authored else 48):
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


def quat_from_matrix(r):
    """xyzw quaternion for a 3x3 rotation matrix."""
    m = np.asarray(r, dtype=float)
    tr = m[0,0] + m[1,1] + m[2,2]
    if tr > 0:
        s = math.sqrt(tr + 1.0) * 2
        w = .25 * s
        x = (m[2,1] - m[1,2]) / s
        y = (m[0,2] - m[2,0]) / s
        z = (m[1,0] - m[0,1]) / s
    elif m[0,0] > m[1,1] and m[0,0] > m[2,2]:
        s = math.sqrt(1.0 + m[0,0] - m[1,1] - m[2,2]) * 2
        w = (m[2,1] - m[1,2]) / s
        x = .25 * s
        y = (m[0,1] + m[1,0]) / s
        z = (m[0,2] + m[2,0]) / s
    elif m[1,1] > m[2,2]:
        s = math.sqrt(1.0 + m[1,1] - m[0,0] - m[2,2]) * 2
        w = (m[0,2] - m[2,0]) / s
        x = (m[0,1] + m[1,0]) / s
        y = .25 * s
        z = (m[1,2] + m[2,1]) / s
    else:
        s = math.sqrt(1.0 + m[2,2] - m[0,0] - m[1,1]) * 2
        w = (m[1,0] - m[0,1]) / s
        x = (m[0,2] + m[2,0]) / s
        y = (m[1,2] + m[2,1]) / s
        z = .25 * s
    q = np.array([x,y,z,w], dtype=float)
    return q / max(float(np.linalg.norm(q)), 1e-20)


def decompose_matrix(m):
    """Translation, xyzw rotation and scale from a row-major 4x4 matrix."""
    m = np.asarray(m, dtype=float)
    check(m.shape == (4,4) and np.isfinite(m).all(), 'Invalid node matrix')
    t = m[:3,3].copy()
    linear = m[:3,:3]
    scale = np.linalg.norm(linear, axis=0)
    check(np.all(scale > 1e-12), 'Singular node matrix')
    rot = linear / scale
    if np.linalg.det(rot) < 0:
        scale[0] = -scale[0]
        rot[:,0] = -rot[:,0]
    return t, quat_from_matrix(rot), scale


def node_trs(node):
    if 'matrix' in node:
        return decompose_matrix(np.array(node['matrix'],dtype=float).reshape(4,4).T)
    return (np.array(node.get('translation',[0,0,0]),dtype=float),
            np.array(node.get('rotation',[0,0,0,1]),dtype=float),
            np.array(node.get('scale',[1,1,1]),dtype=float))


def trs_matrix(t, r, s):
    m = np.eye(4)
    m[:3,:3] = quat_matrix(r) * np.asarray(s, dtype=float)[None,:]
    m[:3,3] = np.asarray(t, dtype=float)
    return m


def transform(node):
    return trs_matrix(*node_trs(node))


MAX_JOINTS = 256
MAX_TARGETS = 64


@dataclass
class ClipSampler:
    interpolation: str
    width: int
    times: np.ndarray
    values: np.ndarray


@dataclass
class ClipChannel:
    target_node: int
    path: str
    sampler: int


@dataclass
class Clip:
    name: str
    samplers: list
    channels: list


@dataclass
class ActorNode:
    parent: int
    gltf_index: int
    translation: np.ndarray
    rotation: np.ndarray
    scale: np.ndarray
    name: str


def compute_normals(points, triangles):
    n = np.zeros_like(points, dtype=float)
    a,b,c = points[triangles[:,0]], points[triangles[:,1]], points[triangles[:,2]]
    face = np.cross(b-a, c-a)
    for corner in range(3):
        np.add.at(n, triangles[:,corner], face)
    return unit(n)


@dataclass
class Actor:
    name: str
    vertices: np.ndarray
    indices: np.ndarray
    materials: list
    texels: bytes
    joints: np.ndarray
    weights: np.ndarray
    targets: list
    default_weights: np.ndarray
    nodes: list
    joint_nodes: list
    inverse_bind: np.ndarray
    mesh_node: int
    clips: list
    bind_center: np.ndarray = field(default_factory=lambda: np.zeros(3))
    bind_radius: float = 0.0
    animated_center: np.ndarray = field(default_factory=lambda: np.zeros(3))
    animated_radius: float = 0.0
    gltf_joint_nodes: list = field(default_factory=list)

    def rest_trs(self):
        return [(n.translation.copy(), n.rotation.copy(), n.scale.copy()) for n in self.nodes]

    def global_matrices(self, trs):
        n = len(self.nodes)
        out = [None] * n
        active = set()
        def get(i):
            if out[i] is not None:
                return out[i]
            check(i not in active, 'Actor node cycle')
            active.add(i)
            t,r,s = trs[i]
            local = trs_matrix(t,r,s)
            p = self.nodes[i].parent
            out[i] = local if p < 0 else get(p) @ local
            active.remove(i)
            return out[i]
        for i in range(n):
            get(i)
        return out

    def sample_clip(self, clip_index, time):
        trs = self.rest_trs()
        weights = np.asarray(self.default_weights, dtype=float).copy()
        if clip_index is not None and 0 <= clip_index < len(self.clips):
            clip = self.clips[clip_index]
            node_map = {node.gltf_index: i for i,node in enumerate(self.nodes)}
            mesh_gltf = self.nodes[self.mesh_node].gltf_index
            for channel in clip.channels:
                i = node_map.get(channel.target_node)
                if i is None:
                    continue
                sampler = clip.samplers[channel.sampler]
                value = sample(sampler.times, sampler.values, time, sampler.interpolation,
                               channel.path == 'rotation')
                if channel.path == 'weights':
                    if channel.target_node == mesh_gltf:
                        weights = np.asarray(value, dtype=float).copy()
                else:
                    t,r,s = trs[i]
                    if channel.path == 'translation':
                        t = np.asarray(value, dtype=float)
                    elif channel.path == 'rotation':
                        r = np.asarray(value, dtype=float)
                    elif channel.path == 'scale':
                        s = np.asarray(value, dtype=float)
                    trs[i] = (t,r,s)
        return self.global_matrices(trs), weights

    def skin_matrices(self, joint_globals):
        return np.matmul(np.asarray(joint_globals, dtype=float)[self.joint_nodes], self.inverse_bind)

    def deform(self, joint_globals, weights):
        pos = self.vertices[:,0:3].astype(float).copy()
        nrm = self.vertices[:,3:6].astype(float).copy()
        weights = np.asarray(weights, dtype=float)
        for t, (vi, pd, nd) in enumerate(self.targets):
            w = float(weights[t]) if t < len(weights) else 0.0
            if w != 0 and len(vi):
                np.add.at(pos, vi, w * pd)
                np.add.at(nrm, vi, w * nd)
        skin = self.skin_matrices(joint_globals)
        blended = np.einsum('nk,nkij->nij', self.weights.astype(float), skin[self.joints])
        pos_h = np.concatenate([pos, np.ones((len(pos),1))], axis=1)
        out_pos = np.einsum('nij,nj->ni', blended, pos_h)[:,:3]
        out_nrm = np.einsum('nij,nj->ni', blended[:,:3,:3], nrm)
        out_nrm = unit(out_nrm)
        return out_pos, out_nrm

    def bounds_for(self, joint_globals, weights):
        pos, _ = self.deform(joint_globals, weights)
        lo, hi = pos.min(axis=0), pos.max(axis=0)
        center = (lo + hi) * .5
        radius = float(np.linalg.norm(pos - center, axis=1).max())
        return center, radius

    def geometry_bytes(self):
        verts = np.ascontiguousarray(self.vertices, dtype='<f4')
        indices = np.ascontiguousarray(self.indices, dtype='<u4')
        materials = b''.join(struct.pack('<72f', *m) for m in self.materials)
        texels = bytes(self.texels)
        check(len(texels) % 4 == 0, 'Invalid actor texel count')
        return struct.pack('<4I', len(verts), indices.size, len(self.materials), len(texels)//4) + \
               verts.tobytes() + indices.tobytes() + materials + texels

    def skin_bytes(self):
        n = len(self.vertices)
        w = np.clip(self.weights.astype(float), 0, None)
        w = w / np.maximum(w.sum(axis=1, keepdims=True), 1e-20)
        q = np.floor(w * 65535.0 + .5).astype(np.int64)
        diff = 65535 - q.sum(axis=1)
        idx = np.argmax(q, axis=1)
        q[np.arange(n), idx] += diff
        q = np.clip(q, 0, 65535).astype('<u2')
        j = self.joints.astype('<u2')
        data = np.concatenate([j, q], axis=1).astype('<u2')
        return struct.pack('<4I', n, 0, 0, 0) + data.tobytes()

    def morph_bytes(self):
        out = bytearray(struct.pack('<I', len(self.targets)))
        out += np.asarray(self.default_weights, dtype='<f4').tobytes()
        for vi, pd, nd in self.targets:
            vi = np.asarray(vi, dtype='<u4')
            pd = np.asarray(pd, dtype='<f4').reshape(-1,3)
            nd = np.asarray(nd, dtype='<f4').reshape(-1,3)
            check(len(vi) == len(pd) == len(nd), 'Invalid morph target')
            out += struct.pack('<I', len(vi))
            if len(vi):
                arr = np.empty((len(vi), 7), dtype='<u4')
                arr[:,0] = vi
                arr[:,1:4] = pd.view('<u4')
                arr[:,4:7] = nd.view('<u4')
                out += arr.tobytes()
        return bytes(out)

    def skeleton_bytes(self):
        name = self.name.encode('utf-8')
        out = bytearray(struct.pack('<4I', len(self.nodes), len(self.joint_nodes), self.mesh_node, len(name)))
        out += name
        for node in self.nodes:
            n = node.name.encode('utf-8')
            out += struct.pack('<ii3f4f3fI', node.parent, node.gltf_index,
                               *node.translation, *node.rotation, *node.scale, len(n))
            out += n
        out += np.asarray(self.joint_nodes, dtype='<u4').tobytes()
        ibm = np.asarray(self.inverse_bind, dtype='<f4').transpose(0,2,1)
        out += ibm.tobytes()
        return bytes(out)

    def clips_bytes(self):
        interp = {'LINEAR':0, 'STEP':1, 'CUBICSPLINE':2}
        paths = {'translation':0, 'rotation':1, 'scale':2, 'weights':3}
        out = bytearray(struct.pack('<I', len(self.clips)))
        for clip in self.clips:
            name = clip.name.encode('utf-8')
            out += struct.pack('<I', len(name)) + name
            out += struct.pack('<II', len(clip.samplers), len(clip.channels))
            for s in clip.samplers:
                times = np.asarray(s.times, dtype='<f4').ravel()
                values = np.asarray(s.values, dtype='<f4').reshape(-1, s.width)
                out += struct.pack('<4I', interp[s.interpolation], s.width, len(times), values.size)
                out += times.tobytes() + values.tobytes()
            for c in clip.channels:
                out += struct.pack('<3I', c.target_node, paths[c.path], c.sampler)
        return bytes(out)

    def blocks(self):
        return [self.geometry_bytes(), self.skin_bytes(), self.morph_bytes(),
                self.skeleton_bytes(), self.clips_bytes()]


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
    def __init__(self, path, *, preview=False):
        self.path = path
        self.preview = preview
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
        # A first-pose preview can defer RGB decoding. Preserve cutout silhouettes
        # for both the primary visibility pass and shadow rays.
        if 'baseColorTexture' in pbr and (not self.preview or alpha != 'OPAQUE'):
            texinfo = pbr['baseColorTexture']
            tex = self.doc['textures'][texinfo['index']]
            image = self.doc['images'][tex['source']]
            data = local_bytes(image['uri'],self.path.parent) if 'uri' in image else self.view(image['bufferView'])
            result.image = decode_image(data)
            if self.preview:
                result.image.thumbnail((128, 128))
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

    def node_trs(self, i):
        return node_trs(self.doc['nodes'][i])

    def parents(self):
        nodes = self.doc.get('nodes',[])
        parent = [-1] * len(nodes)
        for i,n in enumerate(nodes):
            for c in n.get('children',[]):
                check(isinstance(c,int) and 0 <= c < len(nodes), 'Invalid child node')
                check(parent[c] == -1, 'Node has multiple parents')
                parent[c] = i
        return parent

    def sample_animation(self, anim_index, seconds):
        """Sample one animation without mutating the document."""
        doc = self.doc
        nodes = doc.get('nodes',[])
        anims = doc.get('animations',[])
        trs, weights = {}, {}
        if not anims:
            return trs, weights
        check(0 <= anim_index < len(anims), 'Invalid animation index')
        anim = anims[anim_index]
        for channel in anim['channels']:
            target = channel['target']
            key = target['path']
            node_index = target.get('node')
            check(isinstance(node_index,int) and 0 <= node_index < len(nodes), 'Invalid animation target node')
            check(key in ('translation','rotation','scale','weights'), f'Unsupported animation target {key}')
            s = anim['samplers'][channel['sampler']]
            times = self.accessor(s['input']).ravel()
            data = self.accessor(s['output'])
            kind = s.get('interpolation','LINEAR')
            check(kind in ('LINEAR','STEP','CUBICSPLINE'), 'Unsupported animation interpolation '+kind)
            if key == 'weights':
                mesh_index = nodes[node_index].get('mesh')
                check(mesh_index is not None, 'Weights animation target has no mesh')
                mesh = doc['meshes'][mesh_index]
                target_count = max((len(p.get('targets',[])) for p in mesh['primitives']), default=0)
                check(target_count > 0, 'Weights animation target mesh has no morph targets')
                check(data.shape[1] == 1, 'Invalid weights animation output')
                expected = len(times) * (3 if kind=='CUBICSPLINE' else 1) * target_count
                check(data.size == expected, 'Invalid weights animation output count')
                values = data.reshape(len(times)*(3 if kind=='CUBICSPLINE' else 1), target_count)
                weights[node_index] = sample(times, values, seconds, kind, False)
            else:
                width = 4 if key == 'rotation' else 3
                check(data.shape[1] == width, f'Invalid {key} animation output width')
                trs.setdefault(node_index, {})[key] = sample(times, data, seconds, kind, key=='rotation')
        return trs, weights

    def pose(self, seconds):
        """Write the first animation's TRS values at one time into the nodes."""
        doc = self.doc
        nodes = doc.get('nodes',[])
        if not doc.get('animations'):
            return
        trs, _ = self.sample_animation(0, seconds)
        for i, updates in trs.items():
            nodes[i].pop('matrix', None)
            nodes[i].update(updates)

    def clips_for_nodes(self, node_set, mesh_node):
        clips = []
        for anim in self.doc.get('animations',[]):
            samplers, channels, sampler_map = [], [], {}
            for channel in anim['channels']:
                target = channel['target']
                key = target['path']
                node_index = target.get('node')
                if node_index not in node_set:
                    continue
                check(key in ('translation','rotation','scale','weights'), f'Unsupported animation target {key}')
                # A weights channel drives the morph weights of its target node.
                # Ancestors/joints included for skeleton playback may carry their
                # own meshes and weights channels, which belong to other actors.
                if key == 'weights' and node_index != mesh_node:
                    continue
                s = anim['samplers'][channel['sampler']]
                times = self.accessor(s['input']).ravel().astype('<f4')
                data = self.accessor(s['output'])
                kind = s.get('interpolation','LINEAR')
                check(kind in ('LINEAR','STEP','CUBICSPLINE'), 'Unsupported animation interpolation '+kind)
                if key == 'weights':
                    mesh_index = self.doc['nodes'][node_index].get('mesh')
                    check(mesh_index is not None, 'Weights animation target has no mesh')
                    mesh = self.doc['meshes'][mesh_index]
                    target_count = max((len(p.get('targets',[])) for p in mesh['primitives']), default=0)
                    check(target_count > 0, 'Weights animation target mesh has no morph targets')
                    width = target_count
                    check(data.shape[1] == 1, 'Invalid weights animation output')
                    expected = len(times) * width * (3 if kind=='CUBICSPLINE' else 1)
                    check(data.size == expected, 'Invalid weights animation output count')
                    values = data.reshape(-1, target_count)
                else:
                    width = 4 if key == 'rotation' else 3
                    check(data.shape[1] == width, f'Invalid {key} animation output width')
                    values = data.astype('<f4')
                expected = len(times) * width * (3 if kind=='CUBICSPLINE' else 1)
                check(values.size == expected, 'Invalid animation output count')
                if channel['sampler'] not in sampler_map:
                    sampler_map[channel['sampler']] = len(samplers)
                    samplers.append(ClipSampler(kind, width, times, values.astype('<f4')))
                channels.append(ClipChannel(node_index, key, sampler_map[channel['sampler']]))
            clips.append(Clip(anim.get('name', f'animation_{len(clips)}'), samplers, channels))
        return clips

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

    def node_has_actor(self, node):
        if 'mesh' not in node:
            return False
        if 'skin' in node:
            return True
        mesh = self.doc['meshes'][node['mesh']]
        return any(p.get('targets') for p in mesh['primitives'])

    def actor_nodes(self):
        nodes = self.doc.get('nodes',[])
        stand_ins = self.lod_nodes()
        return {i for i,n in enumerate(nodes) if i not in stand_ins and self.node_has_actor(n)}

    def actor_for_node(self, node_index):
        doc = self.doc
        nodes = doc.get('nodes',[])
        node = nodes[node_index]
        check('mesh' in node, 'Actor node without a mesh')
        check('EXT_mesh_gpu_instancing' not in node.get('extensions',{}),
              'Instancing is not supported on deforming actors')
        mesh_index = node['mesh']
        check(isinstance(mesh_index,int) and not isinstance(mesh_index,bool) and
              0 <= mesh_index < len(doc.get('meshes',[])), 'Invalid mesh index')
        mesh = doc['meshes'][mesh_index]
        prims = mesh['primitives']
        check(prims, 'Actor mesh has no primitives')
        target_counts = [len(p.get('targets',[])) for p in prims]
        check(len(set(target_counts)) == 1, 'All primitives of a morphing mesh must have the same target count')
        target_count = target_counts[0]
        check(target_count <= MAX_TARGETS, f'Actor exceeds the {MAX_TARGETS} morph target limit')
        skin_index = node.get('skin')
        check(skin_index is None or (isinstance(skin_index,int) and not isinstance(skin_index,bool) and
                                     0 <= skin_index < len(doc.get('skins',[]))), 'Invalid skin index')
        skeleton_root = None
        if skin_index is not None:
            skin = doc['skins'][skin_index]
            check(isinstance(skin.get('joints'),list), 'Skin joints must be a list')
            joints_gltf = list(skin['joints'])
            check(0 < len(joints_gltf) <= MAX_JOINTS, f'Actor exceeds the {MAX_JOINTS} joint limit')
            check(all(isinstance(j,int) and 0 <= j < len(nodes) for j in joints_gltf), 'Invalid skin joint')
            if 'inverseBindMatrices' in skin:
                ibm = self.accessor(skin['inverseBindMatrices']).astype(float)
                check(ibm.shape == (len(joints_gltf),16), 'Invalid inverse bind matrix count')
                ibm = ibm.reshape(len(joints_gltf),4,4).transpose(0,2,1)
            else:
                ibm = np.tile(np.eye(4), (len(joints_gltf),1,1))
            check(np.isfinite(ibm).all(), 'Non-finite inverse bind matrix')
            skeleton_root = skin.get('skeleton')
        else:
            check(target_count > 0, 'Actor node has neither a skin nor morph targets')
            joints_gltf = [node_index]
            ibm = np.eye(4)[None,:,:]
        actor_mesh = Mesh()
        mat_cache = {}
        verts_parts, idx_parts, joints_parts, weights_parts = [], [], [], []
        target_entries = [[] for _ in range(target_count)]
        vertex_offset = 0
        for prim in prims:
            points, ids, appearance, normals, uv = self.primitive(prim, 0)
            points = np.asarray(points, dtype=float)
            ids = np.asarray(ids, dtype=np.int64).reshape(-1,3)
            check(len(points) and len(ids), 'Expected non-empty triangle mesh')
            check(ids.min() >= 0 and ids.max() < len(points), 'Out-of-range vertex index')
            if normals is None:
                normals = compute_normals(points, ids)
            else:
                normals = unit(np.asarray(normals, dtype=float))
            check(normals.shape == points.shape, 'Wrong normal count')
            if uv is None:
                uv = np.zeros((len(points),2))
            uv = np.asarray(uv, dtype=float)
            if appearance.uv_transform is not None:
                t = appearance.uv_transform
                a = t.get('rotation',0)
                uv = (uv * t.get('scale',[1,1])) @ np.array([[math.cos(a), math.sin(a)],[-math.sin(a),math.cos(a)]])
                uv += t.get('offset',[0,0])
            check(uv.shape == (len(points),2), 'Wrong UV count')
            key = prim.get('material')
            if key not in mat_cache:
                mat_cache[key] = appearance.to_mesh(actor_mesh, 2)
            mat_index = mat_cache[key]
            attrs = prim['attributes']
            if skin_index is not None:
                check('JOINTS_0' in attrs and 'WEIGHTS_0' in attrs,
                      'Skinned primitive is missing JOINTS_0 or WEIGHTS_0')
                ja = doc['accessors'][attrs['JOINTS_0']]
                check(ja['componentType'] in (5121,5123), 'JOINTS_0 must use unsigned byte or short')
                check(not ja.get('normalized'), 'JOINTS_0 must not be normalized')
                j = self.accessor(attrs['JOINTS_0'])
                check(j.shape == (len(points),4), 'JOINTS_0 must be VEC4')
                j = j.astype(np.int64)
                wa = doc['accessors'][attrs['WEIGHTS_0']]
                check(wa['componentType'] in (5121,5123,5126),
                      'WEIGHTS_0 must use unsigned byte, short or float')
                w = self.accessor(attrs['WEIGHTS_0']).astype(float)
                if wa['componentType'] != 5126 and not wa.get('normalized'):
                    w /= np.iinfo(np.dtype({5121:'u1',5123:'<u2'}[wa['componentType']])).max
                check(w.shape == (len(points),4), 'WEIGHTS_0 must be VEC4')
                if 'JOINTS_1' in attrs or 'WEIGHTS_1' in attrs:
                    warnings.warn(f'{self.path}: actor {node_index} has more than four skin influences; '
                                  'JOINTS_1/WEIGHTS_1 dropped')
                check(np.isfinite(w).all() and np.all(w >= 0), 'Invalid skin weights')
                sums = w.sum(axis=1)
                check(np.all(sums > 0), 'Vertex has zero skin weight')
                w = w / sums[:,None]
                check(np.all(j >= 0) and np.all(j < len(joints_gltf)), 'Joint index out of range')
            else:
                check('JOINTS_0' not in attrs and 'WEIGHTS_0' not in attrs,
                      'Skin attributes without a skin')
                j = np.zeros((len(points),4), dtype=np.int64)
                w = np.zeros((len(points),4), dtype=float)
                w[:,0] = 1.0
            targets = prim.get('targets',[])
            for t in range(target_count):
                target = targets[t] if t < len(targets) else {}
                pos_delta = self.accessor(target['POSITION']).astype(float) if 'POSITION' in target else np.zeros((len(points),3))
                nrm_delta = self.accessor(target['NORMAL']).astype(float) if 'NORMAL' in target else np.zeros((len(points),3))
                check(pos_delta.shape == (len(points),3) and nrm_delta.shape == (len(points),3),
                      'Wrong morph target count')
                mask = np.any(pos_delta != 0, axis=1) | np.any(nrm_delta != 0, axis=1)
                if np.any(mask):
                    local_ids = np.nonzero(mask)[0]
                    target_entries[t].append((local_ids + vertex_offset, pos_delta[mask], nrm_delta[mask]))
            v = np.zeros((len(points),9), dtype='<f4')
            v[:,0:3], v[:,3:6], v[:,6:8] = points, normals, uv
            v.view('<u4')[:,8] = mat_index
            verts_parts.append(v)
            idx_parts.append(ids + vertex_offset)
            joints_parts.append(j.astype('<u2'))
            weights_parts.append(w.astype('<f4'))
            vertex_offset += len(points)
        vertices = np.concatenate(verts_parts, axis=0)
        indices = np.concatenate(idx_parts, axis=0).astype('<u4')
        joints = np.concatenate(joints_parts, axis=0)
        weights = np.concatenate(weights_parts, axis=0)
        targets = []
        for t in range(target_count):
            if target_entries[t]:
                vi = np.concatenate([e[0] for e in target_entries[t]]).astype('<u4')
                pd = np.concatenate([e[1] for e in target_entries[t]], axis=0).astype('<f4')
                nd = np.concatenate([e[2] for e in target_entries[t]], axis=0).astype('<f4')
            else:
                vi = np.zeros(0, dtype='<u4')
                pd = np.zeros((0,3), dtype='<f4')
                nd = np.zeros((0,3), dtype='<f4')
            targets.append((vi, pd, nd))
        materials = [list(struct.unpack_from('<72f', actor_mesh.materials, i*288))
                     for i in range(len(actor_mesh.materials)//288)]
        texels = bytes(actor_mesh.texels)
        if 'weights' in node:
            dw = np.asarray(node['weights'], dtype=float)
        elif 'weights' in mesh:
            dw = np.asarray(mesh['weights'], dtype=float)
        else:
            dw = np.zeros(target_count, dtype=float)
        check(dw.shape == (target_count,), 'Morph weight count does not match targets')
        check(np.isfinite(dw).all(), 'Non-finite morph weight')
        parents = self.parents()
        needed = set()
        def add_ancestors(i):
            seen = set()
            while i >= 0:
                check(i not in seen, 'glTF scene cycle')
                seen.add(i)
                needed.add(i)
                i = parents[i]
        for j in joints_gltf:
            add_ancestors(j)
        add_ancestors(node_index)
        if skeleton_root is not None:
            check(isinstance(skeleton_root,int) and 0 <= skeleton_root < len(nodes), 'Invalid skeleton root')
            add_ancestors(skeleton_root)
        ordered = sorted(needed)
        node_map = {g:i for i,g in enumerate(ordered)}
        actor_nodes = []
        for g in ordered:
            n = nodes[g]
            t,r,s = node_trs(n)
            actor_nodes.append(ActorNode(node_map.get(parents[g],-1), g, t, r, s,
                                         n.get('name', f'node_{g}')))
        actor = Actor(
            name=node.get('name', f'actor_{node_index}'), vertices=vertices, indices=indices,
            materials=materials, texels=texels, joints=joints, weights=weights, targets=targets,
            default_weights=dw.astype('<f4'), nodes=actor_nodes,
            joint_nodes=[node_map[g] for g in joints_gltf], inverse_bind=ibm,
            mesh_node=node_map[node_index], clips=self.clips_for_nodes(needed, node_index),
            gltf_joint_nodes=joints_gltf)
        # Preview actors are immediately baked at time zero. Computing bounds
        # over every clip here would delay the first on-screen geometry.
        if self.preview:
            return actor
        rest = actor.global_matrices(actor.rest_trs())
        actor.bind_center, actor.bind_radius = actor.bounds_for(rest, actor.default_weights)
        lo, hi = np.full(3, np.inf), np.full(3, -np.inf)
        def include(globals, weights):
            nonlocal lo, hi
            pos, _ = actor.deform(globals, weights)
            lo = np.minimum(lo, pos.min(axis=0))
            hi = np.maximum(hi, pos.max(axis=0))
        include(rest, actor.default_weights)
        if target_count:
            include(rest, np.zeros(target_count))
            if target_count <= 16:
                for t in range(target_count):
                    w = np.zeros(target_count)
                    w[t] = 1.0
                    include(rest, w)
        for ci, clip in enumerate(actor.clips):
            times = set()
            for s in clip.samplers:
                ts = np.asarray(s.times, dtype=float).ravel()
                times.update(ts.tolist())
                if len(ts) > 1:
                    times.update(((ts[:-1]+ts[1:])*.5).tolist())
            if not times:
                times = {0.0}
            ts = sorted(times)
            if len(ts) > 128:
                ts = [ts[int(round(i*(len(ts)-1)/127))] for i in range(128)]
            for t in ts:
                g, w = actor.sample_clip(ci, t)
                include(g, w)
        center = (lo + hi) * .5
        actor.animated_center = center
        actor.animated_radius = float(np.linalg.norm(hi - center))
        return actor

    def build_actors(self):
        return [self.actor_for_node(i) for i in sorted(self.actor_nodes())]

    def bake_actor_tile(self, actor, seconds):
        if actor.clips:
            globals, weights = actor.sample_clip(0, seconds)
        else:
            globals, weights = actor.global_matrices(actor.rest_trs()), actor.default_weights
        pos, nrm = actor.deform(globals, weights)
        mesh = Mesh()
        verts = actor.vertices.copy()
        verts[:,0:3], verts[:,3:6] = pos, nrm
        mesh.verts = bytearray(np.ascontiguousarray(verts, dtype='<f4').tobytes())
        mesh.indices = bytearray(np.ascontiguousarray(actor.indices, dtype='<u4').tobytes())
        mesh.materials = bytearray(b''.join(struct.pack('<72f', *m) for m in actor.materials))
        mesh.texels = bytearray(actor.texels)
        center = (pos.min(axis=0) + pos.max(axis=0)) * .5
        radius = float(np.linalg.norm(pos - center, axis=1).max())
        return (center, radius, lambda level: mesh)

    def scene(self, seconds, bake_pose=False):
        check(not self.preview or bake_pose, 'A preview must use a static pose')
        doc = self.doc
        nodes = doc.get('nodes',[])
        stand_ins = self.lod_nodes()
        actor_set = self.actor_nodes()
        trs_updates, _ = self.sample_animation(0, seconds) if doc.get('animations') else ({}, {})
        actors = []
        if not bake_pose:
            actors = [self.actor_for_node(i) for i in sorted(actor_set)]

        def node_world(i, parent):
            t,r,s = self.node_trs(i)
            upd = trs_updates.get(i)
            if upd:
                if 'translation' in upd:
                    t = np.asarray(upd['translation'], dtype=float)
                if 'rotation' in upd:
                    r = np.asarray(upd['rotation'], dtype=float)
                if 'scale' in upd:
                    s = np.asarray(upd['scale'], dtype=float)
            return parent @ trs_matrix(t,r,s)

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
            world = node_world(i, parent)
            for j in n.get('children',[]):
                if j not in stand_ins:
                    yield from visit(j,world,ancestors|{i})
            if i in actor_set:
                if bake_pose:
                    yield self.bake_actor_tile(self.actor_for_node(i), seconds)
                return
            if 'mesh' not in n:
                return
            # This pack has no instance records, so each placement becomes geometry.
            placed = self.instances(n)
            lower = [nodes[j] for j in self.lods(n,len(nodes),'node')]
            for local in [np.eye(4)] if placed is None else placed:
                if self.preview:
                    if lower:
                        low = lower[-1]
                        yield make_lod_tile([parts(low, parent @ transform(low) @ local)])
                    else:
                        for part in parts(n, world @ local):
                            yield make_lod_tile([[part]])
                    continue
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
        tiles = []
        for i in self.roots():
            if i not in stand_ins:
                tiles.extend(visit(i,np.eye(4),set()))
        return tiles, actors

    def tiles(self, seconds):
        return self.scene(seconds, bake_pose=False)[0]

    def actors(self):
        return self.build_actors()


def import_scene(path, seconds=0, bake_pose=False):
    path = Path(path)
    check(math.isfinite(seconds),'Non-finite animation time')
    ext = path.suffix.lower()
    if ext in ('.gltf','.glb'):
        tiles, actors = Gltf(path).scene(seconds, bake_pose)
    elif ext in ('.usd','.usda','.usdc','.usdz','.mtlx'):
        from asset_usd import surface_tiles
        tiles, actors = list(surface_tiles(path,seconds)), []
    else:
        raise ValueError(f'Unsupported asset format {ext}')
    check(tiles or actors,f'{path}: no renderable surfaces')
    return tiles, actors


def import_tiles(path, seconds=0, bake_pose=False):
    tiles, actors = import_scene(path, seconds, bake_pose)
    if actors:
        raise ValueError(f'{path}: scene contains deforming actors; use import_scene or --bake-pose')
    return tiles
