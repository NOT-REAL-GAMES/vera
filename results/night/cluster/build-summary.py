"""Summarize alternating standalone --timings runs. Raw samples live beside this file."""
import csv
import math
import statistics
from collections import defaultdict
from pathlib import Path

data = defaultdict(list)
stage = defaultdict(list)
reference = 'KHR'
names = ('128-float', '128-grid14', '256-float', '256-grid14')
root = Path(__file__).resolve().parent
runs = sorted(root.glob('build[0-9].csv'))
if len(runs) != 6:
    raise ValueError('expected six alternating runs')
for i, file in enumerate(runs):
    with file.open() as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 84:
        raise ValueError(f'{file} incomplete')
    ordered = names[::-1] if i % 2 else names
    if [r['max_triangles']+'-'+r['input'] for r in rows] != [n for n in ordered for _ in range(21)]:
        raise ValueError(f'{file} unexpected ordering')
    if len(set(r['cpu_preprocess_ms'] for r in rows)) != 1:
        raise ValueError('different preprocessing times in one run')
    data['shared', 'cpu_preprocess_ms'].append(float(rows[0]['cpu_preprocess_ms']))
    for name in names:
        group = [r for r in rows if r['max_triangles']+'-'+r['input']==name]
        if [int(r['sample']) for r in group] != list(range(21)):
            raise ValueError(f'{file}:{name} invalid sample indices')
        med = {}
        for k in rows[0]:
            if not k.endswith('_ms'):
                continue
            values = [float(r[k]) for r in group]
            if not all(math.isfinite(v) and v>=0 for v in values):
                raise ValueError(f'{file}:{name} invalid times')
            if k.startswith('cpu_') and len(set(values)) != 1:
                raise ValueError(f'{file}:{name} CPU rows must repeat')
            med[k] = statistics.median(values)
            if k.startswith('cpu_') and k != 'cpu_preprocess_ms':
                data[name,k].append(values[0])
            elif k.startswith('gpu_'):
                if k in ('gpu_plain_ms','gpu_compactable_ms','gpu_compact_copy_ms'):
                    # One KHR reference per cap. The two layouts share it.
                    if name.endswith('float'):
                        data[reference,k].extend(values)
                else:
                    data[name,k].extend(values)
        data[name,'cpu_total_ms'].append(sum(v for k,v in med.items() if k.startswith('cpu_')))
        if name.endswith('float'):
            stage[reference,'plain_ms'].append(med['gpu_plain_ms'])
            stage[reference,'compacted_ms'].append(med['gpu_compactable_ms']+med['gpu_compact_copy_ms'])
        implicit = med['gpu_clas_implicit_ms'] + med['gpu_bottom_implicit_ms']
        explicit = med['gpu_clas_explicit_ms'] + med['gpu_bottom_explicit_ms']
        stage[name,'implicit_ms'].append(med['gpu_decode_ms'] + implicit)
        stage[name,'explicit_ms'].append(med['gpu_decode_ms'] + explicit)
        stage[name,'single_implicit_leaf_explicit_parent_ms'].append(
            med['gpu_clas_implicit_ms'] + med['gpu_bottom_explicit_ms'])
        stage[name,'both_ms'].append(med['gpu_decode_ms'] + implicit + explicit)
        for k in ('cluster_bytes','id_map_bytes','blas_compact_bytes'):
            if len(set(r[k] for r in group)) != 1 or int(group[0][k]) <= 0:
                raise ValueError(f'{file}:{name} invalid size')
        data[name,'resident_MiB'].append((int(group[0]['cluster_bytes']) + int(group[0]['id_map_bytes'])) / 2**20)
        if name.endswith('float'):
            data[reference,'resident_MiB'].append(int(group[0]['blas_compact_bytes']) / 2**20)

with (root/'build-summary.csv').open('w',newline='') as f:
    writer=csv.writer(f)
    writer.writerow(['kind','configuration','metric','n','median','p95','min','max'])
    for label, source in [('observed',data), ('stage_estimate',stage)]:
        for (name,k),vals in sorted(source.items()):
            s=sorted(vals)
            p95=s[math.ceil(.95*len(s))-1] if len(s)>=20 else ''
            writer.writerow([label,name,k,len(vals),round(statistics.median(vals),6),p95,round(s[0],6),round(s[-1],6)])
