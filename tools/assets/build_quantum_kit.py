# The Quantum player dressed from Quantum's own modular clothes, merged into ONE skinned model on Quantum's skeleton
# (one bone palette, one skinning pass) that PlayerBody loads in place of Quantum_Body_Full.
#   blender -b --factory-startup -P tools/assets/build_quantum_kit.py -- [--kit <name>] [--project <dir>]
#                                                                         [--preview <dir>] [--no-export] [--save-blend <f>]
#
# A kit (KITS below) names the body parts that show (Quantum is modular: head, hands / wrist, torso, arms, legs, feet are
# separate meshes, so nothing is skinned under the clothes) and the clothes, each with the material its slots take. Every
# piece is already skinned to Quantum's skeleton in its rest pose; the build only:
#   1. imports them onto one armature (Quantum_Body_Full's: same nodes, frames, cm units, so the baked clips, helper bones
#      and PlayerBody's bone names bind as on the bare body) and checks each piece's skeleton matches it;
#   2. skins the balaclava (a static mesh in the pack) on the head and fits its neck to the kit's collar: face and scalp
#      rigid on the head, the neck tube drawn onto the skin and down inside the collar, its weights blending
#      head -> neck_02 -> neck_01 -> spine_05 to the rim (so the rim stays tucked under the collar when the head turns);
#   3. removes the head's skin under the balaclava (it can't poke through what isn't there; the eyes, lids, lashes and the
#      skin round the openings stay);
#   4. fits the jacket's sleeves: shortened to the wrist over the whole forearm (fit_cuffs), taken in to the bare body's
#      arm (fit_sleeves), their UVs solved again on the fitted shape so the leather's texels keep their shape and size
#      (resolve_sleeve_uvs; [kit-uv] / [kit-fit] report it, the build fails over KIT['sleeves']['aniso']);
#   5. exports the merged model and writes its .fbx.meta (materialRemap: each slot's .mat).
# --preview renders Workbench checks (textured and flat-coloured: bind, walk, crouch, arms, the pistol aimed, the neck turns
# and tilts). Run without -b and Blender's window shows each sleeve step and stays open on the result; --sleeves-only stops
# after the sleeves (tuning), --no-uv-check reports the texels without failing.
import bpy, bmesh, sys, os, math, json, secrets, time
import numpy as np
from mathutils import Vector, Matrix
from mathutils.bvhtree import BVHTree

ARGV = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
def arg(name, default=None):
    return ARGV[ARGV.index(name) + 1] if name in ARGV else default
HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.abspath(arg('--project', os.path.join(HERE, '..', '..', 'project')))
PREVIEW = arg('--preview')
EXPORT = '--no-export' not in ARGV
def A(p): return os.path.join(PROJECT, *p.split('/'))
Q = 'assets/Characters/Quantum/'
QM = Q + 'Models/'
QMAT = Q + 'Materials/'

# Slot materials: the body parts' own .meta remaps (read at build time), with the current player's eyes (dark brown, as
# Quantum_Body_Full.fbx.meta), then the kit's.
EYES = QMAT + 'Characters/Eyes/M_Eye_DarkBrown.mat'


def remap_of(model):
    with open(A(model) + '.meta', encoding='utf-8') as f:
        return json.load(f).get('materialRemap', {})


KITS = {
    # Black leather jacket over its grey tee, black classic (dress) pants, black classic (dress) shoes, the balaclava.
    'LeatherJacket': {
        'out': QM + 'Outfits/Quantum_LeatherJacket_Balaclava.fbx',
        'body': [QM + 'European/Quantum_Head.fbx', QM + 'European/Quantum_Wrist.fbx'],
        'clothes': [QM + 'Clothing/Male/Outerwear/SKM_Leather_Jacket.fbx', QM + 'Clothing/Male/Pants/SKM_Pants_Classic.fbx',
                    QM + 'Clothing/Male/Shoes/SKM_Shoes_Classic.fbx'],
        # piece names (the preview's layers) and slot renames: (piece, imported material) -> the name the export carries
        'names': {QM + 'European/Quantum_Head.fbx': 'Head', QM + 'European/Quantum_Wrist.fbx': 'Wrist',
                  QM + 'Clothing/Male/Outerwear/SKM_Leather_Jacket.fbx': 'Jacket',
                  QM + 'Clothing/Male/Pants/SKM_Pants_Classic.fbx': 'Pants',
                  QM + 'Clothing/Male/Shoes/SKM_Shoes_Classic.fbx': 'Shoes'},
        'rename': {('Shoes', 'MI_Pants_Classic_Black'): 'MI_Shoes_Classic_Black',
                   ('Jacket', 'MI_TShirt_Gray'): 'MI_TShirt_Black'},
        'materials': {
            'MI_Shoes_Classic_Black': QMAT + 'Clothing/Shoes/Shoes_Classic/M_Shoes_Classic_Black.mat',
            'MI_TShirt_Black': QMAT + 'Clothing/Tops/TShirt/M_TShirt_Black.mat',
            'MI_Leather_Jacket_Black': QMAT + 'Clothing/Outerwear/Jacket_Leather/M_Leather_Jacket_Black.mat',
            'MI_Pants_Classic_Black': QMAT + 'Clothing/Pants/Pants Classic/M_Pants_Classic_Black.mat',
        },
        # textures the kit cooks: the black shoes' albedo off the black pants' sheet they share
        'shoes_black': {'from': Q + 'Textures/Clothing/Pants/Pants Classic/T_Pants_Classic_Black_BaseColor.png',
                        'out': Q + 'Textures/Clothing/Shoes/Shoes_Classic/T_Shoes_Classic_Black_BaseColor.png',
                        'tint': (1.0, 0.985, 0.97)},
        'balaclava': QM + 'Clothing/Male/Balaclava/SM_Balaclava_Crime.fbx',
        # the balaclava's neck drawn onto the skin from hug_top (m, from the head joint) fully by hug_full, hug off it
        # head slots never cut under the balaclava (the eyes and what sits on them, the teeth)
        'head_keep': {'MI_EyeRefractive_Inst', 'MI_EyeRefractive_Inst_4', 'M_EyeOcclusion', 'MI_lacrimal_fluid_Inst',
                      'MI_lacrimal_fluid_Inst_6', 'M_Teeth'},
        # the sleeves stop at the wrist joint (shortened over the whole forearm from the elbow, `ease` of it easing in, so
        # the leather isn't squeezed into the last few cm), weighted as the forearm's skin under them (its twist bones:
        # the cuff rolls with the forearm, not bent and dragged by the hand); the last `hand_len` m takes `hand` of the hand
        # the hands' piece ends at the wrist joint, as the sleeves now do: the body's forearm skin grafted on under the
        # sleeve, `length` m up the arm, so no open cut shows inside the cuff; drawn in `inset` m over its first `taper` m
        # so it stays inside the sleeve as the forearm flexes
        'forearm': {'length': 0.10, 'inset': 0.012, 'taper': 0.03},
        'cuffs': {'end': 0.0, 'ease': 0.15, 'radius': 0.09, 'blend': 0.12, 'hand': 0.2, 'hand_len': 0.03, 'smooth': 8},
        # the sleeves taken in to the arm (Quantum_Body_Full's arm skin): each vertex's gap to the skin scaled so the sleeve's
        # median gap along the arm comes to `gap` (m: shoulder, elbow, mid-forearm, wrist - a little ease left at the cuff),
        # folds kept in proportion, never less than `min_gap`; ramped in from `ramp` (m from the shoulder joint) so the
        # armhole and body don't move; the move smoothed `smooth` times over the mesh (the hem and lining ride along).
        # From `uv_from` (m from the shoulder) down the sleeve's UVs are solved again on the fitted shape. `aniso` is the
        # most its leather's texels may stretch one way over the other (median per band, [kit-uv]; the pack's sleeve is
        # 1.02-1.07, the cuff squeezed into its last 12 cm was 1.4)
        'sleeves': {'gap': (0.007, 0.006, 0.0055, 0.008), 'min_gap': 0.002, 'k_min': 0.2, 'ramp': (0.08, 0.15),
                    'reach': 0.12, 'aniso': 1.2, 'uv_from': 0.06, 'smooth': 25},
        # the face hair under the balaclava (brows) goes; the lashes (cards at the eyes) stay
        'face_hair': {'hair': {'M_FaceHair_Master'}, 'eyes': {'MI_EyeRefractive_Inst', 'MI_EyeRefractive_Inst_4'},
                      'lash_reach': 0.01, 'cover_reach': 0.02},
        'balaclava_fit': {'hug_top': -0.01, 'hug_full': -0.05, 'hug': 0.003, 'under': 0.003, 'deepest': 0.006},
        'balaclava_mat': ('M_Balaclava_Crime', QMAT + 'Clothing/Balaclava/M_Balaclava_Crime_Black.mat'),
    },
}
KIT = KITS[arg('--kit', 'LeatherJacket')]
BODY = A(QM + 'European/Quantum_Body_Full.fbx')
MAX_INFLUENCES = 8   # src/Renderer/ModelVertex.h MAX_BONE_INFLUENCE
UV_NAME = 'DiffuseUV'  # the pack's UV map name; the engine reads the first UV layer


