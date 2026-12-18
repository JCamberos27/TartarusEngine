# Retunes the committed Forest's cedar LOD Groups in place to build_forest.py's current switch points, without
# rebuilding the scene (it carries hand edits the builder doesn't make):
#   - every cedar (Cedrus_tree_var* LOD Group: the stand, the infill, the young cedars, the yard's saplings, the one
#     fallen on the wall) to LODS['tree'], the same rule Forest.stamp applies (its last level takes the profile's last);
#   - every trunk cover (CedrusPlants_cover_var*) to cover_lod: distance switch points ending at the impostor start.
#
#   python tools/scenes/forest_lods.py [<repo>] [--dry-run]
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import build_forest as bf  # noqa: E402


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    repo = os.path.abspath(args[0] if args else os.path.join(os.path.dirname(__file__), '..', '..'))
    scene_path = os.path.join(repo, 'project', 'scenes', 'Forest.json')
    with open(scene_path, encoding='utf-8') as f:
        d = json.load(f)
    trees = covers = 0
    profile = bf.LODS['tree']
    for e in d['empties']:
        lod = e.get('LOD Group')
        if not lod:
            continue
        if e['name'].startswith('Cedrus_tree_var'):
            n = sum(1 for i in range(4) if lod.get(f'LOD {i}', 0.0) > 0.0)
            points = list(profile[:max(n - 1, 0)]) + [profile[-1]] if n else []
            for i, v in enumerate(points):
                lod[f'LOD {i}'] = v
            trees += 1
        elif e['name'].startswith('CedrusPlants_cover'):
            bf.cover_lod(e)
            covers += 1
    print(f'forest_lods: {trees} cedars to {profile}, {covers} trunk covers to {bf.COVER_DIST} m')
    if '--dry-run' not in sys.argv:
        from import_model_library import write_json
        write_json(scene_path, d)


if __name__ == '__main__':
    main()
