"""Actor packs load in C++ and the pose evaluator matches the Python sampler."""
import base64
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tools'))

try:
    import numpy as np
    from asset_import import import_scene
    from asset_pack import pack
except ImportError:
    print('Converter dependencies not installed, skipping optional actor tests')
    sys.exit(77)

_COMPONENT_DTYPES = {5121: 'u1', 5123: '<u2', 5126: '<f4'}
_TYPE_WIDTHS = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}


class Builder:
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

    def accessor(self, values, component_type, type_, normalized=False):
        arr = np.ascontiguousarray(values, dtype=_COMPONENT_DTYPES[component_type])
        width = _TYPE_WIDTHS[type_]
        entry = {'bufferView': self.view(arr.reshape(-1).tobytes()),
                 'componentType': component_type, 'count': int(arr.size // width), 'type': type_}
        if normalized:
            entry['normalized'] = True
        self.accessors.append(entry)
        return len(self.accessors) - 1

    def sparse(self, count, component_type, type_, indices, values):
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


def scene(b, mixed=True):
    pos = np.array([[0,0,0],[.5,0,0],[1,0,0],[1.5,0,0]], dtype='<f4')
    nrm = np.tile([0,0,1], (4,1)).astype('<f4')
    uv = np.zeros((4,2), dtype='<f4')
    joints = np.array([[0,0,0,0],[0,1,0,0],[1,0,0,0],[1,0,0,0]], dtype='<u1')
    weights = np.array([[255,0,0,0],[128,127,0,0],[0,255,0,0],[64,0,191,0]], dtype='<u1')
    ibm = np.stack([np.eye(4), [[1,0,0,-1],[0,1,0,0],[0,0,1,0],[0,0,0,1]]])
    skin_attrs = {
        'POSITION': b.accessor(pos, 5126, 'VEC3'),
        'NORMAL': b.accessor(nrm, 5126, 'VEC3'),
        'TEXCOORD_0': b.accessor(uv, 5126, 'VEC2'),
        'JOINTS_0': b.accessor(joints, 5121, 'VEC4'),
        'WEIGHTS_0': b.accessor(weights, 5121, 'VEC4', normalized=True),
    }
    morph_attrs = {
        'POSITION': b.accessor([[0,0,0],[1,0,0],[0,1,0]], 5126, 'VEC3'),
        'NORMAL': b.accessor([[0,0,1]]*3, 5126, 'VEC3'),
        'TEXCOORD_0': b.accessor(np.zeros((3,2)), 5126, 'VEC2'),
    }
    static_attrs = {
        'POSITION': b.accessor([[0,0,0],[1,0,0],[0,1,0]], 5126, 'VEC3'),
        'NORMAL': b.accessor([[0,0,1]]*3, 5126, 'VEC3'),
        'TEXCOORD_0': b.accessor(np.zeros((3,2)), 5126, 'VEC2'),
    }
    q = math.sin(math.pi / 4)
    meshes = [
        {'primitives': [{'attributes': skin_attrs,
                         'indices': b.accessor([0,1,2,1,2,3], 5123, 'SCALAR'), 'material': 0}]},
        {'weights': [.25, .5], 'primitives': [{
            'attributes': morph_attrs,
            'indices': b.accessor([0,1,2], 5123, 'SCALAR'), 'material': 0,
            'targets': [
                {'POSITION': b.accessor([[1,0,0],[0,1,0],[0,0,1]], 5126, 'VEC3'),
                 'NORMAL': b.accessor([[1,0,0],[0,0,0],[0,0,0]], 5126, 'VEC3')},
                {'POSITION': b.sparse(3, 5126, 'VEC3', [1], [[0,0,2]])},
            ]}]},
        {'primitives': [{'attributes': static_attrs,
                         'indices': b.accessor([0,1,2], 5123, 'SCALAR'), 'material': 0}]},
    ]
    nodes = [
        {'name': 'joint0', 'children': [1]},
        {'name': 'joint1', 'translation': [1, 0, 0]},
        {'name': 'skinned', 'mesh': 0, 'skin': 0},
        {'name': 'morph', 'mesh': 1, 'translation': [0, 0, 0], 'scale': [1, 1, 1]},
        {'name': 'static', 'mesh': 2, 'translation': [5, 0, 0]},
    ]
    doc = {
        'scene': 0,
        'scenes': [{'nodes': [0, 2, 3, 4] if mixed else [0, 2, 3]}],
        'nodes': nodes,
        'meshes': meshes,
        'materials': [{'pbrMetallicRoughness': {'baseColorFactor': [.8, .7, .6, 1]}}],
        'skins': [{'joints': [0, 1],
                   'inverseBindMatrices': b.accessor(ibm.transpose(0,2,1).reshape(2,16), 5126, 'MAT4'),
                   'skeleton': 0}],
        'animations': [],
    }

    def clip(name, channels):
        anim_samplers = []
        anim_channels = []
        for target, path, times, values, interpolation, typ in channels:
            if path == 'weights' and interpolation == 'CUBICSPLINE':
                typ = 'SCALAR'
                values = np.asarray(values, dtype='<f4').reshape(-1).tolist()
            anim_samplers.append({
                'input': b.accessor(times, 5126, 'SCALAR'),
                'output': b.accessor(values, 5126, typ),
                'interpolation': interpolation})
            anim_channels.append({'sampler': len(anim_samplers) - 1,
                                  'target': {'node': target, 'path': path}})
        return {'name': name, 'channels': anim_channels, 'samplers': anim_samplers}

    doc['animations'].append(clip('linear', [
        (1, 'rotation', [0, 1], [[0,0,0,1],[0,0,q,q]], 'LINEAR', 'VEC4'),
        (1, 'translation', [0, 1], [[0,0,0],[1,2,0]], 'LINEAR', 'VEC3'),
        (3, 'translation', [0, 1], [[0,0,0],[2,0,0]], 'LINEAR', 'VEC3'),
        (3, 'weights', [0, 1], [[0,0],[1,.5]], 'LINEAR', 'SCALAR'),
    ]))
    doc['animations'].append(clip('step', [
        (1, 'translation', [0, .5, 1], [[1,0,0],[1,3,0],[1,0,0]], 'STEP', 'VEC3'),
        (3, 'rotation', [0, 1, 2], [[0,0,0,1],[0,0,q,q],[0,0,1,0]], 'STEP', 'VEC4'),
        (3, 'weights', [0, 1], [[0,0],[1,.75]], 'STEP', 'SCALAR'),
    ]))
    rot_cubic = [
        [0,0,0,0], [0,0,0,1], [0,0,.5,0],
        [0,0,.2,0], [0,0,q,q], [0,0,.3,.1],
        [0,0,0,0], [0,0,.6,.8], [0,0,0,0],
    ]
    tr_cubic = [
        [0,0,0], [0,0,0], [0,1,0],
        [0,.5,0], [0,2,0], [0,-.5,0],
        [0,0,0], [0,0,0], [0,0,0],
    ]
    doc['animations'].append(clip('cubic', [
        (1, 'rotation', [0, 1, 2], rot_cubic, 'CUBICSPLINE', 'VEC4'),
        (1, 'translation', [0, 1, 2], tr_cubic, 'CUBICSPLINE', 'VEC3'),
        (3, 'translation', [0, 1], [[0,0,0],[5,0,0],[0,0,0],
                                     [0,0,0],[7,2,0],[0,0,0]], 'CUBICSPLINE', 'VEC3'),
        (3, 'weights', [0, 1], [[0,0],[0,0],[0,0],
                                 [0,0],[1,.75],[0,0]], 'CUBICSPLINE', 'SCALAR'),
    ]))
    return doc


def expected_records(actors, times):
    records = []
    for ai, actor in enumerate(actors):
        poses = [(-1, 0.0)]
        for clip in range(3):
            poses += [(clip, t) for t in times]
        for clip, when in poses:
            if clip < 0:
                globals = actor.global_matrices(actor.rest_trs())
                weights = np.asarray(actor.default_weights, dtype=float)
            else:
                globals, weights = actor.sample_clip(clip, when)
            skin = actor.skin_matrices(globals)
            joint_globals = np.asarray(globals, dtype=float)[actor.joint_nodes]
            pos, nrm = actor.deform(globals, weights)
            values = [
                *joint_globals.ravel(),
                *np.asarray(skin, dtype=float).ravel(),
                *np.asarray(weights, dtype=float).ravel(),
                *np.column_stack([pos, nrm]).ravel(),
            ]
            records.append((ai, clip, when, len(skin), len(pos), len(weights), values))
    return records


def write_expected(path, records):
    out = [str(len(records))]
    for ai, clip, when, joints, vertices, weights, values in records:
        out.append(f'record {ai} {clip} {when!r} {joints} {vertices} {weights}')
        out.extend(' '.join(f'{float(v):.9g}' for v in values[i:i+8])
                   for i in range(0, len(values), 8))
    Path(path).write_text('\n'.join(out) + '\n')


def main():
    if len(sys.argv) != 3:
        raise SystemExit('usage: actors_test.py vera-actor-test vera-stream')
    actor_test, stream_tool = sys.argv[1], sys.argv[2]
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        b = Builder()
        mixed_doc = scene(b, True)
        actor_doc = scene(b, False)
        mixed_path = b.write(d / 'mixed.gltf', mixed_doc)
        actor_path = b.write(d / 'actor.gltf', actor_doc)

        mixed_tiles, mixed_actors = import_scene(mixed_path)
        actor_tiles, actors = import_scene(actor_path)
        if len(mixed_tiles) != 1 or len(mixed_actors) != 2:
            raise AssertionError((len(mixed_tiles), len(mixed_actors)))
        if actor_tiles != [] or len(actors) != 2:
            raise AssertionError((len(actor_tiles), len(actors)))
        if [a.name for a in actors] != ['skinned', 'morph']:
            raise AssertionError([a.name for a in actors])

        times = [0, .25, .5, .75, 1, 1.25, 1.5]
        records = expected_records(actors, times)
        expected = d / 'expected.txt'
        write_expected(expected, records)

        mixed_pack = d / 'mixed.vera'
        actor_pack = d / 'actor.vera'
        pack(mixed_pack, mixed_tiles, raw=False, actors=mixed_actors)
        pack(actor_pack, actor_tiles, raw=False, actors=actors)

        for path in (mixed_pack, actor_pack):
            result = subprocess.run([actor_test, str(path), str(expected)],
                                    capture_output=True, text=True)
            if result.returncode != 0:
                raise AssertionError(f'{path.name}: {result.stderr or result.stdout}')
            summary = subprocess.run([stream_tool, str(path)], capture_output=True, text=True)
            if summary.returncode != 0 or 'actors 2' not in summary.stdout:
                raise AssertionError(f'{path.name}: {summary.stdout}{summary.stderr}')

        corrupt = bytearray(actor_pack.read_bytes())
        corrupt[12:16] = struct.pack('<I', 4)
        bad_path = d / 'bad_version.vera'
        bad_path.write_bytes(corrupt)
        if subprocess.run([stream_tool, str(bad_path)], capture_output=True).returncode == 0:
            raise AssertionError('Unsupported pack version was accepted')
        truncated = d / 'truncated.vera'
        truncated.write_bytes(actor_pack.read_bytes()[:-8])
        if subprocess.run([stream_tool, str(truncated)], capture_output=True).returncode == 0:
            raise AssertionError('Truncated actor pack was accepted')
    print(f'actor records {len(records)}')

if __name__ == '__main__':
    main()
