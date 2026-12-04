"""One .prefab (and .meta) next to every library model, so the models appear in the asset browser as droppable prefabs.

For each .fbx/.obj/.glb/.gltf under project/assets/{Furniture,Architecture,Props,Environments/Apartment} (Characters is
never touched) this writes <stem>.prefab beside the model: one model entity pointing at the model's guid, plus a collider.
Materials are not written: the model's own .meta materialRemap (import_model_library.py) already binds them, so the
prefab instance gets the same ones.

Colliders (same JSON shape unity_prefabs.py writes): a triangle mesh (shape 4) for everything under Architecture/
except doors. Everything else gets no collider: a fitted box needs the model's bounds, which the engine no longer
reports, so add one in the editor where it matters.

  python tools/assets/make_model_prefabs.py [--dry] [--force]
"""
import argparse
import collections
import json
import os

from import_model_library import write_json, write_meta

ROOTS = ['Furniture', 'Architecture', 'Props', 'Environments/Apartment']
MODEL_EXT = ('.fbx', '.obj', '.glb', '.gltf')


def models(assets):
    """[(rel path under assets, abs path)] of every model that has a model .meta in the clone."""
    out = []
    for root in ROOTS:
        for d, _, files in os.walk(os.path.join(assets, *root.split('/'))):
            for f in sorted(files):
                if f.lower().endswith(tuple(e + '.meta' for e in MODEL_EXT)):
                    p = os.path.join(d, f[:-5])
                    out.append((os.path.relpath(p, assets).replace(os.sep, '/'), p))
    return out


def collider(rel):
    if rel.startswith('Architecture/') and 'door' not in os.path.basename(rel).lower():
        return {'friction': 0.6, 'isTrigger': False, 'shape': 4}
    return None


def prefab(rel, guid, col):
    entity = {'id': 0, 'name': os.path.splitext(os.path.basename(rel))[0], 'order': 0, 'parentId': -1,
              'path': 'assets/' + rel, 'pathGuid': guid, 'position': [0.0, 0.0, 0.0], 'rotation': [0.0, 0.0, 0.0, 1.0],
              'scale': [1.0, 1.0, 1.0], 'static': True}
    if col is not None:
        entity['collider'] = col
    return {'boxes': [], 'empties': [], 'formatVersion': 4, 'models': [entity]}


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--repo', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
    ap.add_argument('--dry', action='store_true')
    ap.add_argument('--force', action='store_true')
    args = ap.parse_args()
    assets = os.path.abspath(os.path.join(args.repo, 'project', 'assets'))

    todo, counts = [], collections.Counter()
    for rel, path in models(assets):
        stem = os.path.splitext(path)[0]
        top = '/'.join(rel.split('/')[:2 if rel.startswith('Environments') else 1])
        if os.path.exists(stem + '.prefab') and not args.force:
            counts[top, 'exists'] += 1
        else:
            todo.append((rel, path, top))
    if args.dry:
        for (top, what), n in sorted(counts.items()):
            print(f'{top}: {n} {what}')
        for top, n in sorted(collections.Counter(t for _, _, t in todo).items()):
            print(f'{top}: {n} to write')
        return
    for rel, path, top in todo:
        with open(path + '.meta', encoding='utf-8') as f:
            guid = json.load(f)['guid']
        out = os.path.splitext(path)[0] + '.prefab'
        col = collider(rel)
        if col is None:
            counts[top, 'without a collider'] += 1
        write_json(out, prefab(rel, guid, col))
        write_meta(out, 'assets/' + os.path.dirname(rel), 'prefab')
        counts[top, 'written'] += 1
    for (top, what), n in sorted(counts.items()):
        print(f'{top}: {n} {what}')


if __name__ == '__main__':
    main()
