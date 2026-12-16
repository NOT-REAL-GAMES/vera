#!/usr/bin/env python3
"""Replay a leaf close-up and an open street. Each path sees the same pose, seed sequence and ray rates."""
import argparse
import csv
from pathlib import Path
import statistics
import subprocess

poses = {
    "leaves": (24, (4.9, 3.6, -117.8), (5.21, 3.55, -119.42)),
    "street": (12, (0, 2, -21), (0, 2, -8)),
}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--bench', type=Path, default=Path('build/vera-bench'))
    parser.add_argument('--scene', type=Path, default=Path('build/route.vera'))
    parser.add_argument('--out', type=Path, default=Path('results/foliage'))
    parser.add_argument('--frames', type=int, default=360)
    parser.add_argument('--warmup', type=int, default=120)
    parser.add_argument('--rounds', type=int, default=2)
    parser.add_argument('--images', action='store_true')
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    with (args.out/'summary.csv').open('w',newline='') as target:
        writer=csv.writer(target)
        metrics=['gpu_ms','visibility_ms','lighting_ms','glass_ms','reconstruction_ms','interval_ms']
        writer.writerow(['view','effect_mask','path','run',*metrics,'gpu_p99','frames'])
        for run in range(1,args.rounds+1):
            paths=['forward','prepass','deferred']
            if run%2==0:
                paths.reverse()
            for name,(seconds,eye,look) in poses.items():
                for mask in [15,0]:
                    for path in paths:
                        stem=f'{name}-{mask}-{path}-{run}'
                        raw=args.out/(stem+'.csv')
                        cmd=[args.bench,'--scene',args.scene,'--width',1280,'--height',720,
                             '--eye',*eye,'--target',*look,'--time',seconds,'--rt',mask,'--fixed','--'+path,
                             '--frames',args.frames,'--warmup',args.warmup,'--csv',raw]
                        if args.images and run==1:
                            cmd+=['--image',args.out/(stem+'.ppm')]
                        proc=subprocess.run(list(map(str,cmd)),check=True,stdout=subprocess.PIPE,text=True)
                        (args.out/(stem+'.txt')).write_text(' '.join(map(str,cmd))+'\n'+proc.stdout)
                        with raw.open() as source:
                            rows=list(csv.DictReader(source))
                        if len(rows)!=args.frames or len({r['revision'] for r in rows})!=1 or any(
                            int(r['missing']) or int(r['upload_failures']) or
                            (mask and any(float(r[k])!=1 for k in ('shadow','reflection','ao','gi'))) for r in rows):
                            raise RuntimeError(f'{stem}: unmatched detail or quality, increase warmup')
                        med=[round(statistics.median(float(r[k]) for r in rows),5) for k in metrics]
                        p99=sorted(float(r['gpu_ms']) for r in rows)[(99*len(rows)-1)//100]
                        writer.writerow([name,mask,path,run,*med,p99,len(rows)])
                        target.flush()
                        print(f'{stem}  median GPU {med[0]:.3f} ms, visibility {med[1]:.3f} ms, shading {med[2]:.3f} ms',flush=True)

if __name__=='__main__':
    main()