def log(*a):
    print('[kit]', *a, flush=True)


def import_fbx(path):
    before = set(bpy.data.objects)
    bpy.ops.import_scene.fbx(filepath=path)
    return [o for o in bpy.data.objects if o not in before]


def meshes_of(objs):
    return [o for o in objs if o.type == 'MESH']


def armature_of(objs):
    a = [o for o in objs if o.type == 'ARMATURE']
    return a[0] if a else None


def rest_globals(arm):
    return {b.name: (arm.matrix_world @ b.matrix_local) for b in arm.data.bones}


def adopt(objs, arm, ref, label):
    """Move a piece's meshes onto the main armature; check its skeleton's rest pose against the main one."""
    own = armature_of(objs)
    if own:
        mine = rest_globals(own)
        worst_t = worst_r = 0.0
        for n, m in mine.items():
            if n not in ref: continue
            r = ref[n]
            worst_t = max(worst_t, (m.translation - r.translation).length)
            q = m.to_quaternion().rotation_difference(r.to_quaternion())
            worst_r = max(worst_r, math.degrees(q.angle) if q.angle <= math.pi else math.degrees(2 * math.pi - q.angle))
        missing = [n for n in mine if n not in ref]
        log('%-28s bones %3d  rest vs body: %.2f mm, %.2f deg%s' % (label, len(mine), worst_t * 1000, worst_r,
                                                                     ('  NOT ON THE BODY: %s' % missing[:6]) if missing else ''))
    out = []
    for o in meshes_of(objs):
        mw = o.matrix_world.copy()
        o.parent = arm
        o.matrix_parent_inverse = arm.matrix_world.inverted()
        o.matrix_world = mw
        mods = [m for m in o.modifiers if m.type == 'ARMATURE']
        if not mods: mods = [o.modifiers.new('Armature', 'ARMATURE')]
        for m in mods: m.object = arm
        out.append(o)
    for o in objs:
        if o.type in ('ARMATURE', 'EMPTY') and o not in out:
            bpy.data.objects.remove(o, do_unlink=True)
    return out


UI = not bpy.app.background   # run with Blender's window open: the viewport shows each fit step


def reset():
    if not UI:
        bpy.ops.wm.read_factory_settings(use_empty=True)
        return
    # (reading the factory settings would replace the window the script runs in)
    for o in list(bpy.data.objects):
        bpy.data.objects.remove(o, do_unlink=True)
    for coll in (bpy.data.meshes, bpy.data.materials, bpy.data.armatures, bpy.data.cameras, bpy.data.lights,
                 bpy.data.images, bpy.data.actions):
        for d in list(coll):
            coll.remove(d)


def scene():
    reset()
    body_objs = import_fbx(BODY)
    arm = armature_of(body_objs)
    top = [o for o in body_objs if o.type == 'EMPTY' and o.parent is None]
    body_mesh = meshes_of(body_objs)
    ref = rest_globals(arm)
    log('armature', arm.name, len(arm.data.bones), 'bones; top', [t.name for t in top])
    parts = {}
    for p in KIT['body'] + KIT['clothes']:
        parts[p] = adopt(import_fbx(A(p)), arm, ref, os.path.basename(p))
        for o in parts[p]:
            log('   %-30s verts %6d mats %s' % (o.name, len(o.data.vertices), [m.name for m in o.data.materials if m]))
    bala = meshes_of(import_fbx(A(KIT['balaclava'])))
    for o in bala:
        log('balaclava %-24s verts %6d parent %s mats %s' % (o.name, len(o.data.vertices), o.parent.name if o.parent else None,
                                                             [m.name for m in o.data.materials if m]))
    return arm, top[0] if top else None, body_mesh, parts, bala


def canonical(name):
    """Blender's import suffix off: 'MI_Pants_Classic_Black.001' -> 'MI_Pants_Classic_Black'."""
    base, dot, tail = name.rpartition('.')
    return base if dot and tail.isdigit() else name


def assemble():
    """The kit's pieces, named, on the body's armature, each slot carrying the material name its .meta remap key is."""
    arm, top, body_mesh, parts, bala = scene()
    # the bare body stays (hidden, never exported) as the arm skin the sleeves are fitted to; build() removes it
    ref = max(body_mesh, key=lambda o: len(o.data.vertices))
    for o in body_mesh:
        if o is not ref: bpy.data.objects.remove(o, do_unlink=True)
    ref.name = 'RefBody'
    ref.hide_set(True); ref.hide_render = True
    pieces = {}
    for path, objs in parts.items():
        key = KIT['names'][path]
        assert len(objs) == 1, (path, [o.name for o in objs])
        o = objs[0]
        o.name = key
        pieces[key] = o
        for s in o.material_slots:
            if s.material is None: continue
            want = KIT['rename'].get((key, canonical(s.material.name)), canonical(s.material.name))
            m = bpy.data.materials.get(want)
            if m is None:
                m = s.material.copy(); m.name = want
            s.material = m
    assert len(bala) == 1
    b = bala[0]
    b.name = 'Balaclava'
    b.parent = arm
    b.matrix_parent_inverse = arm.matrix_world.inverted()
    pieces['Balaclava'] = b
    # one UV map name for every piece: the join merges UV layers by name, and a piece whose map is named differently (the
    # balaclava's 'map1' against the pack's 'DiffuseUV') would land in a second layer, its first-layer UVs all zero
    for o in pieces.values():
        uvs = o.data.uv_layers
        assert len(uvs) >= 1, o.name
        while len(uvs) > 1: uvs.remove(uvs[-1])
        uvs[0].name = UV_NAME
    slots = {}
    for p in KIT['body']:
        slots.update(remap_of(p))
    slots.update({k: EYES for k in slots if k.startswith('MI_EyeRefractive')})
    slots.update(KIT['materials'])
    slots[KIT['balaclava_mat'][0]] = KIT['balaclava_mat'][1]
    for o in pieces.values():
        for s in o.material_slots:
            if s.material and s.material.name not in slots:
                log('slot without a material: %s.%s' % (o.name, s.material.name))
    return arm, top, pieces, slots, ref


def uv_mask(o, size, dilate=4):
    """The object's UV islands rasterised into a size x size boolean mask (row 0 = the image's bottom, as Blender's)."""
    me = o.data
    me.calc_loop_triangles()
    uv = np.empty(len(me.loops) * 2); me.uv_layers.active.data.foreach_get('uv', uv); uv = uv.reshape(-1, 2) * size
    tl = np.empty(len(me.loop_triangles) * 3, np.int64); me.loop_triangles.foreach_get('loops', tl)
    T = uv[tl.reshape(-1, 3)]
    M = np.zeros((size, size), bool)
    for a, b, c in T:
        x0, y0 = np.floor(np.minimum(np.minimum(a, b), c)).astype(int) - 1
        x1, y1 = np.ceil(np.maximum(np.maximum(a, b), c)).astype(int) + 1
        x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, size), min(y1, size)
        if x1 <= x0 or y1 <= y0: continue
        X, Y = np.meshgrid(np.arange(x0, x1) + 0.5, np.arange(y0, y1) + 0.5)
        d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
        if abs(d) < 1e-12: continue
        l1 = ((b[1] - c[1]) * (X - c[0]) + (c[0] - b[0]) * (Y - c[1])) / d
        l2 = ((c[1] - a[1]) * (X - c[0]) + (a[0] - c[0]) * (Y - c[1])) / d
        M[y0:y1, x0:x1] |= (l1 >= -0.01) & (l2 >= -0.01) & (1 - l1 - l2 >= -0.01)
    for _ in range(dilate):   # over the islands' gutters, so mips don't bleed the brown back in
        M[1:] |= M[:-1].copy(); M[:-1] |= M[1:].copy(); M[:, 1:] |= M[:, :-1].copy(); M[:, :-1] |= M[:, 1:].copy()
    return M


def load_pixels(path):
    im = bpy.data.images.load(path, check_existing=False)
    w, h = im.size
    px = np.empty(w * h * 4, np.float32); im.pixels.foreach_get(px)
    bpy.data.images.remove(im)
    return px.reshape(h, w, 4)


def save_pixels(px, path):
    h, w = px.shape[:2]
    im = bpy.data.images.new(os.path.basename(path), w, h, alpha=True)
    im.pixels.foreach_set(px.astype(np.float32).ravel())
    im.filepath_raw = path
    im.file_format = 'PNG'
    im.save()
    bpy.data.images.remove(im)


