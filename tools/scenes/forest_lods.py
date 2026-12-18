# Retunes the committed Forest's cedar LOD Groups in place to build_forest.py's current switch points, without
# rebuilding the scene (it carries hand edits the builder doesn't make):
#   - every cedar (Cedrus_tree_var* LOD Group: the stand, the infill, the young cedars, the yard's saplings, the one
#     fallen on the wall) to LODS['tree'], the same rule Forest.stamp applies (its last level takes the profile's last);
#   - every trunk cover (CedrusPlants_cover_var*) to cover_lod: distance switch points ending at the impostor start;
#   - small cedars (under SMALL_CEDAR m: the young cedars and the short variants) hold LOD1 until the impostor. On
#     LODS['tree'] they handed LOD1 to the pack's LOD3 at ~1.76 x their size (~20-25 m for a 12 m tree), in plain
#     view, and that mesh's trunk shades visibly darker; their LOD1 is light (simplify 0.7), so it stays instead.
#     Sizes come from the impostor bounds (impostors.json, the LOD0 mesh's) times the stamped scale.
#
#   python tools/scenes/forest_lods.py [<repo>] [--dry-run]
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_forest as bf  # noqa: E402


SMALL_CEDAR = 14.0      # m, the group's largest axis (the engine's automatic LOD Size)
HOLD_TO = 85.0          # m: LOD1 holds past the impostor start (70 m, plus its hysteresis)
Y_SCALE = 1.303         # the game camera's 75 deg FOV


def cedar_sizes(repo):
    path = os.path.join(repo, 'project', 'assets', 'Impostors', 'Cedrus_tree', 'impostors.json')
    with open(path, encoding='utf-8') as f:
        imp = json.load(f)['impostors']
    return {k: max(b - a for a, b in zip(v['boundsMin'], v['boundsMax'])) for k, v in imp.items()}


def hold_lod1(lod, size):
    """A small cedar's LOD Group: LOD0 as LODS['tree'], LOD1 to HOLD_TO m, the rest below it (never reached before the
    impostor takes over, but the last level keeps it drawn as far as before)."""
    lod1 = round(size * Y_SCALE / (2.0 * HOLD_TO), 5)
    lod['LOD 1'] = min(lod['LOD 1'], lod1)
    lod['LOD 2'] = round(min(bf.LODS['tree'][2], lod['LOD 1'] * 0.9), 5)
    lod['LOD 3'] = round(min(bf.LODS['tree'][3], lod['LOD 2'] * 0.9), 5)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(__file__), '..', '..'))
    scene_path = os.path.join(repo, 'project', 'scenes', 'Forest.json')
    with open(scene_path, encoding='utf-8') as f:
        d = json.load(f)
    trees = covers = small = 0
    profile = bf.LODS['tree']
    sizes = cedar_sizes(repo)
    by_id = {e['id']: e for e in d['empties']}

    def world_scale(e):
        s = 1.0
        while e:
            s *= max(e.get('scale', [1.0, 1.0, 1.0]))
            e = by_id.get(e.get('parentId'))
        return s

    for e in d['empties']:
        lod = e.get('LOD Group')
        if not lod:
            continue
        if e['name'].startswith('Cedrus_tree_var'):
            n = sum(1 for i in range(4) if lod.get(f'LOD {i}', 0.0) > 0.0)
            points = list(profile[:max(n - 1, 0)]) + [profile[-1]] if n else []
            for i, v in enumerate(points):
                lod[f'LOD {i}'] = v
            size = sizes.get(e['name'].split(' ')[0], 0.0) * world_scale(e)
            if n == 4 and 0.0 < size < SMALL_CEDAR:
                hold_lod1(lod, size)
                small += 1
            trees += 1
        elif e['name'].startswith('CedrusPlants_cover'):
            bf.cover_lod(e)
            covers += 1
    print(f'forest_lods: {trees} cedars to {profile} ({small} small ones hold LOD1 to {HOLD_TO} m), {covers} trunk covers to {bf.COVER_DIST} m')
    if '--dry-run' not in sys.argv:
        from import_model_library import write_json
        write_json(scene_path, d)


if __name__ == '__main__':
    main()
