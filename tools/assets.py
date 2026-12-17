#!/usr/bin/env python3
"""Create a Vera scene pack from a deterministic route or an external scene."""
import argparse
from pathlib import Path
from asset_pack import pack,route_tiles,profile_tiles,PROFILE_GIB


def main():
    cli=argparse.ArgumentParser(description=__doc__)
    sub=cli.add_subparsers(dest='command',required=True)
    route=sub.add_parser('route',help='generate all five test environments')
    route.add_argument('output',type=Path)
    route.add_argument('--scale',type=int,default=1,choices=range(1,129),metavar='N')
    route.add_argument('--profile',choices=PROFILE_GIB,
                       help='write 2, 64 or 256 GiB of raw textures plus geometry and metadata')
    route.add_argument('--estimate',action='store_true',help='describe the profile without writing data')
    route.add_argument('--workers',type=int,choices=range(1,13),default=1,metavar='N',
                       help='profile generation threads, 1 to 12')
    route.add_argument('--seed',type=int,default=273)
    route.add_argument('--texture-size',type=int,default=64,choices=(16,32,64,128,256,512,1024,2048,4096))
    convert=sub.add_parser('convert',help='convert a glTF, GLB, USD or MaterialX file')
    convert.add_argument('input',type=Path)
    convert.add_argument('output',type=Path)
    convert.add_argument("--seconds",type=float,default=0,help="pose time for animation")
    convert.add_argument("--bake-pose",action="store_true",help="bake skinned and morphing meshes at --seconds into static tiles")
    for p in (route,convert):
        p.add_argument('--raw',action='store_true',help='omit zlib compression')
    args=cli.parse_args()
    if args.command=='route':
        if args.profile:
            if args.scale!=1 or args.texture_size!=64:
                cli.error('--profile fixes the district count and texture sizes')
            tiles=profile_tiles(args.profile,args.seed)
            gib=PROFILE_GIB[args.profile]
            print(f'{args.profile}: {gib} GiB texture payload, {len(tiles)} tiles, {gib//2} districts')
            if args.estimate:
                return
            import shutil
            args.output.parent.mkdir(parents=True,exist_ok=True)
            if shutil.disk_usage(args.output.parent).free < (gib<<30) + (len(tiles)<<20):
                cli.error('Insufficient free space for the selected profile')
            args.raw=True
        else:
            if args.workers!=1:
                cli.error('--workers requires --profile')
            if args.estimate:
                cli.error('--estimate requires --profile')
            tiles=route_tiles(args.scale,args.seed,args.texture_size)
    else:
        if args.output.resolve()==args.input.resolve():
            cli.error('Input and output paths must differ')
        try:
            from asset_import import import_scene
            tiles,actors=import_scene(args.input,args.seconds,args.bake_pose)
        except ImportError as exc:
            cli.error(f'{exc}. Install tools/asset-requirements.txt in a Python virtual environment')
        except (ValueError,KeyError,IndexError,OSError) as exc:
            cli.error(f'{args.input}: {exc}')
    pack(args.output,tiles,args.raw,profile=bool(getattr(args,"profile",None)),workers=getattr(args,'workers',1),
         actors=actors if args.command=='convert' else None)
    extra=f', {len(actors)} actors' if args.command=='convert' and actors else ''
    print(f'{args.output}: {len(tiles)} coarse tiles, {len(tiles)*2} detail pages{extra}, {args.output.stat().st_size:,} bytes')


if __name__=='__main__':
    main()