def cook_black_shoes(shoes, spec):
    """The classic shoes share the classic pants' texture sheet, and in its black variant only the vamps are black (the
    quarters and heel counters stay brown). A black-leather albedo: the pants' black sheet with the shoe islands made
    neutral, the brown parts brought down to the vamps' brightness (the stitching, creases and wear kept)."""
    src = load_pixels(A(spec['from']))
    h, w = src.shape[:2]
    M = uv_mask(shoes, w)
    rgb = src[..., :3]   # Blender holds a PNG's pixels as stored (sRGB values)
    L = rgb @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    S = rgb.max(-1) - rgb.min(-1)
    brown = M & (S > 0.08)
    vamp = M & (S < 0.04) & (L > 0.03) & (L < 0.35)
    r = float(np.median(L[vamp]) / max(np.median(L[brown]), 1e-3))
    f = np.clip((S - 0.04) / 0.08, 0, 1)                 # how brown a texel is
    g = L * (1 - f + f * r)                              # brown parts down to the vamps' level
    tint = np.array(spec['tint'], np.float32)
    out = src.copy()
    out[..., :3] = np.where(M[..., None], g[..., None] * tint, rgb)
    save_pixels(out, A(spec['out']))
    log('black shoes: %d%% of the sheet is shoe, brown %.3f -> vamp %.3f (x%.2f), wrote %s' % (
        100 * M.mean(), np.median(L[brown]), np.median(L[vamp]), r, spec['out']))


def world_co(o):
    n = len(o.data.vertices)
    co = np.empty(n * 3); o.data.vertices.foreach_get('co', co)
    m = np.array(o.matrix_world)
    return co.reshape(n, 3) @ m[:3, :3].T + m[:3, 3]


def weights_of(o):
    """{group name: per-vertex weight array}."""
    names = {g.index: g.name for g in o.vertex_groups}
    W = {}
    for v in o.data.vertices:
        for g in v.groups:
            if g.weight > 0:
                W.setdefault(names[g.group], np.zeros(len(o.data.vertices)))[v.index] = g.weight
    return W


def set_weights(o, W, limit=4):
    """Replace o's groups with W (group -> per-vertex weights), keeping each vertex's `limit` strongest, normalised."""
    names = sorted(W)
    M = np.stack([W[n] for n in names], 1)
    if M.shape[1] > limit:
        cut = -np.sort(-M, 1)[:, limit - 1:limit]
        M = np.where(M >= cut, M, 0)
    M /= np.maximum(M.sum(1, keepdims=True), 1e-9)
    o.vertex_groups.clear()
    for j, n in enumerate(names):
        idx = np.nonzero(M[:, j] > 1e-4)[0]
        if not len(idx): continue
        g = o.vertex_groups.new(name=n)
        for i in idx: g.add([int(i)], float(M[i, j]), 'REPLACE')


class Surface:
    """Closest-point queries on a mesh in world space, with per-vertex data interpolated at the hit."""
    def __init__(self, o, faces=None):
        self.P = world_co(o)
        me = o.data
        me.calc_loop_triangles()
        tri = np.empty(len(me.loop_triangles) * 3, np.int64); me.loop_triangles.foreach_get('vertices', tri)
        tri = tri.reshape(-1, 3)
        if faces is not None:
            poly = np.empty(len(me.loop_triangles), np.int64); me.loop_triangles.foreach_get('polygon_index', poly)
            tri = tri[np.isin(poly, faces)]
        self.T = tri
        self.bvh = BVHTree.FromPolygons([Vector(p) for p in self.P], [tuple(t) for t in tri])

    def nearest(self, p, reach=1.0):
        loc, nrm, i, d = self.bvh.find_nearest(Vector(p), reach)
        if loc is None: return None
        a, b, c = (self.P[j] for j in self.T[i])
        v0, v1, v2 = b - a, c - a, np.array(loc) - a
        d00, d01, d11, d20, d21 = v0 @ v0, v0 @ v1, v1 @ v1, v2 @ v0, v2 @ v1
        den = d00 * d11 - d01 * d01 or 1e-12
        y = (d11 * d20 - d01 * d21) / den; z = (d00 * d21 - d01 * d20) / den
        return np.array(loc), np.array(nrm), self.T[i], np.clip(np.array([1 - y - z, y, z]), 0, 1), d


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


def fit_balaclava(bala, head, arm, spec, covers=()):
    """The balaclava is a shell over Quantum_Head (same extent): its weights are the head skin's under each vertex (the
    face and scalp rigid on 'head', the neck blending head -> neck_02 -> neck_01 -> spine_05 as the skin does), and its
    neck, from spec['hug_top'] down, is drawn onto the skin (spec['hug'] off it) so the collar lies over it. Where a cover
    (the jacket and tee: their collars) is over the neck, closer than that allows, the neck goes under it by spec['under']
    (down to spec['deepest'] inside the skin line: the head's skin there is cut away)."""
    skin = [i for i, m in enumerate(head.data.materials) if m and canonical(m.name) == 'MI_Quantum_Head']
    surf = Surface(head, [p.index for p in head.data.polygons if p.material_index in skin])
    HW = weights_of(head)
    P = world_co(bala)
    mw = arm.matrix_world
    z_head = (mw @ arm.data.bones['head'].head_local).z
    top, bottom = z_head + spec['hug_top'], z_head + spec['hug_full']
    cov = [Surface(c) for c in covers]
    W = {n: np.zeros(len(P)) for n in HW}
    moved = tucked = 0
    for i, p in enumerate(P):
        hit = surf.nearest(p)
        loc, nrm, tri, bc, d = hit
        for n, w in HW.items():
            W[n][i] = w[tri] @ bc
        t = smoothstep(top, bottom, p[2])   # 0 above the band, 1 below it
        if t > 0:
            off = spec['hug']
            for c in cov:   # the nearest collar out along the skin's normal
                hit = c.bvh.ray_cast(Vector(loc - nrm * 0.01), Vector(nrm), 0.04)
                if hit[0] is not None:
                    off = min(off, max(hit[3] - 0.01 - spec['under'], -spec['deepest']))
            if off < spec['hug']: tucked += 1
            if (p - loc) @ nrm > off:          # only ever drawn in, never pushed out
                P[i] = p + (loc + nrm * off - p) * t; moved += 1
    W = {n: w for n, w in W.items() if w.max() > 1e-3}
    set_weights(bala, W, MAX_INFLUENCES)
    inv = np.array(bala.matrix_world.inverted())
    local = P @ inv[:3, :3].T + inv[:3, 3]
    bala.data.vertices.foreach_set('co', local.ravel())
    bala.data.update()
    log('balaclava: weights from the head skin (%s), %d neck vertices drawn onto the skin, %d of them under a collar' % (
        ', '.join('%s %d' % (n, (w > 0.05).sum()) for n, w in sorted(W.items(), key=lambda kv: -kv[1].sum())[:6]), moved, tucked))
    m = bala.modifiers.new('Armature', 'ARMATURE'); m.object = arm


ARM_BONES = ('upperarm', 'lowerarm', 'wrist', 'hand', 'thumb', 'index', 'middle', 'ring', 'pinky')


def arm_weight(W, n, side):
    """Per vertex, its weight on side's arm (upper arm, forearm, their twists, the wrist helpers - wrist_inner/outer, which the cuffs' rim leans on - the hand and fingers)."""
    w = np.zeros(n)
    for name, g in W.items():
        if name.endswith('_' + side) and name.split('_')[0] in ARM_BONES: w += g
    return np.clip(w, 0, 1)


def arm_chain(arm, side):
    mw = arm.matrix_world
    return [np.array(mw @ arm.data.bones[b + '_' + side].head_local) for b in ('upperarm', 'lowerarm', 'hand')]


def on_chain(P, chain):
    """Each point's closest point on the shoulder-elbow-wrist polyline and its distance along it from the shoulder."""
    A, B, C = chain
    best_d = np.full(len(P), np.inf); c = np.zeros_like(P); s = np.zeros(len(P))
    s0 = 0.0
    for a, b in ((A, B), (B, C)):
        L = np.linalg.norm(b - a); ax = (b - a) / L
        x = np.clip((P - a) @ ax, 0, L)
        q = a + np.outer(x, ax)
        d = np.linalg.norm(P - q, axis=1)
        better = d < best_d
        best_d[better], c[better], s[better] = d[better], q[better], s0 + x[better]
        s0 += L
    return c, s


