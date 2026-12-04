# Imports the model library from the shared Drive's Asset Library into project/assets, ready to drag into a scene.
# PACKS paths are relative to the Asset Library (G:\My Drive\Tartarus Assets\Asset Library, <Category>\<Pack>).
# Only the Props packs are still there; the Architecture sources left the library (their imported copies in
# project/assets are what's kept), so those packs find nothing unless --library points at an old copy.
#   - models  -> <Pack>/Models/*.fbx, each .meta with its scale, pivot and a materialRemap onto the .mat files below
#   - maps    -> <Pack>/Textures/<Set>/... (the ones the Standard shader uses; height / packed "Arm" maps are skipped)
#   - .mat    -> <Pack>/Materials/M_<Set>.mat, one per texture set, shared by every model that uses it
# The payloads (fbx, png, jpg, tga) are git-ignored; afterwards run asset_manifest.py build + export so they reach
# the Drive's Used folder. The engine no longer reports model bounds or material names, so a new model gets no pivot
# offset or material remap here; a model imported before keeps the ones its .meta already has.
#
#   python tools/assets/import_model_library.py <repo> [--library <Asset Library dir>]
import argparse
import json
import os
import re
import secrets
import shutil
import sys

DEFAULT_LIBRARY = r'G:\My Drive\Tartarus Assets\Asset Library'

# --- map types -------------------------------------------------------------------------------------------------
# Suffix (after the set name) -> slot. Order matters: the first match wins.
MAP_PATTERNS = [
    ('skip', r'(height|hm|arm)'),
    ('albedo', r'(base_?color|diffuse|albedo|dm)'),
    ('normal', r'(normal|nor_gl|nm)'),
    ('metallic', r'(metallic|mm)'),
    ('roughness', r'(roughness|rough|rm)'),
    ('ao', r'(ambient_occlusion|occlusion|ao)'),
    ('emissive', r'(emissive)'),
]
MAP_RE = [(kind, re.compile(r'^(?P<set>.+?)[_ ]' + pat + r'(?:_\d+k)?$', re.I))
          for kind, pat in MAP_PATTERNS]
IMAGE_EXT = ('.png', '.jpg', '.jpeg', '.tga')


def classify(stem):
    for kind, rx in MAP_RE:
        m = rx.match(stem)
        if m:
            return kind, m.group('set')
    return None, None


# --- packs -----------------------------------------------------------------------------------------------------
# Each pack: dest folder under project/assets, its models (library-relative files) and its texture folders
# (library-relative, each holding one or more sets). Set names are tidied by SET_NAMES.
PACKS = [
    {'dest': 'Architecture/Building', 'models': ['Architecture/Building/Models/*.fbx'],
     'textures': ['Architecture/Building/Ceilings/*', 'Architecture/Building/Floors/*', 'Architecture/Building/Walls/*',
                  'Architecture/Building/PolyHaven_2K']},
    {'dest': 'Architecture/Doors', 'models': ['Architecture/Door/Option_1/Door_Op_1.fbx', 'Architecture/Door/Option_2/Door_Op_2.fbx'],
     'textures': ['Architecture/Door/Textures/White/4096',
                  'Props/Electrical/Hardware/Hardware_Textures/Hardware_White_Color/2048',
                  'Props/Electrical/Hardware/Hardware_Textures/Hardware_Dark_Color/2048',
                  'Props/Electrical/Hardware/Numbers_Textutes/Option_1/2048',
                  'Props/Electrical/Hardware/Numbers_Textutes/Option_2/2048']},
    {'dest': 'Props/Cross', 'models': ['Props/Cross/Cross.fbx'], 'textures': ['Props/Cross/Textures']},
    # The outlets left the library (Props/Electrical was cut down to its light switches).
    {'dest': 'Props/Electrical', 'models': ['Props/Light_Switches/Models/Light_Switches.fbx',
                                            'Props/Electrical/Outlets/Outlet_Electrical.fbx', 'Props/Electrical/Outlets/Outlet_Gfi.fbx'],
     'textures': ['Props/Light_Switches/Light_Switches_Textures/*', 'Props/Electrical/Outlets/Textures/*']},
    {'dest': 'Props/Holy_Bible', 'models': ['Props/Holy_Bible/Holy_Bible.fbx'], 'textures': ['Props/Holy_Bible/Textures']},
    # D.fbx is a byte-for-byte twin of Knife.fbx in geometry; only the one is imported.
    {'dest': 'Props/Knife', 'models': ['Props/Knife/Models/Knife.fbx'], 'textures': []},
    # The *_Lodpack files hold every LOD in one file (they would draw on top of each other): skipped.
    {'dest': 'Props/Medical_Supplies', 'models': ['Props/Medical_Supplies/Models/*.fbx'], 'skip': ['_Lodpack'],
     'textures': ['Props/Medical_Supplies/Textures/Pbr_Tex_Sheet3']},
    {'dest': 'Props/Money', 'models': ['Props/Money/Models/Money_Usa.fbx'], 'textures': ['Props/Money/Textures']},
]

