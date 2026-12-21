"""Vera pack writer, common geometry helpers, and deterministic route assets."""
import math
import os
import random
import re
import struct
import tempfile
import zlib
from pathlib import Path

# The C++ header is the single authoritative layout and defaults table.
_table = (Path(__file__).resolve().parents[1] / 'include/vera/material.hpp').read_text()
SLOTS = {}
DEFAULTS = []
for _value, _idx, _name in re.findall(r'^\s*([\d, .f-]+), // (\d+) (\w+)$', _table, re.M):
    if int(_idx) != len(DEFAULTS):
        raise ValueError('Inconsistent OpenPBR defaults')
    _values = [float(v.strip().rstrip('f')) for v in _value.split(',')]
    SLOTS[_name] = (int(_idx), len(_values))
    DEFAULTS.extend(_values)
if len(DEFAULTS) != 72:
    raise ValueError('Invalid material layout')


def material(color=(.8,.8,.8), **params):
    values = DEFAULTS.copy()
    params.setdefault('base_color', color)
    for name, value in params.items():
        i, n = SLOTS[name]
        fields = [float(value)] if n == 1 else list(map(float, value))
        if len(fields) != n or not all(map(math.isfinite, fields)):
            raise ValueError('Invalid material input ' + name)
        values[i:i+n] = fields
    return values


def normal(a, b, c):
    x,y,z = (v-u for u,v in zip(a,b))
    i,j,k = (v-u for u,v in zip(a,c))
    n = (y*k-z*j, z*i-x*k, x*j-y*i)
    return tuple(v / (math.hypot(*n) or 1) for v in n)


def _all_opaque(pixels):
    """True when every RGBA8 texel has an alpha of 255."""
    alpha = bytes(memoryview(pixels).cast('B')[3::4])
    return alpha.count(255) == len(alpha)