def fit_cuffs(sleeve, skin, arm, spec, ref):
    """The jacket's cuffs hang up to 5 cm past the wrist joint, skinned to the hand: as the wrist bends or the arm is seen
    down its length (first person) they ride up over the back of the hand. Each sleeve is shortened so it stops spec['end']
    from the wrist joint: every vertex from the elbow down slides back along the forearm, the shortening spread over the
    whole forearm (easing in over spec['ease'] of it from the elbow) so the leather's texels keep their shape (squeezed into
    the last 12 cm, the cuff's texture smeared 1.4:1).
    Skinning: the forearm's leather follows the forearm, as the arm's skin does (ref: the bare body), so the cuff rolls with
    the forearm's twist bones as the hand turns and does not bend with the hand: from spec['blend'] short of the end the
    sleeve takes the skin's weights under it with the hand and its wrist helpers taken out (the cuff dragged by the hand
    smears and crumples the leather round the gun's grip), and only its last spec['hand_len'] a spec['hand'] share of the
    hand, so the rim keeps round the wrist as it bends. The sleeve's distance from the arm is fit_sleeves'."""
    P = world_co(sleeve)
    SW = weights_of(ref)
    surf = skin_surface(ref, {'MI_Quantum_Arms', 'MI_Quantum_Body'})
    W = weights_of(sleeve)
    names = sorted(set(W) | set(SW))
    for n in names: W.setdefault(n, np.zeros(len(P)))
    e = spec['ease']
    off_hand = ('hand', 'wrist', 'thumb', 'index', 'middle', 'ring', 'pinky')
    moved = np.zeros(len(P), bool)
    for side in 'lr':
        _, elbow, wrist = arm_chain(arm, side)
        L = np.linalg.norm(wrist - elbow)
        ax = (wrist - elbow) / L
        t = (P - wrist) @ ax
        r = np.linalg.norm(P - wrist - np.outer(t, ax), axis=1)
        aw = arm_weight(W, len(P), side)
        sel = np.nonzero((t > -L) & (t < 0.12) & (r < spec['radius']) & (aw > 0.5))[0]
        if not len(sel): continue
        tmax = t[sel].max()
        d = tmax - spec['end']
        if d <= 0: continue
        x = (t[sel] + L) / (tmax + L)
        u = np.clip(x / e, 0, 1)
        S = np.where(x < e, e * (u ** 3 - u ** 4 / 2), x - e / 2) / (1 - e / 2)
        tn = t[sel] - d * S
        P[sel] += np.outer(tn - t[sel], ax)
        b = smoothstep(spec['end'] - spec['blend'], spec['end'] - spec['blend'] * 0.5, tn)
        hshare = spec['hand'] * smoothstep(spec['end'] - spec['hand_len'], spec['end'], tn)
        fore = [n for n in names if n.endswith('_' + side) and n.split('_')[0] not in off_hand]
        twist = 'lowerarm_twist_01_' + side
        hand = 'hand_' + side
        for i, bi, hi in zip(sel, b, hshare):
            if bi <= 0: continue
            hit = surf.nearest(P[i])
            if hit is None: continue
            tri, bc = hit[2], hit[3]
            new = {n: SW[n][tri] @ bc for n in fore if n in SW}
            tot = sum(new.values())
            if tot < 0.05: new, tot = {twist: 1.0}, 1.0
            new = {n: w / tot * (1 - hi) for n, w in new.items()}
            new[hand] = new.get(hand, 0.0) + hi
            for n in names:
                W[n][i] = W[n][i] * (1 - bi) + new.get(n, 0.0) * bi
        log('cuff %s: %d sleeve vertices, its end from %+.1f to %+.1f cm of the wrist joint, the forearm (%.1f cm) at x%.2f' % (
            side, len(sel), tmax * 100, spec['end'] * 100, L * 100, 1 - d / ((tmax + L) * (1 - e / 2))))
        moved[sel[b > 0]] = True
    # the weights smoothed over the mesh where they were set: the leather, its rolled rim and the lining turned in under
    # it (millimetres apart, each sampling the skin at its own spot) skin as one, so the hem doesn't open at the rim as
    # the hand bends
    E = np.empty(len(sleeve.data.edges) * 2, np.int64); sleeve.data.edges.foreach_get('vertices', E); E = E.reshape(-1, 2)
    deg = np.bincount(E.ravel(), minlength=len(P)).astype(float)
    M = np.stack([W[n] for n in names], 1)
    for _ in range(spec['smooth']):
        acc = np.zeros_like(M)
        np.add.at(acc, E[:, 0], M[E[:, 1]]); np.add.at(acc, E[:, 1], M[E[:, 0]])
        M = np.where(moved[:, None], 0.5 * M + 0.5 * acc / np.maximum(deg, 1)[:, None], M)
    M /= np.maximum(M.sum(1, keepdims=True), 1e-9)
    W = {n: M[:, j] for j, n in enumerate(names)}
    W = {n: w for n, w in W.items() if w.max() > 1e-3}
    set_weights(sleeve, W, MAX_INFLUENCES)
    inv = np.array(sleeve.matrix_world.inverted())
    sleeve.data.vertices.foreach_set('co', (P @ inv[:3, :3].T + inv[:3, 3]).ravel())
    sleeve.data.update()


def skin_surface(o, materials):
    keep = [i for i, m in enumerate(o.data.materials) if m and canonical(m.name) in materials]
    return Surface(o, [p.index for p in o.data.polygons if p.material_index in keep])


def fit_sleeves(sleeve, ref, wrist_skin, arm, spec):
    """Take the sleeves in to the arm. Each sleeve vertex (weighted to an arm) is measured from the arm's bone line (the
    shoulder-elbow-wrist polyline) out to the skin in its own direction (ref: the bare body's arm, and the hands' skin where
    it reaches), its gap g to the skin scaled by k = the gap wanted / the tightest gap of its band along the arm (its 10th
    percentile), so the sleeve closes on the arm with its folds kept in proportion; never under spec['min_gap'] (a soft max,
    so the vertices of one ring - the leather and the cuff's turned-in lining - keep their order). Ramped in from the
    shoulder (spec['ramp']) and by the vertex's arm weight, so the armhole and the body stay as they are. Taken in round the
    arm as the forearm is shortened along it (fit_cuffs), the leather's texels keep their shape (only slightly denser)."""
    P = world_co(sleeve)
    P_in = P.copy()
    W = weights_of(sleeve)
    surfs = [skin_surface(ref, {'MI_Quantum_Arms', 'MI_Quantum_Body'}), Surface(wrist_skin)]
    h = 0.001
    # the outer leather faces away from the arm; the cuff's turned-in lining (and any inner layer) faces it. Only the outer
    # layer is fitted; each inner vertex moves as the outer vertex nearest it, so the hem keeps its thickness (scaled each
    # along its own ray, the two layers crossed at the rim)
    me = sleeve.data
    N = np.empty(len(me.vertices) * 3); me.vertex_normals.foreach_get('vector', N)
    N = N.reshape(-1, 3) @ np.array(sleeve.matrix_world.to_3x3()).T
    inner_all = np.zeros(len(P), bool)
    moving = []
    for side in 'lr':
        chain = arm_chain(arm, side)
        L1, L2 = np.linalg.norm(chain[1] - chain[0]), np.linalg.norm(chain[2] - chain[1])
        aw = arm_weight(W, len(P), side)
        sel = np.nonzero(aw > 0.05)[0]
        c, s = on_chain(P[sel], chain)
        v = P[sel] - c
        r = np.linalg.norm(v, axis=1)
        u = v / np.maximum(r, 1e-9)[:, None]
        rs = np.full(len(sel), np.nan)
        for j in range(len(sel)):
            for sf in surfs:
                hit = sf.bvh.ray_cast(Vector(c[j]), Vector(u[j]), spec['reach'])
                if hit[0] is not None and not (hit[3] <= rs[j]): rs[j] = hit[3]
        ok = ~np.isnan(rs) & (r > 1e-6)
        g = np.where(ok, r - rs, 0.0)
        # the sleeve's gap along the arm (its median per 2 cm band, the sleeve's own vertices), smoothed
        edges = np.arange(0, L1 + L2 + 0.02, 0.02)
        mid, floor = [], []
        for a in edges:
            m = ok & (aw[sel] > 0.5) & (s >= a) & (s < a + 0.02)
            if m.sum() >= 8:
                mid.append(a + 0.01); floor.append(np.median(g[m]))
        mid, floor = np.array(mid), np.array(floor)
        floor = np.convolve(np.pad(floor, 1, mode='edge'), np.ones(3) / 3, mode='valid')
        fl = np.interp(s, mid, floor)
        target = np.interp(s, [0, L1, L1 + L2 * 0.5, L1 + L2], spec['gap'])
        k = np.clip(target / np.maximum(fl, 1e-4), spec['k_min'], 1.0)
        ramp = smoothstep(spec['ramp'][0], spec['ramp'][1], s) * smoothstep(0.05, 0.5, aw[sel]) * ok
        kg = k * g
        fit = spec['min_gap'] + h * np.logaddexp(0, (kg - spec['min_gap']) / h)
        gn = g + ramp * (fit - g)
        inner = np.einsum('ij,ij->i', N[sel], u) < 0
        moving.extend(sel[ramp > 0].tolist())
        inner_all[sel[inner]] = True
        P[sel] = np.where((ok & ~inner)[:, None], c + u * (rs + gn)[:, None], P[sel])
        for a in np.arange(0, L1 + L2, 0.04):
            m = ok & (aw[sel] > 0.5) & (s >= a) & (s < a + 0.04)
            if m.sum() < 8: continue
            print('[kit-fit] %s %-4s %4.0f-%2.0f cm  n %4d  gap mm before p10 %5.1f med %5.1f p90 %5.1f  after p10 %5.1f med %5.1f '
                  'p90 %5.1f  k %.2f' % (side, 'fore' if a >= L1 else 'up', a * 100, (a + 0.04) * 100, m.sum(),
                                        *np.percentile(g[m] * 1000, [10, 50, 90]), *np.percentile(gn[m] * 1000, [10, 50, 90]),
                                        np.median(k[m])), flush=True)
        lost = (~ok) & (s > spec['ramp'][0]) & (aw[sel] > 0.5)
        log('sleeve %s: %d vertices taken in (%d on the sleeve missed the skin)' % (side, int((ramp > 0).sum()), int(lost.sum())))
    # one smooth move for the leather and the lining under it: each moving vertex takes the outer vertices' moves around
    # it (Gaussian weighted, on the shape as it was), so the hem's two layers - millimetres apart - move as one and keep
    # their order and thickness; at the rim, where the leather rolls over into the lining, no vertex is told which it is
    from mathutils import kdtree
    sig = spec.get('field', 0.01)
    outer = np.nonzero(~inner_all & (np.linalg.norm(P - P_in, axis=1) > 0))[0]
    D0 = P - P_in
    kd = kdtree.KDTree(len(outer))
    for j, i in enumerate(outer): kd.insert(Vector(P_in[i]), j)
    kd.balance()
    D = np.zeros_like(P)
    for i in moving:
        near = kd.find_range(Vector(P_in[i]), 2.5 * sig)
        if not near:
            _, j, d = kd.find(Vector(P_in[i])); near = [(None, j, d)]
        js = np.array([n[1] for n in near]); ds = np.array([n[2] for n in near])
        w = np.exp(-(ds / sig) ** 2)
        D[i] = (w[:, None] * D0[outer[js]]).sum(0) / w.sum()
    log('sleeves: %d vertices (%d of them lining) moved as one field' % (len(moving), int(inner_all[moving].sum())))
    # the move smoothed over the mesh (each vertex towards its neighbours' mean, the vertices off the arm held), so
    # neighbours move together: the cuff's hem, its folds and its lining ride along as they were, no vertex pulled alone
    E = np.empty(len(me.edges) * 2, np.int64); me.edges.foreach_get('vertices', E); E = E.reshape(-1, 2)
    free = np.zeros(len(P), bool); free[moving] = True
    deg = np.bincount(E.ravel(), minlength=len(P)).astype(float)
    def smooth(D, n):
        for _ in range(n):
            acc = np.stack([np.bincount(E[:, 0], D[E[:, 1], c], len(P)) + np.bincount(E[:, 1], D[E[:, 0], c], len(P))
                            for c in range(3)], 1)
            avg = acc / np.maximum(deg, 1)[:, None]
            D = np.where(free[:, None], 0.5 * D + 0.5 * avg, D)
        return D
    D = smooth(D, spec['smooth'])
    P = P_in + D
    # nothing left under the hands' skin (their wrist reaches a few cm up the forearm): the leather at least min_gap out
    # of it, the lining half that. Each push is spread over the vertices round it (both layers, as the move above), so
    # the rim is lifted as a piece, not vertex by vertex
    wsurf = surfs[1]
    mv = np.array(moving)
    pushed = set()
    for it in range(8):
        push = {}
        for i in mv:
            hit = wsurf.bvh.find_nearest(Vector(P[i]), 0.02)
            if hit[0] is None: continue
            want = spec['min_gap'] * (0.5 if inner_all[i] else 1.0)
            sd = (Vector(P[i]) - hit[0]).dot(hit[1])
            if sd < want - 1e-5:
                push[i] = np.array(hit[1]) * (want - sd + 2e-4)
        if not push: break
        pushed |= set(push)
        ks = list(push)
        kdp = kdtree.KDTree(len(ks))
        for j, i in enumerate(ks): kdp.insert(Vector(P[i]), j)
        kdp.balance()
        pv_ = np.array([push[i] for i in ks]); pmax = np.linalg.norm(pv_, axis=1).max()
        for i in mv:
            near = kdp.find_range(Vector(P[i]), 2.5 * sig)
            if not near: continue
            js = np.array([n[1] for n in near]); ds = np.array([n[2] for n in near])
            w = np.exp(-(ds / sig) ** 2)
            d = (w[:, None] * pv_[js]).sum(0)
            ln = np.linalg.norm(d)
            if ln > pmax: d *= pmax / ln
            P[i] = P[i] + d
    log('sleeves: %d vertices under the hands\' skin, lifted with the rim round them (%d passes)' % (len(pushed), it + 1))
    inv = np.array(sleeve.matrix_world.inverted())
    sleeve.data.vertices.foreach_set('co', (P @ inv[:3, :3].T + inv[:3, 3]).ravel())
    sleeve.data.update()