# Library set key (from the file names) -> tidy set name.
SET_NAMES = {
    'Door_1_W_4_K': 'Door_White', 'Hardware_2_K_W': 'Door_Hardware_White', 'Hardware_2_K_D': 'Door_Hardware_Dark',
    'Numbers_Op1_2_K': 'Door_Numbers_A', 'Numbers_Op2_2_K': 'Door_Numbers_B',
    'beige_wall_001': 'PH_Beige_Wall', 'dark_wooden_planks': 'PH_Dark_Wooden_Planks', 'laminate_floor_02': 'PH_Laminate_Floor',
    'Tex_Sheet3_Low_Tex_Sheet3': 'Medical_Supplies',
    'Money_Usa_Money_1_2_5_10': 'Money_Small_Bills', 'Money_Usa_Money_20_50_100': 'Money_Large_Bills',
    'Light_Switches_Light_Switches_White': 'Light_Switch_White', 'Light_Switches_Light_Switches_Grey': 'Light_Switch_Grey',
    'Light_Switches_Light_Switches_Steel': 'Light_Switch_Steel', 'Light_Switches_Light_Switches_Tan': 'Light_Switch_Tan',
    'Outlets_White': 'Outlet_White', 'Outlets_Metal': 'Outlet_Metal', 'Outlets': 'Outlet_Shared',
    'Wall_Blue': 'Wall_Blue', 'Wall_Brown': 'Wall_Brown', 'Wall_Green': 'Wall_Green',
}
# Sets that only ship some maps borrow the rest from another set (same surface, recoloured).
INHERIT = {'Wall_Blue': 'Wall_Default', 'Wall_Brown': 'Wall_Default', 'Wall_Green': 'Wall_Default',
           'Outlet_White': 'Outlet_Shared', 'Outlet_Metal': 'Outlet_Shared'}
# Map-only sets that are never a material of their own.
NOT_A_MATERIAL = {'Outlet_Shared'}

# Material name in the FBX -> set name, where the names don't match on their own. (model stem, material) wins
# over a bare material name.
MATERIAL_SETS = {
    'Door_Mat': 'Door_White', 'Hardware_Mat': 'Door_Hardware_Brass', 'Numbers_Mat': 'Door_Numbers_A',
    'TexSheet3': 'Medical_Supplies',
    'Money_1_2_5_10': 'Money_Small_Bills', 'Money_20_50_100': 'Money_Large_Bills',
    ('Cross', 'lambert1'): 'Cross', ('Holy_Bible', 'lambert1'): 'Holy_Bible',
    ('Light_Switches', 'lambert1'): 'Light_Switch_White',
    ('Outlet_Electrical', 'lambert1'): 'Outlet_White', ('Outlet_Gfi', 'lambert1'): 'Outlet_White',
}
# Materials with no texture set: hand-tuned flat PBR. Written to the pack of the first model that uses them.
FLAT = {
    'Steel_Blade': {'base': [0.62, 0.62, 0.64], 'metal': 1.0, 'rough': 0.28},
}
FLAT_MATERIALS = {
    ('Knife', 'DefaultMaterial'): 'Steel_Blade',
}
# Materials made from another set's maps with new colour / finish: the door hardware's "White" set paints the lever
# and rosettes flat white, so brass multiplies its albedo by a brass tint (the detail - keyholes, screws - stays)
# and drops its metal / roughness maps for polished metal. 'maps' = the source maps kept.
DERIVED = {'Door_Hardware_Brass': {'from': 'Door_Hardware_White', 'maps': ['albedo', 'normal', 'ao'],
                                   'base': [0.85, 0.64, 0.3], 'metal': 1.0, 'rough': 0.3}}