class Mesh:
    def __init__(self):
        self.origin = 0
        self.verts = bytearray()
        self.indices = bytearray()
        self.materials = bytearray()
        self.texels = bytearray()

    def add(self, mat, image=None):
        values = mat.copy()
        if image:
            w,h,pixels = image
            if len(pixels) != 4*w*h:
                raise ValueError('Invalid texture')
        # Cutoff 0 tells the renderer that no sample can be rejected. Settle
        # that here, where every texel is at hand. At load time the renderer
        # inspects only a bounded number of texels, and a material it cannot
        # prove solid pays for an alpha test on every fragment and ray hit.
        cutoff, opacity = values[67], values[53]
        if cutoff != 0 and opacity >= (cutoff if cutoff >= 0 else 1) and \
                (not image or _all_opaque(pixels)):
            values[67] = 0.0
        if image:
            values[68:71] = len(self.texels)//4,w,h
            self.texels += pixels
            # Aligned atlas offsets remain exactly representable as float32.
            self.texels += bytes((-len(self.texels)) % 1024)
        self.materials += struct.pack('<72f',*values)
        return len(self.materials)//288 - 1

    def vertex(self, p, n, uv, m):
        i = len(self.verts)//36
        self.verts += struct.pack('<8fI', p[0],p[1],p[2]+self.origin, *n, *uv, m)
        return i

    def quad(self, a,b,c,d,m,repeat=1):
        n = normal(a,b,c)
        i = self.vertex(a,n,(0,repeat),m)
        self.vertex(b,n,(repeat,repeat),m)
        self.vertex(c,n,(repeat,0),m)
        self.vertex(d,n,(0,0),m)
        self.indices += struct.pack('<6I',i,i+1,i+2, i,i+2,i+3)

    def box(self, x,y,z,w,h,d,m,repeat=1):
        l,r=x-w/2,x+w/2
        b,t=y-h/2,y+h/2
        f,k=z+d/2,z-d/2
        self.quad((l,b,f),(r,b,f),(r,t,f),(l,t,f),m,repeat)
        self.quad((r,b,k),(l,b,k),(l,t,k),(r,t,k),m,repeat)
        self.quad((r,b,f),(r,b,k),(r,t,k),(r,t,f),m,repeat)
        self.quad((l,b,k),(l,b,f),(l,t,f),(l,t,k),m,repeat)
        self.quad((l,t,f),(r,t,f),(r,t,k),(l,t,k),m,repeat)
        self.quad((l,b,k),(r,b,k),(r,b,f),(l,b,f),m,repeat)

    def serialize(self):
        return struct.pack('<4I', len(self.verts)//36, len(self.indices)//4,
                           len(self.materials)//288, len(self.texels)//4) + \
               self.verts + self.indices + self.materials + self.texels


class _Segments:
    """Keep large texture arrays alive without copying their pixel payloads."""
    def __init__(self):
        self.parts = []
        self.size = 0

    def __len__(self):
        return self.size

    def __iadd__(self, data):
        if len(data):
            self.parts.append(data)
            self.size += len(data)
        return self


def _profile_pages(tile):
    center,radius,make = tile
    pages = []
    for level in range(3):
        mesh = make(level, segmented=True)
        header = struct.pack('<4I',len(mesh.verts)//36,len(mesh.indices)//4,
                             len(mesh.materials)//288,len(mesh.texels)//4)
        pages.append([header,mesh.verts,mesh.indices,mesh.materials,*mesh.texels.parts])
    return center,radius,pages


def _parallel_profile(out, tiles, workers):
    """Bound the submitted queue too. Executor.map can prebuild the whole 256 GiB pack."""
    from concurrent.futures import ThreadPoolExecutor
    from collections import deque

    check = 16+64*len(tiles)
    out.seek(check)
    directory = bytearray()
    iterator = iter(tiles)
    with ThreadPoolExecutor(max_workers=workers) as pool:
        pending = deque(pool.submit(_profile_pages,next(iterator))
                        for _ in range(min(len(tiles),workers)))
        for i in range(len(tiles)):
            center,radius,pages = pending.popleft().result()
            tile = next(iterator,None)
            if tile is not None:
                pending.append(pool.submit(_profile_pages,tile))
            directory += struct.pack('<4f',*center,radius)
            for parts in pages:
                size = sum(map(len,parts))
                if not 0 < size <= 512<<20:
                    raise ValueError('Invalid profile page size')
                directory += struct.pack('<QII',out.tell(),size,size)
                for part in parts:
                    out.write(part)
            if (i+1)%81==0:
                print(f'{i+1}/{len(tiles)} tiles, {out.tell()/2**30:.2f} GiB written',flush=True)
    out.seek(16)
    out.write(directory)
    if out.tell()!=check:
        raise ValueError('Invalid profile directory size')


def _write_block(out, data, raw):
    if len(data) > (512 << 20):
        raise ValueError('Actor block exceeds 512 MiB')
    compressed = data if raw else zlib.compress(data, 1)
    block = data if len(compressed) >= len(data) else compressed
    offset = out.tell()
    out.write(block)
    return offset, len(block), len(data)


def pack(dest, tiles, raw=False, profile=False, workers=1, actors=None, *, repeat_level=False):
    # Reserve directory first and fill it as we write. Memory scales with the
    # largest tile, independent of the number of fine pages.
    dest = Path(dest)
    dest.parent.mkdir(parents=True, exist_ok=True)
    actors = list(actors) if actors else []
    if len(tiles) > 1000000 or (not tiles and not actors):
        raise ValueError('Expected 1 to 1,000,000 tiles, or actors without tiles')
    if repeat_level and workers > 1:
        raise ValueError('Repeated levels require serial pack generation')
    if actors and (profile or workers > 1):
        raise ValueError('Actor packs require serial uncompressed-profile generation')
    header_size = 32 if actors else 16
    version = 3 if actors else (2 if profile else 1)
    with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as out:
        temp = Path(out.name)
        try:
            if actors:
                out.write(struct.pack('<8sIIQII', b'VERAAS01', len(tiles), version, 0, len(actors), 0))
            else:
                out.write(struct.pack('<8sII', b'VERAAS01', len(tiles), version))
            if workers > 1:
                if not profile or not raw or workers>12:
                    raise ValueError('Parallel generation requires an uncompressed profile and up to 12 workers')
                _parallel_profile(out,tiles,workers)
            else:
                out.seek(header_size+len(tiles)*64)
                for i,(center, radius, make) in enumerate(tiles):
                    entry = struct.pack('<4f', *center, radius)
                    for level in range(3):
                        # A draft repeats one complete page. Compress it just
                        # once, but keep the sequential reader's contiguous
                        # non-overlapping layout on disk.
                        if not repeat_level or level == 0:
                            data = make(level).serialize()
                            if len(data) > (512 << 20):
                                raise ValueError('Page exceeds 512 MiB. Split source meshes')
                            compressed = data if raw else zlib.compress(data, 1)
                            block = data if len(compressed)>=len(data) else compressed
                        entry += struct.pack('<QII', out.tell(), len(block), len(data))
                        out.write(block)
                    end = out.tell()
                    out.seek(header_size+i*64)
                    out.write(entry)
                    out.seek(end)
                if actors:
                    actor_offset = out.tell()
                    out.write(bytes(128 * len(actors)))
                    entries = []
                    for actor in actors:
                        blocks = []
                        for data in actor.blocks():
                            blocks.append(_write_block(out, data, raw))
                        entry = struct.pack('<8f', *actor.bind_center, actor.bind_radius,
                                            *actor.animated_center, actor.animated_radius)
                        entry += b''.join(struct.pack('<QII', *b) for b in blocks)
                        entry += struct.pack('<QII', 0, 0, 0)
                        if len(entry) != 128:
                            raise ValueError('Invalid actor entry size')
                        entries.append(entry)
                    end = out.tell()
                    out.seek(actor_offset)
                    for entry in entries:
                        out.write(entry)
                    out.seek(0)
                    out.write(struct.pack('<8sIIQII', b'VERAAS01', len(tiles), 3,
                                          actor_offset, len(actors), 0))
                    out.seek(end)
        except BaseException:
            out.close()
            temp.unlink(missing_ok=True)
            raise
    os.replace(temp,dest)


def texture(size, seed, leaves=False):
    if size >= 1024:
        # Large stress packs are emitted a page at a time. Keep the high
        # frequency data unique so the operating system really has to read it.
        import numpy as np
        rng = np.random.default_rng(seed & ((1<<64)-1))
        tone = rng.integers(200,256,(size,size),dtype=np.uint8)
        if leaves:
            y = (np.arange(size,dtype=np.float32)+.5)[:,None]/size
            x = (np.arange(size,dtype=np.float32)+.5)/size
            mask = (np.abs(.5-x) < (.08+.34*y)*(.8+.2*np.sin(y*55)))
            mask &= rng.integers(0,100,(size,size),dtype=np.uint8)>=13
            alpha = np.where(mask,np.uint32(0xff000000),np.uint32(0))
        else:
            tone[:size//64,:] = 128
            tone[:,:size//64] = 128
            alpha = np.uint32(0xff000000)
        pixels = np.multiply(tone,np.uint32(0x10101),dtype=np.uint32)
        pixels |= alpha
        return size,size,memoryview(pixels.astype('<u4',copy=False)).cast('B')
    rng = random.Random(seed)
    pixels=bytearray()
    for y in range(size):
        for x in range(size):
            tone=rng.randrange(200,256)
            if leaves:
                u,v=(x+.5)/size,(y+.5)/size
                opaque=abs(.5-u) < (.08+.34*v) * (.8+.2*math.sin(v*55)) and rng.random()>.13
            else:
                opaque=True
                if size>=16 and (x==0 or y==0):
                    tone=128
            pixels.extend((tone,tone,tone,255 if opaque else 0))
    return size,size,pixels


def environment(tile, level, seed, size, compact=False, segmented=False):
    rng=random.Random(seed)
    kind,x,z=tile
    m=Mesh()
    if segmented:
        m.texels = _Segments()
    extent=[8, min(64,size), size][level]
    tilemap=texture(extent,seed)
    def color(rgb, **kwargs):
        return m.add(material(rgb,**kwargs))
    if kind=='room':
        m.origin=z
        wall=m.add(material((.73,.52,.31),specular_roughness=.65),tilemap)
        floor=color((.15,.19,.23),coat_weight=.85,coat_roughness=.22)
        trim=color((.65,.35,.13),base_metalness=.75)
        wood=color((.24,.07,.02))
        m.box(0,-.12,0,12,.24,20,floor)
        m.box(0,6,0,12,.2,20,wall)
        m.box(0,3,10,12,6,.3,wall)
        m.box(0,5,-10,12,2,.3,wall)
        for side in (-1,1):
            m.box(side*6,3,0,.2,6,20,wall,5)
            m.box(side*4,2,-10,4,4,.3,wall)
            for col in range(-8,10,4):
                m.box(side*5,3,col,.55,6,.55,wood)
                m.box(side*3.7,.6,col,1.8,1.2,1.2,wood)
                if level:
                    for y in (.3,5.6):
                        m.box(side*5,y,col,.8,.45,.8,trim)
                    m.box(side*3.7,1.24,col,2,.1,1.4,trim)
                    for j in range(1+3*level):
                        mat=color((.1,.4,.65),transmission_weight=.75,transmission_color=(.5,.85,1),
                                  transmission_depth=22) if not j else trim
                        m.box(side*3.7+(j-3)*.22,1.55,col,.15,.48,.18,mat)
        for i in range(-5,6):
            m.box(i, .005,0, .015,.01,20,trim)
        for j in range(-9,10):
            m.box(0,.005,j,12,.01,.015,trim)
    elif kind=='forest':
        soil=m.add(material((.16,.24,.09),specular_roughness=.9),tilemap)
        bark=color((.2,.08,.025))
        leaf=m.add(material((.08,.42,.07),geometry_thin_walled=True,
                            alpha_cutoff=.5,subsurface_weight=.12),texture(extent,seed+1,True))
        if compact and not level:
            m.quad((x-12,0,z+12),(x+12,0,z+12),(x+12,0,z-12),(x-12,0,z-12),soil,12)
        else:
            m.box(x,-.25,z,24,.5,24,soil,12)
        for _ in range(16):
            a,b=x+rng.uniform(-11,11),z+rng.uniform(-11,11)
            if abs(a)<3:
                continue
            h=rng.uniform(4,11)
            if compact and not level:
                m.quad((a-.2,0,b-.1),(a+.2,0,b+.1),(a+.2,h*.6,b+.1),(a-.2,h*.6,b-.1),bark)
            else:
                m.box(a,h*.3,b,.35,h*.6,.35,bark)
            for j in range(2+level*3):
                angle=j*math.pi/(2+level*3)
                dx,dz=math.cos(angle)*2.3,math.sin(angle)*2.3
                m.quad((a-dx,h*.25,b-dz),(a+dx,h*.25,b+dz),
                       (a+dx,h,b+dz),(a-dx,h,b-dz),leaf)
    else:
        asphalt=m.add(material((.12,.15,.21),specular_roughness=.78),tilemap)
        stone=color((.36,.38,.43))
        frame=color((.04,.08,.11),base_metalness=.8)
        window=color((.14,.33,.48),coat_weight=1,specular_roughness=.12)
        neon=color((1,.5,.2),emission_color=(1,.35,.08),emission_luminance=5)
        if compact and not level:
            m.quad((x-12,0,z+12),(x+12,0,z+12),(x+12,0,z-12),(x-12,0,z-12),asphalt,12)
        else:
            m.box(x,-.18,z,24,.36,24,asphalt,12)
        for side in (-1,1):
            if not compact or level:
                m.box(x+side*5,.05,z,2,.1,24,stone)
            for k in range(2):
                cz=z+(k-.5)*12
                floors=rng.randint(3,8)
                height=floors*3
                facade=color((rng.uniform(.25,.7),rng.uniform(.23,.5),rng.uniform(.25,.55)))
                m.box(x+side*8.8,height*.5,cz,5.6,height,10,facade)
                if level:
                    for j in range(floors):
                        for win in range(3):
                            m.box(x+side*5.95,j*3+1.55,cz+(win-1)*3,.15,1.9,1.9,window)
                        if level==2:
                            m.box(x+side*5.75,j*3+.1,cz,.6,.18,10.5,frame)
                    m.box(x+side*5.64,3,cz,.6,.6,6,neon)
                    m.box(x+side*8,height+.8,cz,2,1.6,3,stone)
                if level==2:
                    m.box(x+side*4.25,1.6,cz+2,.11,3.2,.11,frame)
                    m.box(x+side*4.25,3.2,cz+2,.34,.46,.34,neon)
        for j in range(-10,12,4):
            if compact and not level:
                continue
            m.box(x,.012,z+j,.14,.02,1.8,stone)
    return m


def route_tiles(scale=1, seed=273, texture_size=64):
    from functools import partial
    tiles=[('room',0,0)]
    for col in range(-2*scale,2*scale+1):
        for row in range(8*scale):
            tiles.append(('city' if row%8<3 else 'forest',24*col,-22-row*24))
    return [((x,4,z),17,partial(environment,(kind,x,z),seed=seed+i,size=texture_size))
            for i,(kind,x,z) in enumerate(tiles)]


PROFILE_GIB = {'small':2,'large':64,'massive':256}


def profile_tiles(name, seed=273):
    """Each 192 m district contains 2 GiB of unique full-detail texture maps."""
    from functools import partial
    result = []
    for index in range(PROFILE_GIB[name]//2):
        origin = -300*index
        start = ('room',0,origin)
        result.append(((0,4,origin),17,partial(environment,start,seed=seed+len(result),size=64)))
        for column in range(-3,5):
            for row in range(10):
                x,z = 24*column, origin-22-24*row
                kind = 'city' if row<3 or row==9 else 'forest'
                # 32 city and 48 forest tiles, 128 unique RGBA8 maps in total.
                make = partial(environment,(kind,x,z),seed=seed+2*len(result),size=2048,compact=name!="small")
                result.append(((x,4,z),17,make))
    return result