def resolve_sleeve_uvs(sleeve, arm, spec, src_sigma):
    """Taken in round the arm and shortened along it, the sleeve's leather would carry its texels squeezed (more round
    the arm than along it at the cuff). Its UVs from spec['uv_from'] (m from the shoulder) down are solved again on the
    fitted shape (as rigid as possible, each triangle's texels the size its source had), the loops shared with the rest of their island pinned where they
    are, so the texture runs on unbroken from the shoulder and keeps its grain's shape and size. The cuff's own small
    islands (its turned-in lining, the hem) keep theirs."""
    P = world_co(sleeve)
    W = weights_of(sleeve)
    me = sleeve.data
    leather = {i for i, m in enumerate(me.materials) if m and 'TShirt' not in m.name}
    uvl = me.uv_layers[0].data
    UV = np.empty(len(me.loops) * 2); uvl.foreach_get('uv', UV); UV = UV.reshape(-1, 2)
    fsel = np.zeros(len(me.polygons), bool)
    for side in 'lr':
        aw = arm_weight(W, len(P), side)
        chain = arm_chain(arm, side)
        _, s = on_chain(P, chain)
        cand = {p.index for p in me.polygons if p.material_index in leather and all(aw[v] > 0.5 and s[v] >= spec['uv_from']
                                                                                    for v in p.vertices)}
        # the sleeve's main island among them (UV-connected), not the cuff's small ones
        bm = bmesh.new(); bm.from_mesh(me); bm.faces.ensure_lookup_table()
        lay = bm.loops.layers.uv[0]
        comp = {}
        for f0 in cand:
            if f0 in comp: continue
            comp[f0] = f0; stack = [bm.faces[f0]]
            while stack:
                f = stack.pop()
                for l in f.loops:
                    for l2 in l.edge.link_loops:
                        h = l2.face
                        if h.index in comp or h.index not in cand or h is f: continue
                        if (l[lay].uv - l2.link_loop_next[lay].uv).length < 1e-5 and \
                                (l.link_loop_next[lay].uv - l2[lay].uv).length < 1e-5:
                            comp[h.index] = f0; stack.append(h)
        sizes = {}
        for f, r in comp.items(): sizes[r] = sizes.get(r, 0) + 1
        fsel[list(comp)] = True
        bm.free()
        log('sleeve %s UVs: %d faces solved again (islands %s)' % (side, len(comp), sorted(sizes.values())[::-1][:6]))
    # pin: a selected face's loop whose UV is shared with a loop of an unselected face at the same vertex
    loop_face = np.empty(len(me.loops), np.int64)
    for p in me.polygons: loop_face[p.loop_start:p.loop_start + p.loop_total] = p.index
    lv = np.empty(len(me.loops), np.int64); me.loops.foreach_get('vertex_index', lv)
    out_uv = {}
    for li in np.nonzero(~fsel[loop_face])[0]:
        out_uv.setdefault(lv[li], []).append(UV[li])
    pin = np.zeros(len(me.loops), bool)
    for li in np.nonzero(fsel[loop_face])[0]:
        for u in out_uv.get(lv[li], ()):
            if abs(u[0] - UV[li][0]) < 1e-5 and abs(u[1] - UV[li][1]) < 1e-5:
                pin[li] = True; break
    before_mask = uv_mask_of(me, UV, fsel, 1024)
    T, U, fixed, flat, uid, loops = arap_uvs(me, P, UV, fsel, pin)
    _, sig = src_sigma
    sigma = sig[fsel_tris(me, fsel)]
    U = arap_solve(T, U, fixed, flat, sigma)
    UVn = UV.copy(); UVn[loops] = U[uid[loops]]
    me.uv_layers[0].data.foreach_set('uv', UVn.ravel())
    UV2 = np.empty(len(me.loops) * 2); me.uv_layers[0].data.foreach_get('uv', UV2); UV2 = UV2.reshape(-1, 2)
    moved_pins = np.abs(UV2[pin] - UV[pin]).max() if pin.any() else 0.0
    ls = np.nonzero(fsel[loop_face])[0]
    xy = np.clip((UV2[ls] * 1024).astype(int), 0, 1023)
    outside = 1 - before_mask[xy[:, 1], xy[:, 0]].mean()
    log('sleeve UVs: %d loops solved, %d pinned (moved %.1e), %.1f%% of them outside the sleeve\'s own texture area' % (
        len(ls), pin.sum(), moved_pins, outside * 100))