# Files whose units are off by a power of ten (no unit metadata, or wrong): extra import scale.
SCALE = {'Door_Op_1': 0.1, 'Door_Op_2': 0.1, 'Knife': 0.01}
# Kit files that stack every variant in one place: the nodes left out (importer excludeNodes). Each door keeps
# lock set 1 (lever handle + cylinder) with deadbolt 11 and their strike plates, the hanging (unhooked) chain and
# one house number.
DOOR_EXCLUDE = ([f'Lock_{i}' for i in range(2, 15) if i != 11] + [f'Strike_plate_{i}' for i in range(2, 15) if i != 11]
                + ['Chain_closed'] + [f'Number_{i}' for i in range(10) if i != 7])
EXCLUDE = {'Door_Op_1': DOOR_EXCLUDE, 'Door_Op_2': DOOR_EXCLUDE}
# Extra copies of a file, each leaving out more nodes: the door kit's leaf (to hinge) and frame (to fix in the wall).
# They share the whole door's pivot, so both dropped at one spot make the closed door.
# Interior: no peephole, house number, chain or deadbolt.
DOOR_INTERIOR = {'Leaf_Interior': ['Frame_group', 'Peephole', 'Numbers', 'Lock_11', 'Door_catch'],
                 'Frame_Interior': ['Door_group', 'Chain_open', 'Frame_catch', 'Strike_plate_11']}
SPLITS = {'Door_Op_1': {'Leaf': ['Frame_group'], 'Frame': ['Door_group'], **DOOR_INTERIOR},  # Door_Op_2's nodes are named otherwise
          # the switch kit is four switches side by side: one flat single rocker
          'Light_Switches': {'Single': ['Switch_Double_Classic', 'Switch_Double_Flat', 'Switch_Single_Classic']}}


def norm(s):
    return re.sub(r'[^a-z0-9]', '', s.lower())


def guid():
    while True:
        g = secrets.token_hex(8)
        if g != '0' * 16:
            return g


def find_blender():
    """The newest Blender under Program Files (by version number: 4.10 is newer than 4.2), else 'blender' on PATH."""
    import glob
    found = glob.glob(r'C:\Program Files\Blender Foundation\*\blender.exe')
    version = lambda p: [int(n) for n in re.findall(r'\d+', os.path.basename(os.path.dirname(p)))]
    return max(found, key=version) if found else 'blender'


# Blender runs a --python script and exits 0 even when the script raised; this makes an exception exit 1.
BLENDER_SCRIPT_ARGS = ['-b', '--factory-startup', '--python-exit-code', '1', '--python']


def glob_under(root, pattern):
    import glob
    return sorted(glob.glob(os.path.join(root, pattern.replace('/', os.sep))))


def read_json(path):
    with open(path, encoding='utf-8') as f:
        return json.load(f)


