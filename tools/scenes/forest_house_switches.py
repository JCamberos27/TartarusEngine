# Rewires the Forest house's wall switches in place, as an electrician would lay them out in a real home. Forest.json
# carries hand edits, so this edits it in place (like forest_house_empty.py) instead of rebuilding.
#
# The rules:
#   - A room's switch is just inside it, on the latch side of its door (the side that opens), a hand's width past the
#     trim (beyond a sidelight if the door has one), never behind the door's swing; an archway's is on the wall beside it on the side you come from.
#   - Every switch's centre is 1.22 m (48 in) above its floor.
#   - Stairs have a switch at the bottom step and the top step; a room or hall with two ways in has one at each; they
#     work the circuit together (3-way: the engine moves only the rocker you flip).
#   - Two circuits switched in one place share a 2-gang plate (Light_Switch_Plate_Double.fbx, the pack's
#     Switch_Double_Flat), each gang its own Light Switch with its own rocker.
#   - Big rooms get their decorative lights on their own circuit: the kitchen's dining chandelier and island pendants
#     (Dining), the living room's chandeliers (Living chandeliers), each bathroom's vanity light; the stair hall's two
#     fittings leave the living room's circuit for the hall's.
#   - The light left from the den's floor lamp (removed with the furniture) goes.
#
# Every old wall switch is replaced; the lights keep their ids (the IES pass matches them by id) and only their
# Light Circuit changes. GI Volumes that listed a split circuit list its new circuits too. Forest.gi needs a re-bake.
#
#   python tools/scenes/forest_house_switches.py [<repo>] [--dry-run]
import copy
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets'))

import scene_kit as k

FLOOR = {'ground': 0.19, 'upstairs': 3.10}    # world y of the two floors' top
H = 1.22                                       # a switch's centre above its floor (48 in)
GANG = 0.0224                                  # a 2-gang plate's rockers: this far either side of its middle
MODELS = 'assets/Props/Electrical/Models/'
DOUBLE = MODELS + 'Light_Switch_Plate_Double.fbx'

