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
#   4. exports the merged model and writes its .fbx.meta (materialRemap: each slot's .mat).
# --preview renders Workbench checks (textured and flat-coloured: bind, walk, crouch, arms, the neck turns and tilts).
import bpy, bmesh, sys, os, math, json, secrets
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
        # the sleeves stop at the wrist joint, weighted as the skin under them (not riding the hand)
        'cuffs': {'end': 0.0, 'span': 0.12, 'radius': 0.09, 'blend': 0.05},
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


def scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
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
    for o in body_mesh:
        bpy.data.objects.remove(o, do_unlink=True)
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
    return arm, top, pieces, slots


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


def fit_cuffs(sleeve, skin, arm, spec):
    """The jacket's cuffs hang up to 5 cm past the wrist joint, skinned to the hand: as the wrist bends or the arm is seen
    down its length (first person) they ride up over the back of the hand, a mitt of leather round the grip. Draw each
    sleeve's end back so it stops spec['end'] from the wrist joint (the last spec['span'] of the sleeve compressed, its
    height over the skin kept), and give the part within spec['blend'] of the end the skin's own weights under it (the
    forearm's twist bones, the hand only where the skin itself bends), so it lies on the wrist instead of riding the hand."""
    mw = arm.matrix_world
    P = world_co(sleeve)
    SW = weights_of(skin)
    surf = Surface(skin)
    W = weights_of(sleeve)
    names = sorted(set(W) | set(SW))
    for n in names: W.setdefault(n, np.zeros(len(P)))
    moved = 0
    for side in 'lr':
        wrist = np.array(mw @ arm.data.bones['hand_' + side].head_local)
        elbow = np.array(mw @ arm.data.bones['lowerarm_' + side].head_local)
        ax = (wrist - elbow) / np.linalg.norm(wrist - elbow)
        t = (P - wrist) @ ax
        radial = P - wrist - np.outer(t, ax)
        r = np.linalg.norm(radial, axis=1)
        sel = np.nonzero((t > -spec['span']) & (t < 0.12) & (r < spec['radius']))[0]
        if not len(sel): continue
        tmax = t[sel].max()
        t0 = -spec['span']
        k = (spec['end'] - t0) / max(tmax - t0, 1e-6)
        for i in sel:
            if r[i] < 1e-6: continue
            u = radial[i] / r[i]
            # the skin's radius along this vertex's direction, where it is and where it goes
            def skin_r(tt):
                c = wrist + ax * tt
                hit = surf.bvh.ray_cast(Vector(c), Vector(u), spec['radius'])
                return hit[3] if hit[0] is not None else None
            tn = t0 + (t[i] - t0) * k
            ro, rn = skin_r(t[i]), skin_r(tn)
            rr = r[i] + (rn - ro) if ro is not None and rn is not None else r[i]
            P[i] = wrist + ax * tn + u * max(rr, 0.005)
            moved += 1
            b = smoothstep(spec['end'] - spec['blend'], spec['end'] - spec['blend'] * 0.4, tn)
            if b > 0:
                hit = surf.nearest(P[i])
                if hit is not None:
                    tri, bc = hit[2], hit[3]
                    for n in names:
                        sw = SW[n][tri] @ bc if n in SW else 0.0
                        W[n][i] = W[n][i] * (1 - b) + sw * b
        log('cuff %s: %d sleeve vertices, its end from %+.1f to %+.1f cm of the wrist joint' % (side, len(sel), tmax * 100, spec['end'] * 100))
    W = {n: w for n, w in W.items() if w.max() > 1e-3}
    set_weights(sleeve, W, MAX_INFLUENCES)
    inv = np.array(sleeve.matrix_world.inverted())
    sleeve.data.vertices.foreach_set('co', (P @ inv[:3, :3].T + inv[:3, 3]).ravel())
    sleeve.data.update()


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


if __name__ == '__main__':
    arm, top, pieces, slots = assemble()
    fit_cuffs(pieces['Jacket'], pieces['Wrist'], arm, KIT['cuffs'])
    fit_balaclava(pieces['Balaclava'], pieces['Head'], arm, KIT['balaclava_fit'], [pieces['Jacket']])
    strip_hair_under(pieces['Head'], pieces['Balaclava'], KIT['face_hair'])
    hide_under(pieces['Head'], [pieces['Balaclava'], pieces['Jacket']], KIT['head_keep'])
    if 'shoes_black' in KIT and '--no-textures' not in ARGV:
        os.makedirs(os.path.dirname(A(KIT['shoes_black']['out'])), exist_ok=True)
        cook_black_shoes(pieces['Shoes'], KIT['shoes_black'])
    if PREVIEW:
        sys.path.insert(0, HERE)
        import preview_quantum_kit as pv
        poses = arg('--poses')
        pv.render_all(arm, pieces, slots, os.path.abspath(PREVIEW), PROJECT, poses.split(',') if poses else None)
    if EXPORT:
        export(arm, top, pieces, slots, A(KIT['out']))
    if arg('--save-blend'):
        bpy.ops.wm.save_as_mainfile(filepath=os.path.abspath(arg('--save-blend')))
