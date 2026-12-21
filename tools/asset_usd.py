"""Translate OpenUSD composition, UsdShade and standalone MaterialX to Vera."""
import numpy as np
from asset_import import Appearance, decode_image, check, make_tile
from asset_pack import material
from asset_graph import openpbr, Node


def scalar_or_tuple(v):
    if isinstance(v,(str,bool,int,float)):
        return v
    check(v is not None, 'Missing input value')
    return list(v)


def materialx_surfaces(path, preview=False):
    import MaterialX as mx
    doc = mx.createDocument()
    mx.readFromXmlFile(doc,str(path))

    def resolve(inp, seen):
        name = inp.getNamePath()
        check(name not in seen and len(seen)<64, f'{path}: cycle at {name}')
        target = inp.getConnectedNode()
        if target is None:
            if inp.getInterfaceName():
                target_input = inp.getParent().getParent().getInput(inp.getInterfaceName())
                check(target_input is not None, f'{path}: missing interface for {name}')
                return resolve(target_input,seen|{name})
            value = scalar_or_tuple(inp.getValue())
            if inp.getType()=='filename':
                return inp.getResolvedValueString()
            return value
        cat = target.getCategory()
        args = {x.getName():resolve(x,seen|{name}) for x in target.getInputs()}
        if cat=='image':
            args['pixels'] = decode_image((path.parent/args.pop('file')).read_bytes())
            args['srgb'] = target.getColorSpace() not in ('lin_rec709','raw','linear')
        return Node(cat,args)

    for sh in doc.getNodes():
        if sh.getCategory()!='open_pbr_surface':
            continue
        if preview:
            color = sh.getInput('base_color')
            value = color.getValue() if color else None
            yield Appearance(material(color=list(value) if value is not None else (.8, .8, .8)))
            continue
        try:
            args = {i.getName():resolve(i,set()) for i in sh.getInputs()}
            yield openpbr(args)
        except (ValueError,TypeError,KeyError) as exc:
            raise ValueError(f'{path}: material {sh.getNamePath()}: {exc}') from exc


