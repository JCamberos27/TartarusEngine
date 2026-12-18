# Thickens the committed Forest in place: more cedars in the gaps the first layout left, young cedars under them, and a
# denser understory (ferns, the pack's Middle_WildFern stands, bushes and dry leaf litter), without touching anything
# already in the scene. The Forest carries hand edits build_forest.py doesn't make, so this adds to it instead of
# rebuilding it (as forest_house_into.py does for the house).
#
#   python tools/scenes/forest_densify.py [<repo>] [--dry-run]
#
# Budget (docs/PERF_BUDGET.md: p99 <= 16.6 ms on the reference PC). What keeps the extra trees cheap:
#   - Past the impostor start (40 m) a cedar is one octahedral card in one instanced draw, its shadow too, so most of
#     the new trees - the ones in the belt past the wall and deep in the stand - cost a card each.
#   - The young cedars are the same LOD prefabs scaled down: their automatic LOD size shrinks with them, so they drop
#     to the low levels much nearer than a full-size cedar does.
#   - Nothing low to the ground casts a shadow (the committed Forest already has shadows off on its ground cover):
#     only the cedars, the saplings and the bushes do.
#   - Every piece is a stamped LOD prefab with the builder's own switch points (build_forest.LODS), culled at the same
#     screen sizes as what's there.
# Placement keeps the builder's rules: the clearing, the trail, the wall strip and the house's lot stay open; nothing
# lands on a log, rock, stump, deadfall or existing trunk; trees upright sunk to the low side of their foot, ground
# pieces tipped to the slope. The Forest Grass density map is thinned under the new crowns and cut round the new trunks.
# Deterministic (fixed seeds): running it twice adds twice, so it refuses a scene that already has its layers unless
# --again is given.
import base64
import json
import math
import os
import random
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_forest as bf  # noqa: E402
import forest_house as fh  # noqa: E402
import scene_kit as k  # noqa: E402

# How much to add. The spacing rule is the builder's (3.2 m in a clump to 9 m in a glade) tightened; only gaps that
# fit the tighter rule take a tree, so the clumps and glades keep their shape.
INNER_SPACING = (2.5, 3.4)       # base, glade extra, inside the wall (builder: 3.2, 5.8 everywhere)
INNER_MAX = 170
INFILL_SPACING = (2.7, 4.6)      # past the wall: mostly impostor cards
INFILL_MAX = 300
BELT_OUTER = 112.0               # trees out to here (builder: 100): the terrain runs to 120
SAPLINGS_MAX = 380               # young cedars in the understory
SAPLING_SCALE = (0.28, 0.5)
SAPLING_SPACING = 2.2
UNDERSTORY = {                   # (patches, plants per patch, patch radius, scale)
    'Middle Ferns': (140, (4, 8), 2.6, (0.8, 1.25)),
    'More Ferns': (150, (4, 9), 3.0, (0.75, 1.3)),
}
BUSHES_MAX = 260
LITTER_MAX = 220
NAMES = ('Cedars Infill', 'Young Cedars', 'Middle Ferns', 'More Ferns', 'Understory Bushes', 'Leaf Litter')

VEG = bf.VEG
MIDDLE_FERNS = [VEG + f'Ferns/Prefabs/Middle_WildFern_var{n} Variant.prefab' for n in range(1, 6)]
LITTER = [VEG + 'Roldana_plant/Prefabs/Roldana_dry_leaves_var1.prefab',
          VEG + 'Roldana_plant/Prefabs/Roldana_dry_leaves_var2 Variant.prefab',
          bf.GO + 'Generic_dry_leaves_var1.prefab', bf.GO + 'Dry_leaves_Mushrooms_var1.prefab']


class SceneTerrain(bf.Terrain):
    """The committed Forest Floor's own heights (what the engine draws and collides with)."""
    def __init__(self, floor):
        t = floor['Terrain']
        n = int(t['Res X'])
        if n != bf.TERRAIN_RES or int(t['Res Z']) != n or abs(t['Size X'] - bf.TERRAIN_SIZE) > 1e-3:
            sys.exit('forest_densify: the Forest Floor is not the grid build_forest.py makes')
        self.cell = bf.TERRAIN_SIZE / (n - 1)
        self.lo, self.hi = t['Height Min'], t['Height Max']
        q = struct.unpack('<%dH' % (n * n), base64.b64decode(t['Heights']))
        self.h = [self.lo + v * (self.hi - self.lo) / 65535 for v in q]