def arap_uvs(me, P, UV, fsel, pin, iters=12):
    """New UVs for the selected faces' loops: as-rigid-as-possible to the fitted shape, each triangle's texels the size
    its source had (sigma: UV units per m, from the source UVs and the source shape, `P0` via fsel's loop triangles at the
    time the UVs were laid), the pinned loops held. Starts from (and keeps the orientation of) the current UVs."""
    me.calc_loop_triangles()
    tl = np.empty(len(me.loop_triangles) * 3, np.int64); me.loop_triangles.foreach_get('loops', tl); tl = tl.reshape(-1, 3)
    tp = np.empty(len(me.loop_triangles), np.int64); me.loop_triangles.foreach_get('polygon_index', tp)
    lv = np.empty(len(me.loops), np.int64); me.loops.foreach_get('vertex_index', lv)
    tl = tl[fsel[tp]]
    # UV vertices: loops of one mesh vertex sharing one UV (inside the selection)
    loops = np.unique(tl)
    key = {}
    uid = np.full(len(me.loops), -1, np.int64)
    for li in loops:
        k = (lv[li], round(UV[li][0], 6), round(UV[li][1], 6))
        uid[li] = key.setdefault(k, len(key))
    n = len(key)
    T = uid[tl]
    U = np.zeros((n, 2)); U[uid[loops]] = UV[loops]
    fixed = np.zeros(n, bool); fixed[uid[loops[pin[loops]]]] = True
    # an island with nothing pinned (the cuff's lining, its hem) is held at the UV vertex nearest its middle
    lab = np.arange(n)
    while True:
        m = np.minimum(np.minimum(lab[T[:, 0]], lab[T[:, 1]]), lab[T[:, 2]])
        new = lab.copy()
        for c in range(3): np.minimum.at(new, T[:, c], m)
        new = new[new]
        if np.array_equal(new, lab): break
        lab = new
    for g in np.unique(lab):
        members = np.nonzero(lab == g)[0]
        if fixed[members].any(): continue
        c = U[members].mean(0)
        fixed[members[np.argmin(np.linalg.norm(U[members] - c, axis=1))]] = True
    X = P[lv[tl]]                                   # (t, 3, 3) the fitted shape
    e1, e2 = X[:, 1] - X[:, 0], X[:, 2] - X[:, 0]
    l1 = np.linalg.norm(e1, axis=1)
    a = np.einsum('ij,ij->i', e2, e1) / np.maximum(l1, 1e-12)
    b = np.linalg.norm(np.cross(e1, e2), axis=1) / np.maximum(l1, 1e-12)
    flat = np.stack([np.zeros((len(T), 2)), np.stack([l1, np.zeros_like(l1)], 1), np.stack([a, b], 1)], 1)  # (t, 3, 2)
    return T, U, fixed, flat, uid, loops


def arap_solve(T, U, fixed, flat, sigma, iters=30, cg=500):
    tgt = flat * sigma[:, None, None]
    area = 0.5 * np.abs(tgt[:, 1, 0] * tgt[:, 2, 1] - tgt[:, 2, 0] * tgt[:, 1, 1]) + 1e-12
    E = [(0, 1), (1, 2), (2, 0)]
    I = np.concatenate([T[:, i] for i, j in E]); J = np.concatenate([T[:, j] for i, j in E])
    w = np.tile(area, 3)
    n = len(U)
    deg = np.zeros(n); np.add.at(deg, I, w); np.add.at(deg, J, w)
    free = ~fixed
    def scatter(d):   # d (edges, 2) added at I, subtracted at J
        return np.stack([np.bincount(I, d[:, c], n) - np.bincount(J, d[:, c], n) for c in range(2)], 1)
    def L(x):   # sum over edges w (x_i - x_j) at i and its negative at j
        return scatter((x[I] - x[J]) * w[:, None])
    for it in range(iters):
        # local: each triangle's best rotation onto its current UVs (no reflection)
        Uc = U[T] - U[T].mean(1, keepdims=True)
        Tc = tgt - tgt.mean(1, keepdims=True)
        S = np.einsum('tki,tkj->tij', Tc, Uc)            # 2x2 per triangle
        u_, _, vt = np.linalg.svd(S)
        R = np.einsum('tij,tjk->tki', u_, vt)            # R maps target -> uv:  (V U^T)
        det = np.linalg.det(R)
        fix = det < 0
        if fix.any():
            vt[fix, 1] *= -1
            R = np.einsum('tij,tjk->tki', u_, vt)
        # global: L u = sum_e w R (t_i - t_j), pins held
        rhs = np.zeros_like(U)
        for k, (i, j) in enumerate(E):
            d = np.einsum('tij,tj->ti', R, tgt[:, i] - tgt[:, j]) * area[:, None]
            np.add.at(rhs, T[:, i], d); np.add.at(rhs, T[:, j], -d)
        x = U.copy()
        r = (rhs - L(x)); r[fixed] = 0
        Minv = 1.0 / np.maximum(deg, 1e-12)
        z = r * Minv[:, None]; p = z.copy(); rz = (r * z).sum(0)
        for _ in range(cg):
            Ap = L(p); Ap[fixed] = 0
            alpha = rz / np.maximum((p * Ap).sum(0), 1e-30)
            x += p * alpha; r -= Ap * alpha
            z = r * Minv[:, None]; rz2 = (r * z).sum(0)
            if np.all(rz2 < 1e-22): break
            p = z + p * (rz2 / np.maximum(rz, 1e-30)); rz = rz2
        U = x
    return U


def fsel_tris(me, fsel):
    me.calc_loop_triangles()
    tp = np.empty(len(me.loop_triangles), np.int64); me.loop_triangles.foreach_get('polygon_index', tp)
    return fsel[tp]


def source_sigma(o):
    """Per loop triangle, the source's texel density: UV units per m (sqrt of UV area over shape area)."""
    tv, S = uv_jacobians(o, world_co(o))
    return tv, 1.0 / np.sqrt(np.maximum(S[:, 0] * S[:, 1], 1e-24))


def uv_mask_of(me, UV, fsel, size, dilate=2):
    """The selected faces' UV footprint rasterised (as uv_mask), from loop UVs UV."""
    me.calc_loop_triangles()
    tl = np.empty(len(me.loop_triangles) * 3, np.int64); me.loop_triangles.foreach_get('loops', tl); tl = tl.reshape(-1, 3)
    tp = np.empty(len(me.loop_triangles), np.int64); me.loop_triangles.foreach_get('polygon_index', tp)
    T = UV[tl[fsel[tp]]] * size
    M = np.zeros((size, size), bool)
    for a, b, c in T:
        x0, y0 = np.floor(np.minimum(np.minimum(a, b), c)).astype(int) - 1
        x1, y1 = np.ceil(np.maximum(np.maximum(a, b), c)).astype(int) + 1
        x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, size), min(y1, size)
        if x1 <= x0 or y1 <= y0: continue
        X, Y = np.meshgrid(np.arange(x0, x1) + 0.5, np.arange(y0, y1) + 0.5)
        d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1])
        if abs(d) < 1e-12: continue
        l1 = ((b[1] - c[1]) * (X - c[0]) + (c[0] - b[0]) * (Y - c[1])) / d
        l2 = ((c[1] - a[1]) * (X - c[0]) + (a[0] - c[0]) * (Y - c[1])) / d
        M[y0:y1, x0:x1] |= (l1 >= -0.01) & (l2 >= -0.01) & (1 - l1 - l2 >= -0.01)
    for _ in range(dilate):
        M[1:] |= M[:-1].copy(); M[:-1] |= M[1:].copy(); M[:, 1:] |= M[:, :-1].copy(); M[:, :-1] |= M[:, 1:].copy()
    return M


def uv_jacobians(o, P):
    """Per triangle (o's loop triangles): its vertices and the singular values of its UV -> world map (m per UV unit)."""
    me = o.data
    me.calc_loop_triangles()
    tv = np.empty(len(me.loop_triangles) * 3, np.int64); me.loop_triangles.foreach_get('vertices', tv); tv = tv.reshape(-1, 3)
    tl = np.empty(len(me.loop_triangles) * 3, np.int64); me.loop_triangles.foreach_get('loops', tl); tl = tl.reshape(-1, 3)
    uv = np.empty(len(me.loops) * 2); me.uv_layers[0].data.foreach_get('uv', uv); uv = uv.reshape(-1, 2)
    e1, e2 = P[tv[:, 1]] - P[tv[:, 0]], P[tv[:, 2]] - P[tv[:, 0]]
    u1, u2 = uv[tl[:, 1]] - uv[tl[:, 0]], uv[tl[:, 2]] - uv[tl[:, 0]]
    D = u1[:, 0] * u2[:, 1] - u2[:, 0] * u1[:, 1]
    D = np.where(np.abs(D) < 1e-12, np.nan, D)
    J = np.stack([(e1 * u2[:, 1:] - e2 * u1[:, 1:]) / D[:, None], (e2 * u1[:, :1] - e1 * u2[:, :1]) / D[:, None]], 2)
    return tv, np.linalg.svd(np.nan_to_num(J), compute_uv=False)