def usd_tiles(path, seconds, preview=False):
    from pxr import Usd, UsdGeom, UsdShade, Ar
    stage = Usd.Stage.Open(str(path))
    check(stage is not None, f'Failed to compose {path}')
    t = Usd.TimeCode(stage.GetStartTimeCode()+seconds*stage.GetTimeCodesPerSecond())
    xf = UsdGeom.XformCache(t)
    basis = np.eye(4)
    if UsdGeom.GetStageUpAxis(stage)=='Z':
        basis[1:3,1:3] = [[0,1],[-1,0]]
    basis[:3,:3] *= UsdGeom.GetStageMetersPerUnit(stage)
    mats = {}

    def shader_node(sh, ancestors):
        prim = sh.GetPrim()
        ident = str(prim.GetPath())
        check(ident not in ancestors and len(ancestors)<64,f'Cyclic USD shading graph at {ident}')
        kind = sh.GetIdAttr().Get(t) or ''
        if kind.startswith('ND_'):
            # Strip a MaterialX node definition's type suffix, e.g. ND_add_color3.
            kind = 'open_pbr_surface' if kind.startswith('ND_open_pbr_surface_') else kind[3:].split('_')[0]

        def resolve(inp,seen):
            check(len(seen)<64,'Excessive USD input chain')
            if inp.HasConnectedSource():
                node, port, typ = inp.GetConnectedSource()
                key = str(node.GetPrim().GetPath())+':'+port
                check(key not in seen,'Cyclic USD input graph')
                if typ==UsdShade.AttributeType.Input:
                    return resolve(node.GetInput(port),seen|{key})
                if node.GetPrim().IsA(UsdShade.NodeGraph):
                    return resolve(node.GetOutput(port),seen|{key})
                return shader_node(UsdShade.Shader(node.GetPrim()),ancestors|{ident})
            value = inp.Get(t)
            if hasattr(value,'resolvedPath'):
                key = value.resolvedPath or str(path.parent / value.path)
                asset = Ar.GetResolver().OpenAsset(Ar.ResolvedPath(key))
                check(asset is not None, f'Failed to open texture {key}')
                return decode_image(asset.GetBuffer())
            return scalar_or_tuple(value)

        if kind in ('UsdPrimvarReader_float2','texcoord'):
            return Node('texcoord',{})
        if kind in ('UsdUVTexture','image'):
            image = resolve(sh.GetInput('file'),set())
            cs = sh.GetInput('sourceColorSpace')
            return Node('image',{'pixels':image, 'srgb':not cs or cs.Get(t)!='raw'})
        args = {i.GetBaseName():resolve(i,set()) for i in sh.GetInputs()}
        return Node(kind,args)

    def appearance(binding):
        if not binding:
            return Appearance(material())
        name = str(binding.GetPrim().GetPath())
        if name in mats:
            return mats[name]
        try:
            sh = binding.ComputeSurfaceSource('mtlx')[0]
            if not sh:
                sh = binding.ComputeSurfaceSource()[0]
            check(sh,f'No surface shader in {name}')
            if preview:
                # Read authored constants without loading texture graphs.
                color = sh.GetInput('base_color') or sh.GetInput('diffuseColor')
                value = color.Get(t) if color else None
                mats[name] = Appearance(material(color=list(value) if value is not None else (.8, .8, .8)))
                return mats[name]
            node = shader_node(sh,set())
            if node.op=='UsdPreviewSurface':
                names = {'diffuseColor':'base_color','metallic':'base_metalness','roughness':'specular_roughness',
                         'clearcoat':'coat_weight','clearcoatRoughness':'coat_roughness','ior':'specular_ior',
                         'opacity':'geometry_opacity','emissiveColor':'emission_color'}
                args = {names[k]:v for k,v in node.inputs.items() if k in names}
                if 'emission_color' in args:
                    args['emission_luminance'] = 1
            else:
                check(node.op=='open_pbr_surface',f'Unsupported UsdShade material {node.op}')
                args = node.inputs
            mats[name] = openpbr(args)
        except (ValueError,TypeError,KeyError) as exc:
            raise ValueError(f'{path}: material {name}: {exc}') from exc
        return mats[name]

    for prim in Usd.PrimRange.Stage(stage,Usd.TraverseInstanceProxies()):
        if not prim.IsA(UsdGeom.Mesh):
            continue
        mesh = UsdGeom.Mesh(prim)
        if mesh.ComputeVisibility(t)=='invisible' or mesh.ComputePurpose() in ('proxy','guide'):
            continue
        pts = np.asarray(mesh.GetPointsAttr().Get(t))
        count = np.asarray(mesh.GetFaceVertexCountsAttr().Get(t),dtype=np.int64)
        ids = np.asarray(mesh.GetFaceVertexIndicesAttr().Get(t),dtype=np.int64)
        check(np.all(count>=3) and count.sum()==len(ids),f'Invalid polygon counts in {prim.GetPath()}')
        if not len(ids):
            continue
        check(ids.min()>=0 and ids.max()<len(pts), f'Invalid point index in {prim.GetPath()}')
        positions = pts[ids]
        world = basis @ np.asarray(xf.GetLocalToWorldTransform(prim)).T

        def corners(values, interpolation):
            if values is None or len(values)==0:
                return None
            a = np.asarray(values)
            if interpolation=='constant':
                return np.repeat(a,len(ids),axis=0)
            if interpolation=='uniform':
                return np.repeat(a,count,axis=0)
            if interpolation in ('vertex','varying'):
                return a[ids]
            check(interpolation=='faceVarying' and len(a)==len(ids),f'Unsupported interpolation {interpolation}')
            return a

        normals = corners(mesh.GetNormalsAttr().Get(t),mesh.GetNormalsInterpolation())
        st = UsdGeom.PrimvarsAPI(prim).FindPrimvarWithInheritance('st')
        uv = corners(st.ComputeFlattened(t),st.GetInterpolation()) if st else None
        if uv is not None:
            uv = uv.copy()
            uv[:,1] = 1-uv[:,1]
        api = UsdShade.MaterialBindingAPI(prim)
        groups = [api.ComputeBoundMaterial()[0]]
        assignments = np.zeros(len(count),dtype=np.int32)
        for subset in api.GetMaterialBindSubsets():
            groups.append(UsdShade.MaterialBindingAPI(subset.GetPrim()).ComputeBoundMaterial()[0])
            faces = np.asarray(subset.GetIndicesAttr().Get(t),dtype=np.int64)
            check(np.all((faces>=0)&(faces<len(count))),'Invalid subset face index')
            assignments[faces] = len(groups)-1
        holes = set(mesh.GetHoleIndicesAttr().Get(t) or [])
        reverse = mesh.GetOrientationAttr().Get(t)=='leftHanded'
        triangles = [[] for _ in groups]
        start = 0
        for face,n in enumerate(count):
            if face not in holes:
                for i in range(start+1,start+n-1):
                    triangles[assignments[face]].append((start,i+1,i) if reverse else (start,i,i+1))
            start += n
        for faces,bound in zip(triangles,groups):
            if not faces:
                continue
            used, local_indices = np.unique(np.asarray(faces).ravel(),return_inverse=True)
            yield make_tile(positions[used],local_indices,appearance(bound),world,
                            None if normals is None else normals[used],
                            None if uv is None else uv[used])


def surface_tiles(path, seconds, preview=False):
    if path.suffix.lower()=='.mtlx':
        # Standalone materials on numbered, 2 m reference panels.
        for i,mat in enumerate(materialx_surfaces(path, preview)):
            x = i*2.25
            points = [[x-1,1,0],[x+1,1,0],[x+1,3,0],[x-1,3,0]]
            yield make_tile(points,[0,1,2,0,2,3],mat,np.eye(4),uv=[[0,1],[1,1],[1,0],[0,0]])
    else:
        yield from usd_tiles(path,seconds,preview)
