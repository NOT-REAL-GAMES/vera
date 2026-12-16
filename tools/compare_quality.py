#!/usr/bin/env python3
"""Fixed-rate rendering comparisons. The static camera uses the tiny deterministic route pack."""
import argparse
import csv
import math
from pathlib import Path
import statistics
import subprocess

def capture(args, name, width, height, mode, scale, jitter, mask):
    image = args.out / f'{name}.ppm'
    data = args.out / f'{name}.csv'
    cmd = [args.bench, '--gpu',args.gpu,'--scene',args.scene,'--time',12,'--eye',0,2,-21,
           '--target',0,2,-8,'--width',width,'--height',height,'--warmup',args.warmup,
           '--frames',args.frames,'--rt',mask,'--fixed','--scale',scale,'--temporal',mode,
           '--image',image,'--csv',data]
    if jitter:
        cmd.append('--jitter')
    result = subprocess.run(list(map(str,cmd)),check=True,text=True,stdout=subprocess.PIPE)
    (args.out/f'{name}.txt').write_text(' '.join(map(str,cmd))+'\n'+result.stdout)
    with data.open() as file:
        samples=list(csv.DictReader(file))
    if len(samples)!=args.frames or len({r['revision'] for r in samples})!=1 or any(
            int(r['missing']) or int(r['upload_failures']) for r in samples):
        raise RuntimeError(f'{name}: residency changed, increase --warmup')
    stats = [statistics.median(float(r[k]) for r in samples) for k in
             ['interval_ms','gpu_ms','reconstruction_ms']]
    return image,stats

def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bench',type=Path,default=Path('build/vera-bench'))
    parser.add_argument('--scene',type=Path,default=Path('build/route.vera'))
    parser.add_argument('--out',type=Path,default=Path('results/comparison'))
    parser.add_argument('--gpu',type=int,default=0)
    parser.add_argument('--warmup',type=int,default=90)
    parser.add_argument('--frames',type=int,default=180)
    parser.add_argument('--native-only',action='store_true')
    parser.add_argument('--raster-only',action='store_true')
    args=parser.parse_args()
    args.out.mkdir(parents=True,exist_ok=True)
    with (args.out/'summary.csv').open('w',newline='') as file:
        w=csv.writer(file)
        w.writerow(['view','mask','resolution','scale','preset','jitter','interval50_ms','gpu50_ms','filter50_ms',
                    'gpu_saved_ms','dispatch_target_ms','dispatch_result','rgb8_mse','rgb8_psnr_db'])
        for mask in ([0] if args.raster_only else [0,15]):
            for width,height in [(1920,1080),(2560,1440),(3440,1440),(3840,2160)]:
                res=f'{width}x{height}'
                path,stats=capture(args,f'street-{mask}-{res}',width,height,0,100,False,mask)
                print('native',mask,res,stats,flush=True)
                w.writerow(['street',mask,res,100,0,0,*stats,0,'','','',''])
                if width==3440:
                    baseline=stats[1]
                    reference=path
                else:
                    path.unlink()
            if args.native_only or mask:
                continue
            import numpy as np
            def load(path):
                with path.open('rb') as image:
                    assert image.readline()==b'P6\n' and image.readline()==b'3440 1440\n' and image.readline()==b'255\n'
                    return np.fromfile(image,dtype='u1').astype('float32')
            native=load(reference)
            for scale in [75,50,25]:
                for mode,target in [(1,.5),(2,1.),(3,2.)]:
                    for jitter in [0,1]:
                        name=f'street-{scale}-t{mode}-j{jitter}'
                        image,stats=capture(args,name,3440,1440,mode,scale,jitter,0)
                        mse=float(np.mean((native-load(image))**2))
                        psnr=10*math.log10(65025/mse) if mse else math.inf
                        w.writerow(['street',0,'3440x1440',scale,mode,jitter,*stats,baseline-stats[1],
                                    target,'PASS' if stats[2]<=target else 'FAIL',mse,psnr])
                        print(name,stats,round(psnr,2),'dB',flush=True)
                        file.flush()
                        if mode!=2 or scale!=50:
                            image.unlink()

if __name__=='__main__':
    main()