def uv_report(sleeve, arm, src, limit):
    """[kit-uv]: per 3 cm band of each sleeve, the leather texels' anisotropy (how much more one way than the other: the
    source's and now) and their size against the source. Raises if a band's median anisotropy is over `limit`."""
    tv, S0 = src
    _, S1 = uv_jacobians(sleeve, world_co(sleeve))
    P = world_co(sleeve)
    W = weights_of(sleeve)
    mats = np.empty(len(sleeve.data.loop_triangles), np.int64); sleeve.data.loop_triangles.foreach_get('polygon_index', mats)
    pm = np.array([p.material_index for p in sleeve.data.polygons])[mats]
    leather = [i for i, m in enumerate(sleeve.data.materials) if m and 'TShirt' not in m.name]
    good = (S0[:, 1] > 1e-9) & (S1[:, 1] > 1e-9) & np.isin(pm, leather)
    a0, a1 = S0[:, 0] / np.maximum(S0[:, 1], 1e-12), S1[:, 0] / np.maximum(S1[:, 1], 1e-12)
    sc = np.sqrt(S1[:, 0] * S1[:, 1] / np.maximum(S0[:, 0] * S0[:, 1], 1e-24))
    worst = 0.0
    for side in 'lr':
        aw = arm_weight(W, len(P), side)
        tri = good & (aw[tv].min(1) > 0.5)
        chain = arm_chain(arm, side)
        _, s = on_chain(P[tv].mean(1), chain)
        L = np.linalg.norm(chain[1] - chain[0]) + np.linalg.norm(chain[2] - chain[1])
        for a in np.arange(0, L + 0.03, 0.03):
            m = tri & (s >= a) & (s < a + 0.03)
            if m.sum() < 10: continue
            med = np.median(a1[m]); worst = max(worst, med)
            print('[kit-uv] %s %4.0f-%2.0f cm  n %4d  aniso source %.2f now %.2f (p90 %.2f)  texel size x%.2f%s' % (
                side, a * 100, (a + 0.03) * 100, m.sum(), np.median(a0[m]), med, np.percentile(a1[m], 90),
                np.median(sc[m]), '  OVER' if med > limit else ''), flush=True)
    log('sleeve texels: worst band median anisotropy %.2f (limit %.2f)' % (worst, limit))
    assert worst <= limit or '--no-uv-check' in ARGV, 'the sleeve leather is stretched %.2f:1 (limit %.2f)' % (worst, limit)


def ui_step(label, focus=None, pause=1.0):
    """With Blender's window open: redraw the viewport (looking at `focus`, a world point) so each step shows."""
    if not UI: return
    log('[ui]', label)
    for win in bpy.context.window_manager.windows:
        for area in win.screen.areas:
            if area.type != 'VIEW_3D': continue
            sp = area.spaces.active
            sp.shading.type = 'SOLID'
            sp.shading.color_type = 'TEXTURE'
            sp.overlay.show_overlays = False
            if focus is not None:
                r3 = sp.region_3d
                r3.view_perspective = 'PERSP'
                r3.view_location = Vector(focus)
                r3.view_distance = 0.55
                r3.view_rotation = Vector((0.0, -1.0, 0.25)).to_track_quat('Z', 'Y')
    bpy.ops.wm.redraw_timer(type='DRAW_WIN_SWAP', iterations=1)
    time.sleep(pause)


def hide_under(o, covers, keep_materials, depth=0.0015, reach=0.03):
    """Delete o's faces the covers hide: every vertex at least `depth` behind a cover's surface (within `reach`). Faces of
    keep_materials (eyes, lashes, teeth...) always stay."""
    P = world_co(o)
    hidden = np.zeros(len(P), bool)
    for cover in covers:
        surf = Surface(cover)
        for i, p in enumerate(P):
            if hidden[i]: continue
            hit = surf.nearest(p, reach)
            if hit is None: continue
            hidden[i] = (p - hit[0]) @ hit[1] < -depth
    keep = {i for i, m in enumerate(o.data.materials) if m and canonical(m.name) in keep_materials}
    bm = bmesh.new(); bm.from_mesh(o.data)
    gone = [f for f in bm.faces if f.material_index not in keep and all(hidden[v.index] for v in f.verts)]
    n = len(bm.faces)
    bmesh.ops.delete(bm, geom=gone, context='FACES_ONLY')
    loose = [v for v in bm.verts if not v.link_faces]
    bmesh.ops.delete(bm, geom=loose, context='VERTS')
    bm.to_mesh(o.data); bm.free()
    log('%s: %d of %d faces hidden under %s removed' % (o.name, len(gone), n, ' / '.join(c.name for c in covers)))


def strip_hair_under(o, cover, spec):
    """The face hair cards (brows, lashes) stand off the skin, so the skin cut leaves the brows poking out through a
    balaclava's knit. Keep only the cards at the eyes (the lashes: centre within spec['lash_reach'] of an eyeball) and
    drop the rest under the cover (within spec['cover_reach'] of it)."""
    mats = [canonical(m.name) if m else '' for m in o.data.materials]
    hair = {i for i, m in enumerate(mats) if m in spec['hair']}
    eyes = {i for i, m in enumerate(mats) if m in spec['eyes']}
    P = world_co(o)
    eye_v = sorted({v for p in o.data.polygons if p.material_index in eyes for v in p.vertices})
    from mathutils import kdtree
    kd = kdtree.KDTree(len(eye_v))
    for j, v in enumerate(eye_v): kd.insert(Vector(P[v]), j)
    kd.balance()
    surf = Surface(cover)
    bm = bmesh.new(); bm.from_mesh(o.data)
    gone = []
    for f in bm.faces:
        if f.material_index not in hair: continue
        c = sum((Vector(P[v.index]) for v in f.verts), Vector()) / len(f.verts)
        if kd.find(c)[2] < spec['lash_reach']: continue
        if surf.bvh.find_nearest(c, spec['cover_reach'])[0] is not None: gone.append(f)
    n = sum(1 for f in bm.faces if f.material_index in hair)
    bmesh.ops.delete(bm, geom=gone, context='FACES_ONLY')
    bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')
    bm.to_mesh(o.data); bm.free()
    log('%s: %d of %d face-hair faces under %s removed (the lashes kept)' % (o.name, len(gone), n, cover.name))


def export(arm, top, pieces, slots, path):
    """One skinned mesh under a top Null like Quantum_Body_Full.fbx's (its skeleton exactly: nodes, frames, cm units), and
    its .fbx.meta (materialRemap: each slot's .mat; the guid kept across rebuilds)."""
    os.makedirs(os.path.dirname(path), exist_ok=True)
    name = os.path.splitext(os.path.basename(path))[0]
    for o in pieces.values():
        for m in list(o.modifiers):
            if m.type != 'ARMATURE': o.modifiers.remove(m)
    bpy.ops.object.select_all(action='DESELECT')
    objs = list(pieces.values())
    for o in objs: o.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]
    bpy.ops.object.join()
    mesh = bpy.context.view_layer.objects.active
    mw = mesh.matrix_world.copy()
    mesh.parent = top
    mesh.matrix_parent_inverse = top.matrix_world.inverted()
    mesh.matrix_world = mw
    top.name, mesh.name = 'SKM_' + name, 'SKM_' + name + '_Mesh'
    mesh.data.polygons.foreach_set('use_smooth', np.ones(len(mesh.data.polygons), bool))
    ng = [p.index for p in mesh.data.polygons if len(p.vertices) > 4]
    if ng:   # MikkTSpace wants triangles / quads
        bm = bmesh.new(); bm.from_mesh(mesh.data); bm.faces.ensure_lookup_table()
        bmesh.ops.triangulate(bm, faces=[bm.faces[i] for i in ng]); bm.to_mesh(mesh.data); bm.free()
    # at most MAX_INFLUENCES per vertex (src/Renderer/ModelVertex.h), normalised
    bpy.ops.object.select_all(action='DESELECT'); mesh.select_set(True); bpy.context.view_layer.objects.active = mesh
    bpy.ops.object.vertex_group_limit_total(group_select_mode='ALL', limit=MAX_INFLUENCES)
    bpy.ops.object.vertex_group_normalize_all(group_select_mode='ALL', lock_active=False)
    assert [l.name for l in mesh.data.uv_layers] == [UV_NAME], [l.name for l in mesh.data.uv_layers]
    used = [canonical(m.name) for m in mesh.data.materials if m]
    for m in mesh.data.materials:
        if m: m.name = canonical(m.name)
    missing = [m for m in used if m not in slots]
    assert not missing, 'slots without a material: %s' % missing
    bpy.ops.object.select_all(action='DESELECT')
    for o in (arm, top, mesh): o.select_set(True)
    bpy.context.view_layer.objects.active = arm
    bpy.ops.export_scene.fbx(filepath=path, use_selection=True, object_types={'EMPTY', 'ARMATURE', 'MESH'},
                             add_leaf_bones=False, primary_bone_axis='Y', secondary_bone_axis='X',
                             armature_nodetype='ROOT', bake_anim=False, axis_forward='Y', axis_up='Z',
                             apply_scale_options='FBX_SCALE_NONE', apply_unit_scale=True, global_scale=1.0,
                             use_mesh_modifiers=False, mesh_smooth_type='FACE', use_tspace=True, path_mode='STRIP',
                             embed_textures=False, use_armature_deform_only=False)
    tris = sum(len(p.vertices) - 2 for p in mesh.data.polygons)
    log('exported %s: %d vertices, %d triangles, %d slots, %d bytes' % (path, len(mesh.data.vertices), tris, len(used),
                                                                       os.path.getsize(path)))
    meta = path + '.meta'
    guid = None
    if os.path.exists(meta):
        with open(meta, encoding='utf-8') as f: guid = json.load(f).get('guid')
    rel = os.path.relpath(os.path.dirname(path), PROJECT).replace(os.sep, '/')
    out = {'folder': rel, 'guid': guid or secrets.token_hex(8), 'importer': {'rootNodeInModelSpace': True},
           'materialRemap': {m: slots[m] for m in sorted(set(used))}, 'metaVersion': 1, 'type': 'model'}
    with open(meta, 'w', encoding='utf-8', newline='\r\n') as f:
        f.write(json.dumps(out, indent=2) + '\n')
    return mesh


