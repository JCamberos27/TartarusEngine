# Empties the Forest house in place, as a house you've just moved into: the shell, its doors and what's built in stay;
# everything a previous owner brought, and every stain decal in the scene, goes. Forest.json carries hand edits, so this
# edits it in place (like forest_densify.py) instead of rebuilding.
#
# Kept: House_01 (walls, roofs, floors, stairs, porch, doors), the ceiling and wall light fittings and their lights,
# the light switches, the fridge, the kitchen units (with the stove, dishwasher and hood), the bathroom fittings (sink,
# toilet, bath, mirror), the fireplaces, the built-in wardrobes, the wall pillars, the vents and the washing machines.
# Removed: the furniture, the decor (paintings, plants, curtains, rugs, books, candles, toiletries...), the standing and
# table lamps (with their lights; their circuits leave the GI Volumes), the Rubbish, Store Room, Over The Fireplace and
# Damage groups, and the stain decals on the dead car and the concrete wall.
#
# The baked bounce light (scenes/Forest.gi) still holds the furniture: re-bake it after this
# (`--bake-gi scenes/Forest.json`).
#
#   python tools/scenes/forest_house_empty.py [<repo>] [--dry-run]
import collections
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'assets'))

KEEP_PROPS = re.compile(r'^(Kitcabinet_.*|Fridge|Lamp_ceiling_circle|Lamp_chandelier|Lamp_bedroom|Lamp_kitchen_[AB]|'
                        r'Lamp_wall_.*|T_sink|T_toilet|T_bathtub|Mirror|Fireplace_withwall|Clothcloset_with_wall|'
                        r'Wooden_wallpilar|Ventilationgrid|Washingmachine)$')
DROP_GROUPS = ('Rubbish', 'Store Room', 'Over The Fireplace', 'Damage')
LAMP_CIRCUIT = re.compile(r'^(Lamp_stand|Lamp_table_[AB]|Lamp_floor) \d+$')   # the lamps switched on themselves


def base(name):
    """A prop's kind: its name without the ' (n)' copy number or the ' (fixture for ...)' / ' (den)' note."""
    return re.sub(r'\s*\(.*\)$', '', name).strip()


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(__file__), '..', '..'))
    scene_path = os.path.join(repo, 'project', 'scenes', 'Forest.json')
    with open(scene_path, encoding='utf-8') as f:
        d = json.load(f)
    lists = [k for k in ('empties', 'models', 'boxes') if k in d]
    every = [e for k in lists for e in d[k]]
    by_id = {e['id']: e for e in every}
    kids = collections.defaultdict(list)
    for e in every:
        kids[e.get('parentId')].append(e)

    def path(e):
        names = []
        while e:
            names.append(e['name'])
            e = by_id.get(e.get('parentId'))
        return '/'.join(reversed(names))

    def one(name):
        found = [e for e in d['empties'] if path(e) == name]
        assert len(found) == 1, (name, len(found))
        return found[0]

    layout = one('Forest/Abandoned House/Pack Layout')
    props = one('Forest/Abandoned House/Pack Layout/House_01_Props')
    lights = one('Forest/Abandoned House/Pack Layout/House Lights')
    roots, why = [], collections.Counter()
    for e in kids[props['id']]:
        if not KEEP_PROPS.match(base(e['name'])):
            roots.append(e)
            why['prop ' + base(e['name'])] += 1
    for e in kids[layout['id']]:
        if e['name'] in DROP_GROUPS:
            roots.append(e)
            why['group ' + e['name']] += 1
    gone_circuits = set()
    for e in kids[lights['id']]:
        circuit = (e.get('Light Circuit') or {}).get('Circuit', '')
        if LAMP_CIRCUIT.match(circuit) or e['name'].startswith('LP_candle'):
            roots.append(e)
            why['light ' + (circuit or e['name'])] += 1
            if circuit:
                gone_circuits.add(circuit)
    for e in every:
        if 'Decal' in e and e not in roots:
            roots.append(e)
            why['decal under ' + by_id[e['parentId']]['name']] += 1
    # A Wall Decals group left empty goes too.
    for e in d['empties']:
        if e['name'] == 'Wall Decals' and all('Decal' in k for k in kids[e['id']]):
            roots.append(e)

    gone = set()
    stack = [e['id'] for e in roots]
    while stack:
        i = stack.pop()
        if i in gone:
            continue
        gone.add(i)
        stack.extend(k['id'] for k in kids[i])
    # A lamp model's own circuit (Interact on the lamp) leaves with it.
    for i in gone:
        c = (by_id[i].get('Light Circuit') or {}).get('Circuit', '')
        if LAMP_CIRCUIT.match(c):
            gone_circuits.add(c)

    gi = 0
    for e in d['empties']:
        v = e.get('GI Volume')
        if v and e['id'] not in gone:
            kept = [c for c in v.get('Circuits', '').split(';') if c and c not in gone_circuits and not LAMP_CIRCUIT.match(c)]
            if ';'.join(kept) != v.get('Circuits', ''):
                v['Circuits'] = ';'.join(kept)
                gi += 1

    for k in lists:
        d[k] = [e for e in d[k] if e['id'] not in gone]
    for k, n in sorted(why.items()):
        print(f'  {n:4d}  {k}')
    print(f'forest_house_empty: {len(gone)} entities removed ({len(roots)} roots), circuits gone {sorted(gone_circuits)}, '
          f'{gi} GI Volumes trimmed')
    if '--dry-run' not in sys.argv:
        from import_model_library import write_json
        write_json(scene_path, d)


if __name__ == '__main__':
    main()
