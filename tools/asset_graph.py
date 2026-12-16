"""MaterialX graph translation shared by USD and standalone MaterialX imports."""
from __future__ import annotations
from dataclasses import dataclass
import struct
import numpy as np
from PIL import Image
from asset_pack import material, SLOTS
from asset_import import Appearance, check


@dataclass
class Node:
    op: str
    inputs: dict


# Opcodes are shared with material_graph.slang. Constants and inputs live in
# SSA registers, so cycles never reach the GPU and evaluation has a hard cap.
BINARY = {'add':4, 'subtract':5, 'multiply':6, 'divide':7, 'min':8, 'max':9, 'power':10}
UNARY = {'sin':11, 'cos':12, 'absval':13, 'floor':14, 'fract':15, 'normalize':16}
LIVE = {'time':1, 'frame':2, 'facingratio':3, 'viewdirection':17}
DYNAMIC_SLOTS = {'base_weight','base_color','specular_roughness','specular_weight',
                 'coat_weight','fuzz_weight','emission_luminance','emission_color'}


def visit(node):
    if isinstance(node,Node):
        yield node
        for child in node.inputs.values():
            yield from visit(child)


def operands(node):
    t, attrs = node.op,node.inputs
    if t in BINARY:
        return [attrs['in1'], attrs['in2']]
    if t in UNARY or t=='convert':
        return [attrs['in']]
    if t=='mix':
        return [attrs['bg'],attrs['fg'],attrs['mix']]
    if t=='clamp':
        return [attrs['in'],attrs.get('low',0),attrs.get('high',1)]
    if t in LIVE:
        return []
    if t=='constant':
        return [attrs['value']]
    raise ValueError(f'Unsupported MaterialX node {t}')


def emit(expressions):
    program = bytearray()

    def add(raw):
        n = len(program) // 16
        check(n<16,'A live MaterialX graph must fit 16 operations')
        program.extend(raw)
        return n

    def register(node):
        if not isinstance(node,Node):
            xs = np.broadcast_to(np.asarray(node,float),(3,))
            check(np.isfinite(xs).all(), 'Non-finite dynamic constant')
            return add(struct.pack('<I3f',0,*xs))
        regs = [register(arg) for arg in operands(node)]
        if node.op in ('convert','constant'):
            return regs[0]
        ops = {**BINARY,**UNARY,**LIVE,'mix':18,'clamp':19}
        return add(struct.pack('<4I',ops[node.op],*(regs+[0]*(3-len(regs)))))

    for name, node in expressions.items():
        check(name in DYNAMIC_SLOTS,f'Dynamic MaterialX input {name} is not supported')
        r = register(node)
        add(struct.pack('<4I',32+SLOTS[name][0],r,0,0))
    return struct.pack('<I',len(program)//16)+program if program else b''


def to_linear(a):
    return np.where(a<=.04045,a/12.92,((a+.055)/1.055)**2.4)


def to_srgb(a):
    a = np.clip(a,0,1)
    return np.where(a<=.0031308,12.92*a,1.055*a**(1/2.4)-.055)


def evaluate(node,uv=None):
    if not isinstance(node,Node):
        return np.asarray(node,dtype=float)
    op,attrs = node.op,node.inputs
    if op == 'texcoord':
        check(attrs.get('index',0)==0 and uv is not None, 'Only the first UV set can be baked')
        return uv
    if op == 'image':
        image = attrs['pixels']
        coord = evaluate(attrs['texcoord'],uv) if 'texcoord' in attrs else uv
        a = np.asarray(image,dtype=np.float32)/255
        h,w = a.shape[:2]
        rgb = a[((1-coord[...,1])*h).astype(int)%h,(coord[...,0]*w).astype(int)%w,:3]
        return to_linear(rgb) if attrs.get('srgb',True) else rgb
    if op == 'checkerboard':
        st = evaluate(attrs.get('texcoord',Node('texcoord',{})),uv)
        tile = np.floor(st*attrs.get('uvtiling',[8,8])+attrs.get('uvoffset',[0,0])).astype(int)
        return np.where((tile.sum(axis=-1,keepdims=True)%2)==0,
                        evaluate(attrs.get('color1',1),uv),evaluate(attrs.get('color2',0),uv))
    if op == 'extract':
        index = int(attrs['index'])
        return evaluate(attrs['in'],uv)[...,index:index+1]
    args = [evaluate(x,uv) for x in operands(node)]
    functions = {'add':np.add, 'subtract':np.subtract,'multiply':np.multiply,
                 'divide':np.divide,'min':np.minimum,'max':np.maximum,'power':np.power,
                 'absval':np.abs, 'sin':np.sin,'cos':np.cos,'floor':np.floor,
                 'fract':lambda x:x-np.floor(x),'normalize':lambda x:x/np.maximum(1e-8,np.linalg.norm(x,axis=-1,keepdims=True)),
                 'mix':lambda a,b,w:a+(b-a)*w,'clamp':np.clip,
                 'convert':lambda x:x,'constant':lambda x:x}
    return functions[op](*args)


def openpbr(inputs):
    dynamic = {}
    baked = None
    constants = {}
    for name, node in inputs.items():
        check(name in SLOTS and SLOTS[name][0]<67, f'Unknown OpenPBR input {name}')
        nodes = list(visit(node))
        if any(n.op in LIVE for n in nodes):
            dynamic[name] = node
            continue
        if any(n.op in ('texcoord','image','checkerboard') for n in nodes):
            check(name=='base_color','Only static base_color graphs can bake UV inputs')
            size = [n.inputs['pixels'].size for n in nodes if n.op=='image']
            w,h = max(size,key=lambda wh:wh[0]*wh[1]) if size else (256,256)
            check(w*h <= 4096**2, 'Texture graph exceeds 16 megapixels')
            # Evaluate in horizontal strips to bound peak intermediate arrays.
            rgb = np.empty((h,w,3),dtype=np.uint8)
            for start in range(0,h,64):
                end = min(h,start+64)
                uv = np.stack(np.meshgrid((np.arange(w)+.5)/w,1-(np.arange(start,end)+.5)/h),-1)
                values = evaluate(node,uv)
                check(np.isfinite(values).all(),'Non-finite texture value')
                rgb[start:end] = np.rint(to_srgb(values)*255)
            baked = Image.fromarray(rgb).convert('RGBA')
            constants[name] = [1]*3
        else:
            result = evaluate(node)
            if SLOTS[name][1]==1:
                check(result.size==1,f'Expected scalar value at {name}')
                result = result.item()
            constants[name] = result
    return Appearance(material(**constants), baked, program=emit(dynamic))