def graft_forearm(hands, ref, arm, spec):
    """The hands' piece is cut from the body at the wrist joint, where the sleeves now end: with the wrist bent, or seen
    from above in first person, its open cut shows inside the cuff. The body's own forearm skin (ref, MI_Quantum_Arms) is
    grafted on from the cut up to spec['length'] m along the forearm, under the sleeve: the piece is a cut of that same mesh
    (its vertices on the body's), so the graft welds at the cut with the body's UVs, weights and shading normals and the
    skin runs on unbroken into the sleeve."""
    from mathutils import kdtree
    R, RW = world_co(ref), weights_of(ref)
    rme = ref.data
    arms = {i for i, m in enumerate(rme.materials) if m and canonical(m.name) == 'MI_Quantum_Arms'}
    hme = hands.data
    P = world_co(hands)
    kv = kdtree.KDTree(len(P))
    for i, q in enumerate(P): kv.insert(Vector(q), i)
    kv.balance()
    hc = np.array([P[list(f.vertices)].mean(0) for f in hme.polygons])
    kf = kdtree.KDTree(len(hc))
    for i, q in enumerate(hc): kf.insert(Vector(q), i)
    kf.balance()
    rpoly = list(rme.polygons)
    pick = []
    for side in 'lr':
        _, elbow, wrist = arm_chain(arm, side)
        L = np.linalg.norm(wrist - elbow); ax = (wrist - elbow) / L
        t = (R - wrist) @ ax
        r = np.linalg.norm(R - wrist - np.outer(t, ax), axis=1)
        aw = arm_weight(RW, len(R), side)
        for f in rpoly:
            if f.material_index not in arms: continue
            vs = list(f.vertices)
            if t[vs].min() < -spec['length'] or t[vs].max() > 0.02 or r[vs].max() > 0.09 or aw[vs].min() < 0.5: continue
            if kf.find(Vector(R[vs].mean(0)))[2] < 1e-5: continue      # in the piece already
            pick.append(f.index)
    # the body's shading normals (its corner normals) for the new corners, the piece's own for its old ones
    rN = np.empty(len(rme.loops) * 3); rme.corner_normals.foreach_get('vector', rN); rN = rN.reshape(-1, 3)
    hN = np.empty(len(hme.loops) * 3); hme.corner_normals.foreach_get('vector', hN); hN = hN.reshape(-1, 3)
    rot_r = np.array(ref.matrix_world.to_3x3()); inv_h = np.array(hands.matrix_world.inverted())
    rUV = np.empty(len(rme.loops) * 2); rme.uv_layers[0].data.foreach_get('uv', rUV); rUV = rUV.reshape(-1, 2)
    bm = bmesh.new(); bm.from_mesh(hme)
    orig = list(bm.verts)
    uvl = bm.loops.layers.uv[0]
    vmap, new_src, welded = {}, [], 0
    def vert(j):
        nonlocal welded
        if j in vmap: return vmap[j]
        _, i, d = kv.find(Vector(R[j]))
        if d < 1e-5:
            v = orig[i]; welded += 1
        else:
            v = bm.verts.new(Vector(inv_h[:3, :3] @ R[j] + inv_h[:3, 3])); new_src.append(j)
        vmap[j] = v
        return v
    new_loop_n = []
    made = 0
    for fi in pick:
        f = rpoly[fi]
        try:
            nf = bm.faces.new([vert(j) for j in f.vertices])
        except ValueError:
            continue
        nf.material_index = 0; nf.smooth = True; made += 1
        for k, l in enumerate(nf.loops):
            li = f.loop_start + k
            l[uvl].uv = rUV[li]
            n = inv_h[:3, :3] @ (rot_r @ rN[li])     # (rotation only: both objects unscaled)
            new_loop_n.append(n / max(np.linalg.norm(n), 1e-9))
    n_old_v = len(hme.vertices)
    W = weights_of(hands)
    bm.to_mesh(hme); bm.free()
    nv = len(hme.vertices)
    for n in list(W): W[n] = np.concatenate([W[n], np.zeros(nv - n_old_v)])
    for k, j in enumerate(new_src):
        for n, w in RW.items():
            if w[j] > 1e-4: W.setdefault(n, np.zeros(nv))[n_old_v + k] = w[j]
    set_weights(hands, W, MAX_INFLUENCES)
    # under the sleeve the graft only has to close the cut: full size at the wrist, where it meets the hand, then drawn in
    # towards the bone by spec['inset'] over spec['taper'] m, so the forearm's skin (bulged by its corrective bones as the
    # arm bends and twists) stays inside the fitted sleeve
    co = np.empty(nv * 3); hme.vertices.foreach_get('co', co); co = co.reshape(-1, 3)
    mw = np.array(hands.matrix_world)
    Q = co[n_old_v:] @ mw[:3, :3].T + mw[:3, 3]
    for side in 'lr':
        chain = arm_chain(arm, side)
        ax = (chain[2] - chain[1]) / np.linalg.norm(chain[2] - chain[1])
        mine = arm_weight({n: w[n_old_v:] for n, w in W.items()}, len(Q), side) > 0.5
        if not mine.any(): continue
        c, _ = on_chain(Q[mine], chain)
        t = (Q[mine] - chain[2]) @ ax
        u = Q[mine] - c; r = np.linalg.norm(u, axis=1)
        inset = np.minimum(spec['inset'] * smoothstep(0.005, 0.005 + spec['taper'], -t), 0.5 * r)
        Q[mine] -= u / np.maximum(r, 1e-9)[:, None] * inset[:, None]
    co[n_old_v:] = Q @ inv_h[:3, :3].T + inv_h[:3, 3]
    hme.vertices.foreach_set('co', co.ravel())
    hme.normals_split_custom_set(np.concatenate([hN, np.array(new_loop_n)]).tolist())
    hme.update()
    log('hands: %d faces of the body\'s forearm grafted on (%.0f cm up the arm), %d vertices welded at the cut, %d new' % (
        made, spec['length'] * 100, welded, len(new_src)))


def build_rest(arm, top, pieces, slots, ref, jacket):
    graft_forearm(pieces['Wrist'], ref, arm, KIT['forearm'])
    bpy.data.objects.remove(ref, do_unlink=True)
    fit_balaclava(pieces['Balaclava'], pieces['Head'], arm, KIT['balaclava_fit'], [jacket])
    strip_hair_under(pieces['Head'], pieces['Balaclava'], KIT['face_hair'])
    hide_under(pieces['Head'], [pieces['Balaclava'], jacket], KIT['head_keep'])
    ui_step('the kit fitted', None, 0.5)
    if 'shoes_black' in KIT and '--no-textures' not in ARGV:
        os.makedirs(os.path.dirname(A(KIT['shoes_black']['out'])), exist_ok=True)
        cook_black_shoes(pieces['Shoes'], KIT['shoes_black'])
    if PREVIEW:
        sys.path.insert(0, HERE)
        import preview_quantum_kit as pv
        poses = arg('--poses')
        pv.render_all(arm, pieces, slots, os.path.abspath(PREVIEW), PROJECT, poses.split(',') if poses else None)
        if UI: pv.materials(PROJECT, slots, 'look', pieces)
    if EXPORT:
        export(arm, top, pieces, slots, A(KIT['out']))
    if arg('--save-blend'):
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(arg('--save-blend')))


if __name__ == '__main__':
    arm, top, pieces, slots, ref = assemble()
    jacket = pieces['Jacket']
    if UI:   # the albedos on, as the preview's "look", so the viewport shows the leather
        sys.path.insert(0, HERE)
        import preview_quantum_kit as pv
        pv.materials(PROJECT, slots, 'look', pieces)
    wrist_l = arm_chain(arm, 'l')[2]
    ui_step('the jacket as the pack has it', wrist_l + np.array([0, 0, 0.02]), 2.0)
    src_uv = uv_jacobians(jacket, world_co(jacket))
    src_sigma = source_sigma(jacket)
    fit_cuffs(jacket, pieces['Wrist'], arm, KIT['cuffs'], ref)
    ui_step('the cuffs at the wrist (the forearm shortened)', wrist_l + np.array([0, 0, 0.02]), 2.0)
    fit_sleeves(jacket, ref, pieces['Wrist'], arm, KIT['sleeves'])
    ui_step('the sleeves taken in to the arm', wrist_l + np.array([0, 0, 0.02]), 2.0)
    resolve_sleeve_uvs(jacket, arm, KIT['sleeves'], src_sigma)
    ui_step('the sleeve UVs solved on the fitted shape', wrist_l + np.array([0, 0, 0.02]), 2.0)
    uv_report(jacket, arm, src_uv, KIT['sleeves']['aniso'])
    if '--sleeves-only' in ARGV:   # tuning the sleeves: stop here, Blender left open on them
        ui_step('done (sleeves only)', wrist_l + np.array([0, 0, 0.02]), 0)
    else:
        build_rest(arm, top, pieces, slots, ref, jacket)
        ui_step('done', wrist_l + np.array([0, 0, 0.02]), 0)
