"""Convert Amazon Lumberyard Bistro v5.2 textures to Vera's paired RGBA8 maps."""
from functools import lru_cache
from io import BytesIO
from pathlib import Path
import struct

from PIL import Image, ImageStat

from asset_pack import material


@lru_cache(maxsize=4)
def _textures(root):
    return {p.name.casefold(): p for p in (root / 'Textures').iterdir()
            if p.suffix.casefold() in ('.dds', '.tga')}


def _decode(path, max_size):
    """Decode the closest authored DDS mip at or above the requested resolution."""
    # Pillow exposes only the top level. These legacy 2D DXT1/5 and BC5 files
    # contain contiguous, individually block-aligned levels after a 128-byte header.
    if path.suffix.casefold() == '.dds':
        with path.open('rb') as stream:
            header = bytearray(stream.read(128))
            block = {b'DXT1': 8, b'DXT5': 16, b'ATI2': 16}.get(bytes(header[84:88]))
            if len(header) != 128 or header[:4] != b'DDS ' or not block:
                raise ValueError(f'Unsupported Bistro DDS file: {path}')
            h, w, _, _, count = struct.unpack_from('<5I', header, 12)
            if not (1 <= w <= 16384 and 1 <= h <= 16384 and count <= 15):
                raise ValueError(f'Invalid DDS dimensions: {path}')
            offset = 128
            size = ((w + 3) // 4) * ((h + 3) // 4) * block
            while count > 1 and max(w, h) // 2 >= max_size:
                offset += size
                w, h, count = max(w // 2, 1), max(h // 2, 1), count - 1
                size = ((w + 3) // 4) * ((h + 3) // 4) * block
            struct.pack_into('<5I', header, 12, h, w, size, 0, 1)
            stream.seek(offset)
            source = BytesIO(header + stream.read(size))
    else:
        source = path
    with Image.open(source) as image:
        image.load()
        return image.copy()


def _emission(image):
    # Constant for the eight bulb materials. Approximate textured shop signs
    # by their area-weighted linear color, since Vera stores uniform emission.
    def linear(c):
        c /= 255
        return c / 12.92 if c <= .04045 else ((c + .055) / 1.055) ** 2.4

    return tuple(sum(n * linear(c) for c, n in enumerate(channel.histogram()))
                 / (image.width * image.height) for channel in image.split()[:3])


def load_material(root, name, base_path='', normal_path='', spec_path='', max_size=1024,
                  *, emissive_path=None):
    """Return an OpenPBR record, (width, height, sRGB + linear opacity), and NX/NY/R/M.

    Normal XY is linear DirectX UNORM, with +Y along increasing top-down texture
    V. The shader reconstructs Z and uses a signed bitangent. The packed
    roughness and metalness channels replace their scalar defaults.
    """
    if not 1 <= max_size <= 16384:
        raise ValueError('Invalid texture size limit')
    files = _textures(Path(root))
    stem = name.casefold().removesuffix('.doublesided')

    def find(path, kind):
        if path:
            # Resolve only basenames inside this pack, including FBX Windows paths.
            key = str(path).replace('\\', '/').rsplit('/', 1)[-1].casefold()
            if key not in files:
                raise FileNotFoundError(f'Missing {kind} texture for {name}: {key}')
            return files[key]
        return files.get(f'{stem}_{kind}.dds') or files.get(f'{stem}_{kind}.tga')

    base = find(base_path, 'basecolor')
    if not base:
        raise FileNotFoundError(f'No base color texture for {name}')
    normal = find(normal_path, 'normal')
    spec = find(spec_path, 'specular')
    # An explicit empty path means no FBX link, even if a similarly named
    # texture exists for another variant of the scene.
    emit = find(emissive_path, 'emissive') if emissive_path != '' else None
    rgba = _decode(base, max_size).convert('RGBA')
    xy = _decode(normal, max_size) if normal else Image.new('RGB', (1, 1), (128, 128, 0))
    orm = _decode(spec, max_size) if spec else Image.new('RGB', (1, 1), (0, 188, 0))
    # Some materials use constant color but high-resolution normals. Preserve
    # the highest resolution across all maps of this material.
    size = tuple(min(max_size, max(d)) for d in zip(rgba.size, xy.size, orm.size))

    def fit(image):
        if image.size == size:
            return image
        return image.resize(size, Image.Resampling.BILINEAR)

    rgba = fit(rgba)
    roughness, metalness = orm.getchannel('G'), orm.getchannel('B')
    packed = Image.merge('RGBA', (fit(xy.getchannel('R')), fit(xy.getchannel('G')),
                                  fit(roughness), fit(metalness)))
    # 0 marks a material proven opaque to the BLAS builder. Masks also apply
    # to shadow and secondary visibility, with the same cutoff as raster.
    cutoff = 0 if rgba.getextrema()[3][0] == 255 else .5
    options = {}
    if emit:
        options.update(emission_luminance=1, emission_color=_emission(_decode(emit, max_size)))
    record = material((1, 1, 1), alpha_cutoff=cutoff,
                      specular_roughness=ImageStat.Stat(roughness).mean[0] / 255,
                      base_metalness=ImageStat.Stat(metalness).mean[0] / 255, **options)
    return record, (*size, rgba.tobytes()), packed.tobytes()
