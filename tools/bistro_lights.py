"""Generate a static night lighting rig for Vera's Bistro exterior.

Run after bistro_geometry.py, using only NumPy:
    python3 tools/bistro_lights.py build/bistro/exterior.npz build/bistro/night.lights

Source geometry is Amazon Lumberyard Bistro v5.2 (2017), ORCA, CC BY 4.0.
https://developer.nvidia.com/orca/amazon-lumberyard-bistro
https://creativecommons.org/licenses/by/4.0/
Fixture anchors come from the converted mesh in metres. Positions, powers,
colours and radii are an artistic night setup for Vera. Each line describes
one shadow-casting point light with x y z radius and linear RGB intensity.
"""

import argparse
from collections import defaultdict
import math
from pathlib import Path

import numpy as np


class Geometry:
    def __init__(self, source):
        with np.load(source, allow_pickle=False) as data:
            self.names = list(data['names'])
            self.tri = data['tri']
            self.mat = data['mat']
            self.pos = data['pos']
            self.norm = data['norm']

    def parts(self, name):
        """Join triangles at UV seams and return connected component bounds."""
        indices = self.tri[self.mat == self.names.index(name)]
        points, ids = np.unique(self.pos[indices.ravel()].round(4), axis=0,
                                return_inverse=True)
        ids = ids.reshape(-1, 3)
        parent = np.arange(len(points))
        while True:
            roots = parent[ids]
            lowest = roots.min(axis=1, keepdims=True)
            if (lowest == roots).all():
                break
            np.minimum.at(parent, roots, lowest)
            parent = parent[parent]
        for root in np.unique(parent):
            vertices = points[parent == root]
            low, high = vertices.min(axis=0), vertices.max(axis=0)
            normal = self.norm[indices[parent[ids[:, 0]] == root].ravel()].mean(axis=0)
            yield (low + high) * .5, high - low, normal