def world_pos(ents, e):
    """An entity's world position, through its parents' translations, yaws and uniform scales (the Forest's layer
    groups are identity; deadfall sites and the hero spot only translate)."""
    p = list(e['position'])
    cur = ents.get(e['parentId'])
    while cur is not None:
        sc = cur.get('scale', [1.0, 1.0, 1.0])
        p = k.qrot(cur.get('rotation', [0.0, 0.0, 0.0, 1.0]), [p[0] * sc[0], p[1] * sc[1], p[2] * sc[2]])
        p = [p[i] + cur['position'][i] for i in range(3)]
        cur = ents.get(cur['parentId'])
    return p


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    dry, again = '--dry-run' in sys.argv, '--again' in sys.argv
    repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(__file__), '..', '..'))
    scene_path = os.path.join(repo, 'project', 'scenes', 'Forest.json')
    with open(scene_path, encoding='utf-8') as f:
        d = json.load(f)
    keys = ('empties', 'boxes', 'models')
    ents = {e['id']: e for key in keys for e in d[key]}
    root = next(e for e in d['empties'] if e['parentId'] == -1 and e['name'] == 'Forest')
    layers = {e['name']: e for e in ents.values() if e['parentId'] == root['id']}
    if not again and any(n in layers for n in NAMES):
        sys.exit('forest_densify: the Forest already has the densified layers (--again adds another round)')
    floor = next(e for e in d['models'] if e['name'] == 'Forest Floor' and 'Terrain' in e)
    H = SceneTerrain(floor)

    s = bf.Forest(d, repo)
    s.empties, s.boxes, s.models = d['empties'], d['boxes'], d['models']
    s._id = max(ents)
    s.data = {kk: v for kk, v in d.items() if kk not in keys}

    # What's there: trunks (with the spacing each holds in the tighter rule) and every solid piece's spot.
    kids = {}
    for e in ents.values():
        kids.setdefault(e['parentId'], []).append(e)
    old_trees = []
    for layer in ('Cedars', 'Fallen On Wall'):
        if layer not in layers:
            continue
        group = layers[layer]
        members = kids.get(group['id'], []) if layer == 'Cedars' else [group]
        for t in members:
            x, _, z = world_pos(ents, t)
            kid = next((c['name'] for c in kids.get(t['id'], []) if c['name'].startswith('Cedrus_tree_var')), t['name'])
            prefab = kid.split(' ')[0] + '.prefab'
            old_trees.append((x, z, t.get('scale', [1.0])[0], prefab))
    solids = []
    for layer in ('Logs', 'Rocks', 'Stumps', 'Deadfall', 'Hero Spot', 'Mounds'):
        for item in kids.get(layers[layer]['id'], []) if layer in layers else []:
            x, _, z = world_pos(ents, item)
            r = 2.0 if layer in ('Logs', 'Deadfall') else 1.2
            solids.append((x, z, r * item.get('scale', [1.0])[0]))
            for c in kids.get(item['id'], []):   # deadfall sites: the log and its crown sit off the site's origin
                if layer == 'Deadfall':
                    cx_, _, cz_ = world_pos(ents, c)
                    solids.append((cx_, cz_, 1.6))
    block = bf.Grid(4.0)
    for x, z, r in solids:
        block.add(x, z, r)
    trunks = bf.Grid(2.0)
    for x, z, sc, _p in old_trees:
        trunks.add(x, z, 0.6 * sc)

    cx, cz, cr = bf.CLEARING
    counts = {}

    def spacing(x, z, base, extra):
        return base + extra * (1.0 - bf.noise2(x, z, 3, 22.0)) ** 1.5

    def open_ground(x, z, clear_tree):
        return (not bf.by_wall(x, z, clear_tree) and bf.trail_d(x, z) >= bf.PATH_TREES and not fh.in_lot(x, z, 2.5)
                and not block.near(x, z, 0.0))

    trees = s.usable(bf.TREES)
    covers = {n: p for n, p in bf.TREE_COVER.items() if s.prefab(p)}
    new_trees = []

    # --- infill: cedars in the gaps the tighter rule finds, out to BELT_OUTER.
    rng, cover_rng = random.Random(101), random.Random(103)
    inner = lambda x, z: abs(x) < bf.HALF and abs(z) < bf.HALF  # noqa: E731
    rule = lambda x, z: spacing(x, z, *(INNER_SPACING if inner(x, z) else INFILL_SPACING))  # noqa: E731
    grid = bf.Grid(4.0)
    for x, z, sc, _p in old_trees:
        grid.add(x, z, rule(x, z))
    grp = s.empty('Cedars Infill', root['id'], (0, 0, 0), static=True)
    n_in = n_out = 0
    for _ in range(120000):
        if n_in >= INNER_MAX and n_out >= INFILL_MAX:
            break
        x, z = rng.uniform(-BELT_OUTER, BELT_OUTER), rng.uniform(-BELT_OUTER, BELT_OUTER)
        dc = math.hypot(x - cx, z - cz)
        if dc < cr + 3.0 or (n_in >= INNER_MAX if inner(x, z) else n_out >= INFILL_MAX):
            continue
        sp = rule(x, z)
        if grid.near(x, z, sp) or not open_ground(x, z, bf.WALL_CLEAR_TREE):
            continue
        grid.add(x, z, sp)
        scale = rng.uniform(0.6, 0.85) if dc < cr + 8.0 else rng.uniform(0.75, 1.2)
        path, yaw = rng.choice(trees), round(rng.uniform(0, 360), 1)
        y = H.low(x, z, 0.5 * scale)
        tree = s.stamp(path, grp, (round(x, 2), round(y, 3), round(z, 2)), yaw=yaw, scale=round(scale, 3), name='Cedar',
                       lod=bf.LODS['tree'])
        var = int(path.rsplit('_var', 1)[1].split('.')[0])
        if var in covers and cover_rng.random() < bf.TREE_COVER_SHARE:
            s.stamp(covers[var], tree, (0.0, 0.0, 0.0), lod=bf.LODS['tree'])
            bf.cover_lod(next(e for e in reversed(s.empties) if 'LOD Group' in e and e['name'].startswith('CedrusPlants_cover')))
        new_trees.append((x, z, scale, path))
        trunks.add(x, z, 0.6 * scale)
        n_in, n_out = n_in + inner(x, z), n_out + (not inner(x, z))
    counts['infill cedars (inside the wall)'], counts['infill cedars (past it)'] = n_in, n_out

    # --- young cedars: small copies in the understory, between trunks but not in the glades' open middles.
    rng = random.Random(107)
    young = s.empty('Young Cedars', root['id'], (0, 0, 0), static=True)
    yg, n_young = bf.Grid(2.0), 0
    for _ in range(60000):
        if n_young >= SAPLINGS_MAX:
            break
        span = bf.HALF if rng.random() < 0.7 else bf.HALF + 30
        x, z = rng.uniform(-span, span), rng.uniform(-span, span)
        if math.hypot(x - cx, z - cz) < cr + 1.0 or bf.noise2(x, z, 3, 22.0) < 0.3:
            continue
        if trunks.near(x, z, 1.4) or yg.near(x, z, SAPLING_SPACING) or not open_ground(x, z, bf.WALL_CLEAR):
            continue
        yg.add(x, z, SAPLING_SPACING)
        scale = round(rng.uniform(*SAPLING_SCALE), 3)
        path = rng.choice(trees)
        s.stamp(path, young, (round(x, 2), round(H.low(x, z, 0.3 * scale), 3), round(z, 2)),
                yaw=round(rng.uniform(0, 360), 1), scale=scale, name='Young Cedar', lod=bf.LODS['tree'])
        trunks.add(x, z, 0.4 * scale)
        new_trees.append((x, z, scale, path))
        n_young += 1
    counts['young cedars'] = n_young

    # --- the understory: fern stands round trunks, bushes, dry leaf litter.
    inside = [(x, z) for x, z, *_ in old_trees + new_trees if abs(x) < bf.HALF + 6 and abs(z) < bf.HALF + 6]
    rng = random.Random(109)
    occupied = bf.Grid(2.0)

    def ok(x, z, clear=bf.WALL_CLEAR):
        return (abs(x) <= bf.HALF + 4 and abs(z) <= bf.HALF + 4 and math.hypot(x - cx, z - cz) >= cr - 0.5
                and not bf.by_wall(x, z, clear) and bf.trail_d(x, z) >= bf.PATH_KEEP and not fh.in_lot(x, z, 0.5)
                and not block.near(x, z, 0.0) and not trunks.near(x, z, 0.25))

    def stands(name, paths, n_patches, per_patch, radius, scale):
        group = s.empty(name, root['id'], (0, 0, 0), static=True)
        usable = s.usable(paths)
        n = 0
        for _ in range(n_patches * 20):
            if n_patches <= 0 or not usable:
                break
            ax, az = rng.choice(inside)
            a, r = rng.uniform(0, 2 * math.pi), rng.uniform(1.0, 5.0)
            x0, z0 = ax + math.cos(a) * r, az + math.sin(a) * r
            if not ok(x0, z0):
                continue
            n_patches -= 1
            kind = rng.sample(usable, min(2, len(usable)))
            for _ in range(rng.randint(*per_patch)):
                a, r = rng.uniform(0, 2 * math.pi), radius * rng.random() ** 0.7
                x, z = x0 + math.cos(a) * r, z0 + math.sin(a) * r
                if not ok(x, z) or occupied.near(x, z, 0.75):
                    continue
                occupied.add(x, z, 0.75)
                s.stamp(rng.choice(kind), group, (round(x, 2), round(H.low(x, z, 0.25), 3), round(z, 2)),
                        yaw=round(rng.uniform(0, 360), 1), scale=round(rng.uniform(*scale), 3), lod=bf.LODS['plant'])
                n += 1
        counts[name.lower()] = n
        return group

    quiet_groups = []
    fern_paths = [p for sp in bf.FERN_SPECIES for p in sp]
    quiet_groups.append(stands('Middle Ferns', MIDDLE_FERNS, *UNDERSTORY['Middle Ferns']))
    quiet_groups.append(stands('More Ferns', fern_paths, *UNDERSTORY['More Ferns']))

    bushes = s.empty('Understory Bushes', root['id'], (0, 0, 0), static=True)
    usable, n = s.usable(bf.BUSHES), 0
    for _ in range(BUSHES_MAX * 10):
        if n >= BUSHES_MAX or not usable:
            break
        ax, az = rng.choice(inside)
        a, r = rng.uniform(0, 2 * math.pi), rng.uniform(1.5, 6.0)
        x, z = ax + math.cos(a) * r, az + math.sin(a) * r
        if not ok(x, z) or occupied.near(x, z, 1.8):
            continue
        occupied.add(x, z, 1.8)
        sc = round(rng.uniform(0.7, 1.2), 3)
        s.stamp(rng.choice(usable), bushes, (round(x, 2), round(H.low(x, z, 0.3 * sc), 3), round(z, 2)),
                yaw=round(rng.uniform(0, 360), 1), scale=sc, lod=bf.LODS['plant'])
        n += 1
    counts['understory bushes'] = n

    litter = s.empty('Leaf Litter', root['id'], (0, 0, 0), static=True)
    usable, n = s.usable(LITTER), 0
    for _ in range(LITTER_MAX * 10):
        if n >= LITTER_MAX or not usable:
            break
        ax, az = rng.choice(inside)
        a, r = rng.uniform(0, 2 * math.pi), rng.uniform(0.6, 4.0)
        x, z = ax + math.cos(a) * r, az + math.sin(a) * r
        if not ok(x, z) or occupied.near(x, z, 0.9):
            continue
        occupied.add(x, z, 0.9)
        sc = round(rng.uniform(0.8, 1.3), 3)
        s.stamp(rng.choice(usable), litter, (round(x, 2), round(H(x, z), 3), round(z, 2)),
                yaw=round(rng.uniform(0, 360), 1), scale=sc, lod=bf.LODS['small'], normal=H.normal(x, z, 0.6 * sc))
        n += 1
    counts['leaf litter'] = n
    quiet_groups.append(litter)

    # Shadows off on the ground-level layers (only the trees and bushes cast).
    by_id = {e['id']: e for key in keys for e in getattr(s, key)}
    children = {}
    for e in by_id.values():
        children.setdefault(e['parentId'], []).append(e['id'])
    n_quiet = 0
    for g in quiet_groups:
        stack = [g]
        while stack:
            i = stack.pop()
            stack.extend(children.get(i, []))
            e = by_id[i]
            if 'path' in e:
                e['castShadows'] = 0
                n_quiet += 1
    counts['quiet models'] = n_quiet

    # --- the Forest Grass: thinner under the new crowns (the builder's canopy falloff, the new crowns added to the
    # old ones' shade) and cut round the new trunks.
    grass = next(e for e in s.empties if e['name'] == 'Forest Grass' and 'Grass Area' in e)
    ga = grass['Grass Area']
    n = int(ga['Map Res X'])
    vals = list(base64.b64decode(ga['Density Map']))
    if len(vals) != n * n or n != int(round(bf.GRASS_SPAN / bf.GRASS_CELL)) + 1:
        sys.exit('forest_densify: the Forest Grass map is not the size build_forest.py makes')
    old_mask, all_mask = bf.GrassMask(), bf.GrassMask()
    crown_r = lambda p, sc: 1.2 * min(max(bf.FOOTPRINTS['crowns'].get(os.path.basename(p), 3.0), 2.0), 5.0) * sc  # noqa
    for x, z, sc, p in old_trees:
        if abs(x) < bf.GRASS_SPAN / 2 + 10 and abs(z) < bf.GRASS_SPAN / 2 + 10:
            r = crown_r(p, sc)
            old_mask.crown(x, z, r)
            all_mask.crown(x, z, r)
    for x, z, sc, p in new_trees:
        if abs(x) < bf.GRASS_SPAN / 2 + 10 and abs(z) < bf.GRASS_SPAN / 2 + 10:
            all_mask.crown(x, z, crown_r(p, sc))
            all_mask.circle(x, z, bf.TRUNK_CLEAR * sc)
    lo, hi = bf.GRASS_SHADE

    def thin(shade):
        t = min(max((shade - lo) / (hi - lo), 0.0), 1.0)
        return 1.0 - (1.0 - bf.GRASS_UNDER) * t * t * (3 - 2 * t)
    changed = 0
    for j in range(n):
        wz = -bf.GRASS_SPAN / 2 + j * old_mask.step
        for i in range(n):
            c = j * n + i
            if vals[c] == 0:
                continue
            wx = -bf.GRASS_SPAN / 2 + i * old_mask.step
            if math.hypot(wx - cx, wz - cz) < cr or fh.in_lot(wx, wz):
                continue
            t_old, t_all = thin(old_mask.shade[c]), thin(all_mask.shade[c])
            ratio = (t_all / t_old if t_old > 1e-3 else 1.0) * all_mask.cut[c]
            v = int(round(vals[c] * min(ratio, 1.0)))
            if v != vals[c]:
                vals[c] = v
                changed += 1
    ga['Density Map'] = base64.b64encode(bytes(vals)).decode('ascii')
    counts['grass samples thinned'] = changed

    for p, why in sorted(s.rejected.items()):
        print(f'forest_densify: left out {p}: {why}')
    total = sum(1 for key in keys for e in getattr(s, key)) - len(ents)
    print('forest_densify: ' + ', '.join(f'{v} {kk}' for kk, v in counts.items()) + f'; {total} entities added')
    if dry:
        return
    s.write(scene_path)
    print(f'forest_densify: wrote {scene_path}')


if __name__ == '__main__':
    main()
