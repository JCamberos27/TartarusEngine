# Passes over a converted Unity scene before it is written: doors shut, openables deduped, spawns put on the terrain.
# Split out of unity_prefabs.py.
import math
import os

from unity_space import _qmul, _qrot, _world_of, r6


def shut_ajar(pack, out):
    """A door the scene left ajar (the Office's dark metal doors, 20-60 degrees off the wall): the engine's Openable takes
    the authored pose as shut, so it would swing a further 90 degrees into the wall, or across its own doorway. The leaf,
    or the pivot it hangs on at its origin, turns back to the 90 degree step (in its parent) that sets it in its frame: wall
    (a box collider) just behind its hinge edge and just past its latch edge, 1 m up, and none across the leaf itself.
    The pack swings them ajar either way, so the nearest step is only the tie-break."""
    world = _world_of(out)
    ents = world.ents
    doors = set()
    for e in out['models']:
        if 'Openable' in e:
            doors.add(e['id'])
            doors.add(e['parentId'])
    boxes = []
    for e in ents.values():
        c = e.get('collider') or {}
        if e['id'] in doors or c.get('shape', -1) != 0 or c.get('isTrigger'):
            continue
        pos, rot, sc = world(e)
        inv = (-rot[0], -rot[1], -rot[2], rot[3])
        boxes.append((pos, inv, sc, c.get('center') or [0.0, 0.0, 0.0], c['halfExtents']))

    def walled(p):
        for pos, inv, sc, ce, he in boxes:
            v = _qrot(inv, tuple(a - b for a, b in zip(p, pos)))
            if all(abs(v[a] / (sc[a] or 1.0) - ce[a]) * abs(sc[a]) <= he[a] * abs(sc[a]) + 0.02 for a in range(3)):
                return True
        return False
    for leaf in out['models']:
        motion = (leaf.get('Openable') or {}).get('Motion')
        if motion not in ('Hinge Left', 'Hinge Right'):
            continue
        par = ents.get(leaf['parentId'])
        at_origin = all(abs(c) < 0.02 for c in leaf['position']) and abs(abs(leaf['rotation'][3]) - 1.0) < 1e-4
        pivot = par if par is not None and at_origin else leaf
        x, y, z, w = pivot['rotation']
        if abs(x) > 1e-3 or abs(z) > 1e-3:
            continue
        yaw = math.degrees(2.0 * math.atan2(y, w))
        off = (yaw + 45.0) % 90.0 - 45.0
        if abs(off) < 2.0:
            continue
        col = leaf.get('collider') or {}
        sc = world(leaf)[2]
        width = 2.0 * (col.get('halfExtents') or [0.45])[0] * abs(sc[0]) if col.get('shape', 0) == 0 else 0.9
        side = 1.0 if motion == 'Hinge Left' else -1.0
        pp = world(pivot)[0]
        pq = world(ents[pivot['parentId']])[1] if pivot['parentId'] in ents else (0.0, 0.0, 0.0, 1.0)
        best = None
        for k in range(4):
            h = math.radians(90.0 * k) * 0.5
            q = (0.0, math.sin(h), 0.0, math.cos(h))
            d = _qrot(_qmul(pq, q), (side, 0.0, 0.0))
            n = math.hypot(d[0], d[2]) or 1.0
            d = (d[0] / n, 0.0, d[2] / n)
            at = lambda t: (pp[0] + d[0] * t, pp[1] + 1.0, pp[2] + d[2] * t)  # noqa: E731
            score = walled(at(-0.15)) + walled(at(width + 0.15)) - 2 * walled(at(0.5 * width))
            turn = abs((yaw - 90.0 * k + 180.0) % 360.0 - 180.0)
            if best is None or (score, -turn) > (best[0], -best[1]):
                best = (score, turn, q)
        if best[0] <= 0:
            pack.report['ajar doors shut to the nearest 90 degrees (no wall found either side)'].append(pivot['name'])
        pivot['rotation'] = r6(best[2])
        pack.counts['ajar doors shut'] += 1


def dedupe_openables(out):
    """Two prefabs can each carry the same door in the same place (an elevator car and the wall around its shaft). Only
    one of them opens under Interact, so the twin would stay shut, in view and in the way: the later one is removed.
    (A leaf has no children; the removed entity's id is simply left unused.)"""
    world = _world_of(out)
    kept, twins = [], []
    for e in out['models']:
        if 'Openable' not in e:
            continue
        pos, rot, _ = world(e)
        twin = any(k[0] == e['path'] and k[3] == e['Openable']['Motion'] and
                   max(abs(a - b) for a, b in zip(k[1], pos)) < 0.1 and abs(sum(a * b for a, b in zip(k[2], rot))) > 0.999
                   for k in kept)
        if twin:
            twins.append(e)
        else:
            kept.append((e['path'], pos, rot, e['Openable']['Motion']))
    gone = {id(t) for t in twins}
    out['models'] = [e for e in out['models'] if id(e) not in gone]
    return len(twins)


def _walk(objs):
    for o in objs:
        yield o
        yield from _walk(o.children)


def spawn_on_terrain(conv, pack, out, keep):
    """The player spawn must stand above the scene's terrain mesh: one outside the terrain (the Unity rig can sit anywhere)
    moves to a point a quarter of the way across it, and one below the surface is lifted to a metre above it."""
    ter = next((e for e in out['models'] if e.get('path') in conv.terrain_mats and e['parentId'] == -1), None)
    spawn = next((e for e in keep if e['name'] == 'Player Spawn'), None)
    if ter is None or spawn is None:
        return
    vs = []
    with open(os.path.join(pack.repo, 'project', *ter['path'].split('/')), encoding='utf-8') as f:
        for line in f:
            if line.startswith('v '):
                _, x, y, z = line.split()
                vs.append((float(x), float(y), float(z)))
    nx = next(i for i, v in enumerate(vs) if v[2] != vs[0][2])
    nz = len(vs) // nx
    x0, x1, z0, z1 = vs[nx - 1][0], vs[0][0], vs[0][2], vs[-1][2]   # the OBJ is mirrored: x runs from 0 down to -width

    def height(x, z):
        i = min(max(round((x1 - x) / (x1 - x0) * (nx - 1)), 0), nx - 1)
        j = min(max(round((z - z0) / (z1 - z0) * (nz - 1)), 0), nz - 1)
        return vs[j * nx + i][1] * ter['scale'][1] + ter['position'][1]
    lx, lz = spawn['position'][0] - ter['position'][0], spawn['position'][2] - ter['position'][2]
    if not (x0 <= lx <= x1 and z0 <= lz <= z1):
        lx, lz = x1 + (x0 - x1) * 0.25, z0 + (z1 - z0) * 0.25
        spawn['position'][0], spawn['position'][2] = r6([lx + ter['position'][0]])[0], r6([lz + ter['position'][2]])[0]
        pack.report['player spawn outside the terrain (moved a quarter of the way across it)'].append(pack.name)
    ground = height(lx, lz)
    if spawn['position'][1] < ground + 1.0:
        spawn['position'][1] = round(ground + 1.0, 6)
        pack.report['player spawn below the terrain (lifted to 1 m above it)'].append(pack.name)
