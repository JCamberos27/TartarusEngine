# Eye-level review shots of every wall switch in the Forest house: for each plate, a view from where you'd stand
# coming into the room (up to 2 m out from the wall, eye height 1.6 m) and a close one from arm's length, each with
# every circuit as it starts (all on) and with every circuit off (the rockers' glow is what you find them by in the
# dark). One engine run per lighting, then contact sheets.
#
#   python tools/scenes/house_switch_shots.py <out dir> [--size 480]
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import house_shots as hs
import scene_kit as k

EYE = 1.6
FAR, NEAR = 2.0, 0.6


def main():
    a = sys.argv[1:]
    if not a:
        sys.exit('usage: house_switch_shots.py <out dir> [--size N]')
    out = os.path.abspath(a[0])
    size = int(a[a.index('--size') + 1]) if '--size' in a else 480
    with open(os.path.join(hs.REPO, 'project', 'scenes', 'Forest.json'), encoding='utf-8') as f:
        d = json.load(f)
    every = [e for x in ('empties', 'models', 'boxes') for e in d.get(x, [])]
    by_id = {e['id']: e for e in every}

    def path(e):
        names = []
        while e:
            names.append(e['name'])
            e = by_id.get(e.get('parentId'))
        return '/'.join(reversed(names))

    def world(e):
        chain = []
        while e:
            chain.append(e)
            e = by_id.get(e.get('parentId'))
        p, q, s = [0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 1.0], [1.0, 1.0, 1.0]
        for c in reversed(chain):
            lp, ls = c.get('position', [0, 0, 0]), c.get('scale', [1, 1, 1])
            v = k.qrot(q, [lp[i] * s[i] for i in range(3)])
            p = [p[i] + v[i] for i in range(3)]
            q = k.qmul(q, c.get('rotation', [0, 0, 0, 1]))
            s = [s[i] * ls[i] for i in range(3)]
        return p, q, s

    walls = []
    for e in every:
        c = e.get('collider')
        if not c or c.get('shape', 0) != 0 or '/House_01/' not in path(e):
            continue
        p, q, s = world(e)
        ce, he = c.get('center', [0, 0, 0]), c['halfExtents']
        pts = [[p[i] + v[i] for i in range(3)] for v in
               (k.qrot(q, [(ce[0] + sx * he[0]) * s[0], (ce[1] + sy * he[1]) * s[1], (ce[2] + sz * he[2]) * s[2]])
                for sx in (-1, 1) for sy in (-1, 1) for sz in (-1, 1))]
        walls.append(tuple(f(pt[i] for pt in pts) for i in range(3) for f in (min, max)))

    def solid(x, y, z):
        return any(b[0] <= x <= b[1] and b[2] <= y <= b[3] and b[4] <= z <= b[5] for b in walls)

    plates = [e for e in every if os.path.basename(e.get('path', '')).startswith('Light_Switch_Plate')
              and '/House Lights/' in path(e)]
    cams = []
    for e in plates:
        p, q, _ = world(e)
        n = k.qrot(q, [1.0, 0.0, 0.0])
        ln = math.hypot(n[0], n[2])
        n = [n[0] / ln, 0.0, n[2] / ln]
        floor = p[1] - 1.22
        free = FAR
        for i in range(5, int(FAR * 100) + 30):     # stop short of the wall across the room
            t = i * 0.01
            if solid(p[0] + n[0] * t, floor + EYE, p[2] + n[2] * t):
                free = min(FAR, t - 0.3)
                break
        tag = hs.safe(e['name'].replace('Light Switch ', ''))
        for kind, dist, eye in (('far', free, EYE), ('near', NEAR, EYE - 0.05)):
            cam = [p[0] + n[0] * dist, floor + eye, p[2] + n[2] * dist]
            cams.append((f'{tag}_{kind}', cam, *k.look(cam, p)))
    print(f'{len(plates)} plates, {len(cams)} shots -> {out}')
    names = [c[0] for c in cams]
    made = []
    for lit, sub in ((None, 'on'), (False, 'off')):
        d_ = os.path.join(out, sub)
        hs.run_engine(cams, d_, None, 'Forest.json', only=None if lit is None else ';', check=False)
        made += hs.sheets_to(d_, os.path.join(out, f'sheets_{sub}'), names, 'Forest', size)
    for m in made:
        print(m)


if __name__ == '__main__':
    main()