# (name, storey, a point near the wall (world x, z), the way into the room (unit x, z), circuits left to right as you
# face the plate). The point is slid onto the wall's face along the normal.
SWITCHES = [
    ('Front door', 'ground', (0.29, 24.1), (0, 1), ['Hall', 'Porch']),
    ('Stair foot', 'ground', (1.62, 31.5), (0, -1), ['Stairs', 'Hall']),          # just before the first riser
    ('Kitchen', 'ground', (-6.58, 28.7), (0, -1), ['Kitchen', 'Dining']),
    ('Living room', 'ground', (7.95, 27.48), (1, 0), ['Living room', 'Living chandeliers']),
    ('Garden door', 'ground', (14.3, 24.79), (-1, 0), ['Living room', 'Living chandeliers']),  # past the sidelight
    ('Downstairs bathroom', 'ground', (7.0, 26.8), (0, -1), ['Downstairs bathroom', 'Downstairs vanity']),
    ('Storeroom', 'ground', (-2.05, 29.64), (-1, 0), ['Storeroom']),
    ('Stair top', 'upstairs', (7.05, 31.5), (0, -1), ['Stairs', 'Den']),
    ('Landing', 'upstairs', (-6.6, 28.69), (1, 0), ['Den']),
    ('Master bedroom', 'upstairs', (-6.9, 28.69), (-1, 0), ['Master bedroom']),
    ('Bathroom (landing door)', 'upstairs', (-3.67, 27.75), (0, -1), ['Upstairs bathroom', 'Upstairs vanity']),
    ('Bathroom (bedroom door)', 'upstairs', (-6.6, 27.13), (1, 0), ['Upstairs bathroom', 'Upstairs vanity']),
    ('Upper hall', 'upstairs', (3.755, 27.75), (0, -1), ['Upper hall']),
    ("Child's bedroom", 'upstairs', (9.4, 27.765), (1, 0), ["Child's bedroom"]),
    ('Walk-in closet', 'upstairs', (10.99, 29.2), (0, -1), ['Closet']),
    ('Box room', 'upstairs', (-11.3, 28.075), (-1, 0), ['Box room']),
]
# Lights changing circuit: (name prefix, old circuit, new circuit); their fittings (models on the old circuit within
# FIT_R of the light) go with them.
RECIRCUIT = [
    ('Lamp_chandelier Kitchen', 'Kitchen', 'Dining'),
    ('Pendants Kitchen', 'Kitchen', 'Dining'),
    ('Lamp_chandelier Living room', 'Living room', 'Living chandeliers'),
    ('Ceiling Living room', 'Living room', 'Hall'),          # only the stair hall's disc: see STAIR_HALL_X
    ('Ceiling Under stairs', 'Living room', 'Hall'),
    ('Lamp_wall_toilet Downstairs bathroom', 'Downstairs bathroom', 'Downstairs vanity'),
    ('Lamp_wall_toilet Upstairs bathroom', 'Upstairs bathroom', 'Upstairs vanity'),
]
STAIR_HALL_X = 7.69         # world x of the living room's wide opening: a 'Ceiling Living room' light west of it is the stair hall's
FIT_R = 0.7
GONE_LIGHTS = {'Lamp_stand Den'}    # its lamp went with the furniture
SPLITS = {'Kitchen': ['Dining'], 'Living room': ['Living chandeliers', 'Hall'],
          'Downstairs bathroom': ['Downstairs vanity'], 'Upstairs bathroom': ['Upstairs vanity']}


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(__file__), '..', '..'))
    scene_path = os.path.join(repo, 'project', 'scenes', 'Forest.json')
    with open(scene_path, encoding='utf-8') as f:
        d = json.load(f)
    lists = [x for x in ('empties', 'models', 'boxes') if x in d]
    every = [e for x in lists for e in d[x]]
    by_id = {e['id']: e for e in every}
    kids = {}
    for e in every:
        kids.setdefault(e.get('parentId'), []).append(e)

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

    lights_g = [e for e in d['empties'] if path(e) == 'Forest/Abandoned House/Pack Layout/House Lights']
    assert len(lights_g) == 1
    lights_g = lights_g[0]
    gp, gq, _ = world(lights_g)
    gqi = k.qinv(gq)

    def to_local(p, q):
        v = k.qrot(gqi, [p[i] - gp[i] for i in range(3)])
        return [round(x, 4) for x in v], [round(x, 6) for x in k.qmul(gqi, q)]

    # The house's walls, as world boxes, for sliding a switch onto a wall's face.
    walls = []
    for e in every:
        c = e.get('collider')
        pa = path(e)
        if not c or c.get('shape', 0) != 0 or '/House_01/' not in pa or 'Openable' in e:
            continue
        p, q, s = world(e)
        ce, he = c.get('center', [0, 0, 0]), c['halfExtents']
        pts = []
        for sx in (-1, 1):
            for sy in (-1, 1):
                for sz in (-1, 1):
                    v = k.qrot(q, [(ce[0] + sx * he[0]) * s[0], (ce[1] + sy * he[1]) * s[1], (ce[2] + sz * he[2]) * s[2]])
                    pts.append([p[i] + v[i] for i in range(3)])
        walls.append(tuple(f(pt[i] for pt in pts) for i in range(3) for f in (min, max)))

    def solid(x, y, z):
        return any(b[0] <= x <= b[1] and b[2] <= y <= b[3] and b[4] <= z <= b[5] for b in walls)

    def on_wall(x, z, n, y):
        """The wall's face behind (x, z), seen from the room (n into it): marching back from 0.4 m out."""
        sx, sz = x + n[0] * 0.4, z + n[1] * 0.4
        assert not solid(sx, y, sz), (x, z, n, 'starts in a wall')
        for i in range(1, 200):
            px, pz = sx - n[0] * i * 0.005, sz - n[1] * i * 0.005
            if solid(px, y, pz):
                # back out to the face, to the millimetre
                for j in range(1, 6):
                    qx, qz = px + n[0] * j * 0.001, pz + n[1] * j * 0.001
                    if not solid(qx, y, qz):
                        return qx, qz
                return px + n[0] * 0.005, pz + n[1] * 0.005
        raise AssertionError((x, z, n, 'no wall within 1 m'))

    # The old switches out, keeping one plate and one rocker as templates.
    old = [e for e in kids.get(lights_g['id'], []) if (e.get('Light Switch') or {}).get('Rocker')]
    assert old, 'no wall switches found'
    plate_t = copy.deepcopy(old[0])
    rocker_t = copy.deepcopy(next(c for c in kids[old[0]['id']] if c['name'] == 'Rocker'))
    gone = set()
    for e in old:
        gone.add(e['id'])
        gone.update(c['id'] for c in kids.get(e['id'], []))
    for e in kids.get(lights_g['id'], []):
        if 'Light' in e and e['name'] in GONE_LIGHTS:
            gone.add(e['id'])

    # The lights and their fittings onto their new circuits.
    moved = []
    fittings = [e for e in every if 'Light Circuit' in e and 'Light' not in e and e['id'] not in gone
                and '/House Lights/Light Switch' not in path(e)]
    for e in kids.get(lights_g['id'], []):
        if 'Light' not in e or e['id'] in gone:
            continue
        lc = e.get('Light Circuit') or {}
        for prefix, was, now in RECIRCUIT:
            if not e['name'].startswith(prefix) or lc.get('Circuit') != was:
                continue
            p = world(e)[0]
            if prefix == 'Ceiling Living room' and p[0] > STAIR_HALL_X:
                continue
            lc['Circuit'] = now
            moved.append((e['id'], e['name'], now))
            for m in fittings:
                mp = world(m)[0]
                if (m['Light Circuit']['Circuit'] == was and math.hypot(mp[0] - p[0], mp[2] - p[2]) < FIT_R
                        and abs(mp[1] - p[1]) < 1.2):
                    m['Light Circuit']['Circuit'] = now
                    moved.append((m['id'], m['name'], now))
            break

    # The new switches.
    nid = max(e['id'] for e in every) + 1
    order = max(e.get('order', 0) for e in every) + 1
    made = []

    def new_entity(t, name, parent, pos, rot):
        nonlocal nid, order
        e = copy.deepcopy(t)
        e.update({'id': nid, 'order': order, 'name': name, 'parentId': parent, 'position': pos, 'rotation': rot})
        nid += 1
        order += 1
        d['models'].append(e) if 'path' in e else d['empties'].append(e)
        return e

    def rocker(parent, circuit, z):
        r = new_entity(rocker_t, 'Rocker', parent, [0.0, 0.0, round(z, 4)], [0.0, 0.0, 0.0, 1.0])
        r['Light Circuit'] = dict(rocker_t['Light Circuit'], Circuit=circuit)
        return r

    for name, storey, (x, z), n, circuits in SWITCHES:
        y = FLOOR[storey] + H
        fx, fz = on_wall(x, z, n, y)
        yaw = math.degrees(math.atan2(-n[1], n[0]))           # the plate's +X out of the wall
        pos, rot = to_local([fx, y, fz], k.euler_quat(yaw))
        if len(circuits) == 1:
            p = new_entity(plate_t, f'Light Switch {circuits[0]}', lights_g['id'], pos, rot)
            p['Light Switch'] = dict(plate_t['Light Switch'], Circuit=circuits[0], **{'Start On': True})
            rocker(p['id'], circuits[0], 0.0)
        else:
            p = new_entity(plate_t, f'Light Switch {name} ({" + ".join(circuits)})', lights_g['id'], pos, rot)
            del p['Light Switch']
            p['path'], p['pathGuid'] = DOUBLE, k.guid(repo, DOUBLE)
            p['collider'] = dict(plate_t['collider'], halfExtents=[0.005, 0.057, 0.0575])
            # left to right as you face it: the viewer's right is the plate's -Z
            for i, c in enumerate(circuits):
                gz = GANG * (1 - 2 * i)
                g = new_entity({}, f'Gang {c}', p['id'], [0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 1.0])
                g.update({'scale': [1.0, 1.0, 1.0], 'static': False,
                          'Light Switch': dict(plate_t['Light Switch'], Circuit=c, **{'Start On': True})})
                g['position'] = [0.0, 0.0, round(gz, 4)]
                rocker(g['id'], c, 0.0)
        made.append((name, circuits, (round(fx, 3), round(y, 3), round(fz, 3))))

    # GI Volumes: a split circuit's volumes take its new circuits too.
    gi = 0
    for e in d['empties']:
        v = e.get('GI Volume')
        if not v:
            continue
        cs = [c for c in v.get('Circuits', '').split(';') if c]
        add = [c2 for c in cs for c2 in SPLITS.get(c, []) if c2 not in cs]
        if add:
            v['Circuits'] = ';'.join(cs + list(dict.fromkeys(add)))
            gi += 1

    for x in lists:
        d[x] = [e for e in d[x] if e['id'] not in gone]
    for name, cs, p in made:
        print(f'  {name:26s} {" | ".join(cs):45s} at {p}')
    for i, nm, c in moved:
        print(f'  moved {i:6d} {nm[:50]:50s} -> {c}')
    print(f'forest_house_switches: {len(old)} old switches out, {len(made)} plates in, {len(moved)} lights/fittings '
          f'recircuited, {len(gone) - sum(1 + len(kids.get(e["id"], [])) for e in old)} stray lights removed, '
          f'{gi} GI Volumes widened')
    if '--dry-run' not in sys.argv:
        from import_model_library import write_json
        write_json(scene_path, d)


if __name__ == '__main__':
    main()