def lighting(geometry):
    rig = defaultdict(list)
    rng = np.random.default_rng(1179)
    gold = (1., .52, .22)
    honey = (1., .39, .12)
    ivory = (1., .73, .48)
    blue = (.29, .59, 1.)

    def add(group, pos, radius, power, color):
        rig[group].append((*pos, radius, *(power * np.asarray(color))))

    # Vera treats the glass shells as opaque. Put sources just below the
    # luminous mesh. Split lamp-post power across two sides of the pole.
    colors = {
        'Orange': honey, 'Blue': (.18, .46, 1.), 'White': ivory,
        'Pink': (1., .25, .42), 'Red': (1., .13, .04), 'Green': (.19, 1., .46)
    }
    for hue, rgb in colors.items():
        for p, extent, _ in geometry.parts(f'Paris_StringLights_01_{hue}_Color_Emissive'):
            add('Festoon bulbs', p - [0, extent[1] * .5 + .05, 0], 7.5, 2.35, rgb)
    for p, extent, _ in geometry.parts('Emissive_StreetLight'):
        if extent[1] > .5:
            if extent[0] < .48:  # Ignore the duplicate inner wall of the diffuser.
                continue
            axis = rng.uniform(0., math.pi)
            for d in [-.39, .39]:
                delta = [d * math.cos(axis), -.34, d * math.sin(axis)]
                add('Street lanterns', p + delta, 14., 16., gold)
        elif extent[1] > .2:
            add('Terrace pendants', p - [0, .34, 0], 8., 8., honey)
        else:
            add('Display cases', p - [0, .14, 0], 6., 5., ivory)
    for p, _, n in geometry.parts('Spotlight_Glass_Emissive'):
        uplight = n[1] > 0
        add('Facade fixtures', p + .22 * n, 9. if uplight else 7.,
            8. if uplight else 4.5, ivory if uplight else gold)
    for sign, color in [('Pharmacy', (.07, 1., .52)), ('Book_Store', (.35, .65, 1.))]:
        for p, _, n in geometry.parts(f'Shopsign_{sign}_Emissive'):
            add('Shop signs', p + .32 * n, 5., 2.6, color)

    # Table lights sit above the eleven small brass dishes on the terraces.
    for p, _, _ in geometry.parts('Ashtray'):
        add('Table candles', p + [0, .23, 0], 2.8, .65, (1., .32, .07))
    # One lamp under each fabric scallop, avoiding the large canopy panels.
    for p, extent, _ in geometry.parts('Awnings_Fabric'):
        if max(extent) < 1.6:
            add('Cafe valance', p - [0, .39, 0], 4.7, .95, honey)
    for p, extent, _ in geometry.parts('MASTER_Awning_Fabric_Red'):
        if max(extent) < 1.1 and .19 < extent[1] < .21:
            add('Bakery valance', p - [0, .38, 0], 5., 1.25, gold)
    for p, extent, _ in geometry.parts('Awnings_Hotel_Fabric'):
        if .35 < extent[1] < .4:
            add('Hotel awnings', p - [0, .54, 0], 5.5, 3.2, honey)

    # Simulate warm room spill in front of a subset of modeled panes.
    # Keep dark windows and some cooler rooms to break up facade repetition.
    windows = []
    for name in ['MASTER_Glass_Exterior', 'MASTER_Glass_Dirty_MASKED',
                 'MASTER_Frosted_Glass', 'MASTER_Curtains']:
        for p, extent, n in geometry.parts(name):
            if extent[1] < .8 or abs(n[1]) > .3 or np.linalg.norm(n) < .8:
                continue
            if name == 'MASTER_Glass_Exterior' and n[0] > 0:
                continue
            if any(np.linalg.norm(prior - p) < 1.05 for prior in windows):
                continue
            windows.append(p)
            if name == 'MASTER_Curtains' and rng.random() > (.65 if p[1] < 13 else .30):
                continue
            color = (honey, gold, ivory, blue)[rng.choice(4, p=[.36, .35, .19, .10])]
            add('Window spill', p + .91 * n, 4.8, rng.uniform(1.2, 3.6), color)

    # Low garden fixtures and a string of small lights wrapped around the
    # existing courtyard linden. Use the root flare to find its actual axis.
    for p, extent, _ in geometry.parts('Foliage_Trunk'):
        if extent[1] > 4.:
            add('Planters', p + [.6, -1.55, -.35], 5., 2.2, ivory)
    tree = geometry.tri[geometry.mat == geometry.names.index('Foliage_Linde_Tree_Large_Trunk')]
    base = geometry.pos[tree.ravel()]
    low = base[base[:, 1] < base[:, 1].min() + .6]
    center = (low.min(axis=0) + low.max(axis=0)) * .5
    for i in range(5):
        a = math.tau * i / 5
        delta = [3.6 * math.cos(a), .53, 3.6 * math.sin(a)]
        add('Linden uplights', center + delta, 12., 16., gold if i % 2 else blue)
    for i in range(36):
        a = math.tau * i / 12
        delta = [2.3 * math.cos(a), 1.6 + i * .22, 2.3 * math.sin(a)]
        add('Linden string', center + delta, 4.5, 1.1, honey if i % 4 else ivory)
    return rig


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('geometry', type=Path)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    rig = lighting(Geometry(args.geometry))
    lights = np.vstack(list(rig.values()))
    if lights.shape[1] != 7 or not np.isfinite(lights).all() or (lights[:, 3:] <= 0).any():
        raise ValueError('Expected finite positions, positive radius and RGB power')
    if len(np.unique(lights[:, :3].round(4), axis=0)) != len(lights):
        raise ValueError('Coincident lights')
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open('w', encoding='utf8') as f:
        print('# Amazon Lumberyard Bistro (2017), ORCA, CC BY 4.0. Vera night rig.', file=f)
        print('# https://developer.nvidia.com/orca/amazon-lumberyard-bistro', file=f)
        print('# https://creativecommons.org/licenses/by/4.0/', file=f)
        print('# x y z radius red green blue', file=f)
        for group, items in rig.items():
            print(f'{group}: {len(items)}')
            print(f'# {group} ({len(items)})', file=f)
            np.savetxt(f, items, fmt='%.5f')
    print(f'Wrote {len(lights)} lights to {args.output}')


if __name__ == '__main__':
    main()