def copy_if_changed(src, dst):
    """Copies src over dst unless dst is already that file: same size and not older (copy2 keeps the time, so a
    same-size edit of src is newer and still copies)."""
    if (os.path.exists(dst) and os.path.getsize(dst) == os.path.getsize(src)
            and os.path.getmtime(dst) >= os.path.getmtime(src) - 2.0):
        return
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def write_json(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(data, f, indent=2, sort_keys=True)
        f.write('\n')


def standard_props(roughness, base=(1.0, 1.0, 1.0)):
    """A Standard (Lit) material's full property set with nothing mapped: the one copy every importer starts from."""
    return {'_AlbedoMap': '', '_AOMap': '', '_BaseColor': list(base), '_DoubleSided': False,
            '_EmissiveColor': [0.0, 0.0, 0.0], '_EmissiveMap': '', '_EmissiveStrength': 1.0, '_Metallic': 0.0,
            '_MetallicMap': '', '_MetallicRoughnessMap': '', '_NormalMap': '', '_Roughness': roughness,
            '_RoughnessMap': '', '_Triplanar': False, '_TriplanarScale': 1.0, '_ReflectionProbes': True}


def write_meta(path, rel_folder, kind, extra=None):
    """Writes path's .meta, keeping the guid of one already there."""
    meta_path = path + '.meta'
    old = read_json(meta_path) if os.path.exists(meta_path) else {}
    data = {'folder': rel_folder, 'guid': old.get('guid') or guid(), 'metaVersion': 1, 'type': kind}
    data.update(extra or {})
    write_json(meta_path, data)
    return data['guid']


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('repo')
    ap.add_argument('--library', '--raw', dest='library', default=os.environ.get('TARTARUS_ASSET_LIBRARY', DEFAULT_LIBRARY))
    args = ap.parse_args()
    repo, library = os.path.abspath(args.repo), os.path.abspath(args.library)
    assets = os.path.join(repo, 'project', 'assets')

    # 1. Texture sets.
    sets = {}  # name -> {'pack': dest, 'maps': {kind: abs src}}
    for pack in PACKS:
        for pattern in pack['textures']:
            for folder in glob_under(library, pattern):
                if not os.path.isdir(folder):
                    continue
                for f in sorted(os.listdir(folder)):
                    stem, ext = os.path.splitext(f)
                    if ext.lower() not in IMAGE_EXT:
                        continue
                    kind, key = classify(stem)
                    if kind is None:
                        sys.exit(f'import_model_library: no map type for {os.path.join(folder, f)}')
                    if kind == 'skip':
                        continue
                    name = SET_NAMES.get(key, key)
                    s = sets.setdefault(name, {'pack': pack['dest'], 'maps': {}})
                    if kind in s['maps'] and s['maps'][kind] != os.path.join(folder, f):
                        sys.exit(f'import_model_library: two {kind} maps for set {name}')
                    s['maps'][kind] = os.path.join(folder, f)

    # 2. Models. Bounds and material names are unknown (the engine no longer reports them): no pivot or remap is worked out.
    models = []  # {'pack', 'src', 'stem'}
    for pack in PACKS:
        for pattern in pack['models']:
            for src in glob_under(library, pattern):
                if any(s in os.path.basename(src) for s in pack.get('skip', [])):
                    continue
                models.append({'pack': pack['dest'], 'src': src, 'stem': os.path.splitext(os.path.basename(src))[0]})
    for m in models:
        m['scale'] = SCALE.get(m['stem'], 1.0)
        m['materials'] = []
    for m in list(models):
        for suffix, extra in SPLITS.get(m['stem'], {}).items():
            models.append(dict(m, stem=f'{m["stem"]}_{suffix}', split_of=m['stem'],
                               exclude=EXCLUDE.get(m['stem'], []) + extra))

    # 3. Material assignment.
    by_norm = {norm(n): n for n in sets if n not in NOT_A_MATERIAL}

    def set_for(stem, mat):
        for key in ((stem, mat), mat):
            if key in FLAT_MATERIALS:
                return 'flat', FLAT_MATERIALS[key]
            if key in MATERIAL_SETS:
                return 'set', MATERIAL_SETS[key]
        n = norm(mat)
        if n in by_norm:
            return 'set', by_norm[n]
        hits = [s for k, s in by_norm.items() if k.startswith(n) or (len(n) >= 6 and n in k)]
        if len(hits) == 1:
            return 'set', hits[0]
        hits = [s for s in hits if norm(s).startswith(n + 'clean')] or hits
        if len(hits) == 1:
            return 'set', hits[0]
        return None, hits

    used_sets, used_flat, unmapped = {}, {}, []
    for m in models:
        m['remap'] = {}
        for mat in m['materials']:
            kind, name = set_for(m['stem'], mat)
            if kind is None:
                unmapped.append(f'{m["stem"]}: {mat} (candidates {name})')
                continue
            if kind == 'set' and name not in sets and name not in DERIVED:
                unmapped.append(f'{m["stem"]}: {mat} -> missing set {name}')
                continue
            (used_sets if kind == 'set' else used_flat).setdefault(name, m['pack'])
            m['remap'][mat] = (kind, name)
    if unmapped:
        sys.exit('import_model_library: unmapped materials:\n  ' + '\n  '.join(unmapped))

    # 4. Copy textures + write their metas; write one .mat per set (every set, not only the used ones: the
    #    colour variants - walls, switches, outlets, door hardware - are there to swap in).
    def rel(p):
        return os.path.relpath(p, os.path.join(repo, 'project')).replace(os.sep, '/')

    tex_dest = {}  # (set, kind) -> project-relative path
    for name, s in sorted(sets.items()):
        folder = os.path.join(assets, *s['pack'].split('/'), 'Textures', name)
        for kind, src in s['maps'].items():
            dst = os.path.join(folder, os.path.basename(src))
            copy_if_changed(src, dst)
            linear = kind != 'albedo' and kind != 'emissive'
            write_meta(dst, rel(folder), 'texture', {'importer': {
                'anisoLevel': 8, 'compression': 1, 'filterMode': 2, 'generateMipmaps': True, 'isSRGB': not linear,
                'maxTextureSize': 2048, 'textureType': 1 if kind == 'normal' else 0, 'wrapMode': 0}})
            tex_dest[(name, kind)] = rel(dst)

    mat_paths = {}

    def write_mat(name, pack, props, queue=None, opacity=None):
        folder = os.path.join(assets, *pack.split('/'), 'Materials')
        path = os.path.join(folder, f'M_{name}.mat')
        data = {'factorsScaleMaps': True, 'matVersion': 2, 'name': f'M_{name}', 'properties': props,
                'shader': 'engine://Standard.shader'}
        if queue is not None:
            data['renderQueue'] = queue
        if opacity is not None:
            data['opacity'] = opacity
        write_json(path, data)
        write_meta(path, rel(folder), 'material')
        mat_paths[name] = rel(path)

    def props_base():
        p = standard_props(0.6)
        del p['_ReflectionProbes']   # library materials have always left probes at the engine default (off)
        return p

    slot = {'albedo': '_AlbedoMap', 'normal': '_NormalMap', 'metallic': '_MetallicMap', 'roughness': '_RoughnessMap',
            'ao': '_AOMap', 'emissive': '_EmissiveMap'}
    for name, s in sorted(sets.items()):
        if name in NOT_A_MATERIAL:
            continue
        p = props_base()
        kinds = {}
        if name in INHERIT:
            kinds.update({k: tex_dest[(INHERIT[name], k)] for k in sets[INHERIT[name]]['maps']})
        kinds.update({k: tex_dest[(name, k)] for k in s['maps']})
        for kind, path in kinds.items():
            p[slot[kind]] = path
        if 'metallic' in kinds:
            p['_Metallic'] = 1.0
        if 'roughness' in kinds:
            p['_Roughness'] = 1.0
        write_mat(name, s['pack'], p)
    for name, d in sorted(DERIVED.items()):
        if d['from'] not in sets:  # its source set isn't in the library (the Architecture packs left it)
            continue
        p = props_base()
        for kind in d['maps']:
            if kind in sets[d['from']]['maps']:
                p[slot[kind]] = tex_dest[(d['from'], kind)]
        p['_BaseColor'], p['_Metallic'], p['_Roughness'] = d['base'], d['metal'], d['rough']
        write_mat(name, sets[d['from']]['pack'], p)
    for name, pack in sorted(used_flat.items()):
        f = FLAT[name]
        p = props_base()
        p['_BaseColor'], p['_Metallic'], p['_Roughness'] = f['base'], f['metal'], f['rough']
        if 'emissive' in f:
            p['_EmissiveColor'], p['_EmissiveStrength'] = f['emissive'], f['strength']
        write_mat(name, pack, p, queue=2 if 'opacity' in f else None, opacity=f.get('opacity'))

    # 5. Models + metas.
    for m in models:
        folder = os.path.join(assets, *m['pack'].split('/'), 'Models')
        dst = os.path.join(folder, m['stem'] + os.path.splitext(m['src'])[1])
        copy_if_changed(m['src'], dst)
        old = read_json(dst + '.meta') if os.path.exists(dst + '.meta') else {}
        importer = {'globalScale': m['scale'], 'importAnimations': False, 'importNormals': True, 'importSkeleton': False,
                    'materialImportMode': 1, 'mergeByMaterial': True, 'optimizeGraph': True}
        if 'pivotOffset' in old.get('importer', {}):  # set by an earlier import (from bounds the engine reported then)
            importer['pivotOffset'] = old['importer']['pivotOffset']
        if m.get('exclude') or m['stem'] in EXCLUDE:
            importer['excludeNodes'] = m.get('exclude') or EXCLUDE[m['stem']]
        remap = {mat: mat_paths[name] for mat, (_, name) in m['remap'].items()} or old.get('materialRemap', {})
        m['guid'] = write_meta(dst, rel(folder), 'model', {'importer': importer, 'materialRemap': remap})
        m['path'] = rel(dst)

    print(f'import_model_library: {len(models)} models, {len(sets)} texture sets, {len(mat_paths)} materials')


if __name__ == '__main__':
    main()
