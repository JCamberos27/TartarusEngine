# Preview renders and pose checks for build_quantum_kit.py (imported by it with --preview <dir>; not run on its own).
# Workbench renders of the kit on Quantum's armature in two looks: "look" (each slot's albedo, read from its .mat) and
# "check" (a flat colour per piece, so one layer showing through another reads at once). Bind pose front / side / back /
# three-quarter, posed frames (walk, heel strike, crouch, arms up / forward, the wrists), and close-ups of the neck in the
# neck pose set, the wrists and the ankles. Each pose also counts, per layer pair, the outer layer's vertices that the
# inner one pokes through (closest-surface signed distance), printed as [kit-check] lines.
import bpy, os, math, json
from mathutils import Vector, Matrix
from mathutils.bvhtree import BVHTree

# Each pose: (bone, axis, degrees), applied in order from the rest pose. World axes X / Y / Z (he faces -Y, his left is
# +X) or the bone's own (bX / bY / bZ).
POSES = {
    'bind': [],
    'walk': [('thigh_l', 'X', -32), ('calf_l', 'X', 12), ('foot_l', 'X', 10), ('thigh_r', 'X', 22), ('calf_r', 'X', 40),
             ('foot_r', 'X', -10), ('upperarm_l', 'X', 18), ('upperarm_r', 'X', -22), ('lowerarm_r', 'X', -20),
             ('spine_03', 'Z', -6), ('spine_05', 'Z', -6)],
    'heel_strike': [('thigh_l', 'X', -25), ('calf_l', 'X', 6), ('foot_l', 'X', -18), ('thigh_r', 'X', 15), ('calf_r', 'X', 28),
                    ('foot_r', 'X', 22)],
    'crouch': [('thigh_l', 'X', -85), ('thigh_r', 'X', -70), ('calf_l', 'X', 110), ('calf_r', 'X', 100),
               ('foot_l', 'X', -25), ('foot_r', 'X', -30), ('spine_01', 'X', 15), ('spine_03', 'X', 10)],
    'arms_up': [('clavicle_l', 'Y', -15), ('clavicle_r', 'Y', 15), ('upperarm_l', 'Y', -85), ('upperarm_r', 'Y', 85),
                ('lowerarm_l', 'Y', -30), ('lowerarm_r', 'Y', 30)],
    'arms_forward': [('upperarm_l', 'X', -75), ('upperarm_r', 'X', -75), ('upperarm_l', 'Z', -20), ('upperarm_r', 'Z', 20),
                     ('lowerarm_l', 'X', -35), ('lowerarm_r', 'X', -35)],
    # the pistol aimed: both arms out before the chest, the hands meeting (the cuffs right before the eyes)
    'ads_hands': [('upperarm_l', 'X', -62), ('upperarm_r', 'X', -62), ('upperarm_l', 'Z', -40), ('upperarm_r', 'Z', 40),
                  ('lowerarm_l', 'X', -8), ('lowerarm_r', 'X', -8), ('lowerarm_l', 'Z', -30), ('lowerarm_r', 'Z', 30)],
    'wrist_flex': [('hand_l', 'bZ', 45), ('hand_r', 'bZ', 45)],
    'wrist_pronate': [('lowerarm_twist_01_l', 'bY', 30), ('hand_l', 'bY', 60), ('lowerarm_twist_01_r', 'bY', -30), ('hand_r', 'bY', -60)],
    'neck_left': [('neck_01', 'Z', 25), ('neck_02', 'Z', 20), ('head', 'Z', 25)],
    'neck_right': [('neck_01', 'Z', -25), ('neck_02', 'Z', -20), ('head', 'Z', -25)],
    'tilt_left': [('neck_01', 'Y', -15), ('neck_02', 'Y', -10), ('head', 'Y', -15)],
    'tilt_right': [('neck_01', 'Y', 15), ('neck_02', 'Y', 10), ('head', 'Y', 15)],
    'look_down': [('neck_01', 'X', 15), ('neck_02', 'X', 10), ('head', 'X', 15)],
    'look_up': [('neck_01', 'X', -15), ('neck_02', 'X', -10), ('head', 'X', -15)],
    'turn_tilt_down': [('neck_01', 'Z', 25), ('neck_02', 'Z', 20), ('head', 'Z', 25), ('neck_01', 'X', 12), ('head', 'X', 12),
                       ('neck_02', 'Y', 10)],
}
# camera: name -> (location, look-at, ortho scale)
FULL = {'front': ((0, -6, 0.92), (0, 0, 0.92), 2.0), 'side': ((6, 0, 0.92), (0, 0, 0.92), 2.0),
        'back': ((0, 6, 0.92), (0, 0, 0.92), 2.0), 'threequarter': ((4.2, -4.2, 1.1), (0, 0, 0.92), 2.0)}
NECK = {'neck_front': ((0, -6, 1.55), (0, 0, 1.55), 0.5), 'neck_side': ((6, 0, 1.55), (0, 0, 1.55), 0.5),
        'neck_back': ((0, 6, 1.55), (0, 0, 1.55), 0.5), 'neck_34': ((4.2, -4.2, 1.62), (0, 0, 1.55), 0.5)}
WRIST = {'wrist_l': ((6, -3, 1.1), (0.45, -0.12, 1.05), 0.45), 'wrist_r': ((-6, -3, 1.1), (-0.45, -0.12, 1.05), 0.45)}
ANKLE = {'ankles_front': ((0, -6, 0.15), (0, 0, 0.15), 0.6), 'ankles_side': ((6, 0, 0.15), (0, 0, 0.15), 0.6),
         'ankles_back': ((0, 6, 0.15), (0, 0, 0.15), 0.6)}
SHOTS = {'bind': [FULL, NECK, WRIST, ANKLE], 'walk': [FULL, ANKLE], 'heel_strike': [ANKLE], 'crouch': [FULL, ANKLE],
         'arms_up': [FULL, WRIST], 'arms_forward': [FULL, WRIST], 'ads_hands': [FULL, WRIST], 'wrist_flex': [WRIST], 'wrist_pronate': [WRIST]}
for _p in ('neck_left', 'neck_right', 'tilt_left', 'tilt_right', 'look_down', 'look_up', 'turn_tilt_down'):
    SHOTS[_p] = [NECK]
CHECK = {'Head': (0.85, 0.62, 0.5), 'Wrist': (0.85, 0.62, 0.5), 'Balaclava': (0.15, 0.6, 0.2), 'Jacket': (0.2, 0.3, 0.85),
         'Tee': (0.95, 0.95, 0.95), 'Pants': (0.75, 0.2, 0.2), 'Shoes': (0.9, 0.75, 0.1)}
# (inner, outer, reach): the outer layer's vertices the inner one shows through (up to `reach` deep)
LAYERS = [('Head', 'Balaclava', 0.01), ('Balaclava', 'Tee', 0.01), ('Balaclava', 'Jacket', 0.01), ('Tee', 'Jacket', 0.01),
          ('Tee', 'Pants', 0.01), ('Pants', 'Jacket', 0.01), ('Wrist', 'Jacket', 0.01), ('Shoes', 'Pants', 0.05)]


def axis(c, pb=None):
    v = Vector({'X': (1, 0, 0), 'Y': (0, 1, 0), 'Z': (0, 0, 1)}[c[-1]])
    return (pb.matrix.to_3x3() @ v).normalized() if c.startswith('b') else v


def set_pose(arm, steps):
    for pb in arm.pose.bones:
        pb.matrix_basis = Matrix.Identity(4)
    bpy.context.view_layer.update()
    for bone, ax, deg in steps:
        pb = arm.pose.bones[bone]
        M = pb.matrix.copy()
        h = M.translation.copy()
        pb.matrix = Matrix.Translation(h) @ Matrix.Rotation(math.radians(deg), 4, axis(ax, pb)) @ Matrix.Translation(-h) @ M
        bpy.context.view_layer.update()


def albedo_of(project, mat_path):
    try:
        with open(os.path.join(project, *mat_path.split('/')), encoding='utf-8') as f:
            p = json.load(f).get('properties', {}).get('_AlbedoMap', '')
        return os.path.join(project, *p.split('/')) if p.startswith('assets/') else None
    except OSError:
        return None


def materials(project, slots, look, pieces):
    """slots: material name -> .mat path. pieces: piece name -> object (for the check colours)."""
    for name, o in pieces.items():
        for s in o.material_slots:
            m = s.material
            if m is None: continue
            if look == 'check':
                key = 'Tee' if 'TShirt' in m.name else name
                m.diffuse_color = CHECK.get(key, (0.4, 0.4, 0.4)) + (1.0,)
                continue
            path = albedo_of(project, slots.get(m.name, ''))
            if not path: continue
            m.use_nodes = True
            nt = m.node_tree
            tex = next((n for n in nt.nodes if n.type == 'TEX_IMAGE' and n.label == 'preview'), None)
            if tex is None:
                tex = nt.nodes.new('ShaderNodeTexImage'); tex.label = 'preview'
                tex.image = bpy.data.images.load(path, check_existing=True)
            nt.nodes.active = tex


def camera(sc, ortho=True):
    cam = sc.camera
    if cam is None:
        cam = bpy.data.objects.new('PreviewCam', bpy.data.cameras.new('PreviewCam'))
        sc.collection.objects.link(cam)
        sc.camera = cam
    cam.data.type = 'ORTHO' if ortho else 'PERSP'
    return cam


def shoot(sc, loc, at, scale, path, res):
    cam = camera(sc)
    cam.location = Vector(loc)
    cam.rotation_euler = (Vector(at) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    cam.data.ortho_scale = scale
    sc.render.resolution_x, sc.render.resolution_y = res
    sc.render.filepath = path
    bpy.ops.render.render(write_still=True)


def persp(sc, loc, at, lens, path, res=(800, 800)):
    cam = camera(sc, ortho=False)
    cam.data.lens = lens
    cam.location = Vector(loc)
    cam.rotation_euler = (Vector(at) - Vector(loc)).to_track_quat('-Z', 'Y').to_euler()
    sc.render.resolution_x, sc.render.resolution_y = res
    sc.render.filepath = path
    bpy.ops.render.render(write_still=True)
    cam.data.type = 'ORTHO'


def layer_meshes(pieces):
    dg = bpy.context.evaluated_depsgraph_get()
    out = {}
    for name, o in pieces.items():
        ev = o.evaluated_get(dg)
        me = ev.to_mesh()
        mw = o.matrix_world
        P = [mw @ v.co for v in me.vertices]
        mats = [m.name if m else '' for m in o.data.materials]
        polys = [(list(p.vertices), mats[p.material_index] if p.material_index < len(mats) else '') for p in me.polygons]
        ev.to_mesh_clear()
        if name == 'Jacket':   # the jacket mesh holds the tee too: split them
            for key, test in (('Tee', lambda m: 'TShirt' in m), ('Jacket', lambda m: 'TShirt' not in m)):
                fs = [f for f, m in polys if test(m)]
                out[key] = (P, fs, sorted({v for f in fs for v in f}))
        else:
            out[name] = (P, [f for f, _ in polys], list(range(len(P))))
    return out


def check_layers(pose, pieces):
    L = layer_meshes(pieces)
    total = 0
    for inner, outer, reach in LAYERS:
        if inner not in L or outer not in L or not L[inner][1]: continue
        Pi, Fi, _ = L[inner]
        bvh = BVHTree.FromPolygons(Pi, Fi, all_triangles=False)
        Po, _, Vo = L[outer]
        bad, worst = 0, 0.0
        for v in Vo:
            loc, nrm, idx, dist = bvh.find_nearest(Po[v], reach)
            if loc is None: continue
            sd = (Po[v] - loc).dot(nrm)
            if sd < -0.0005:
                bad += 1; worst = max(worst, -sd)
        total += bad
        print('[kit-check] %-15s %-9s through %-9s: %5d vertices, deepest %.1f mm' % (pose, inner, outer, bad, worst * 1000))
    return total


def render_all(arm, pieces, slots, outdir, project, poses=None):
    os.makedirs(outdir, exist_ok=True)
    sc = bpy.context.scene
    sc.render.engine = 'BLENDER_WORKBENCH'
    sh = sc.display.shading
    sh.light = 'STUDIO'
    sh.show_cavity = True
    sh.show_specular_highlight = False
    sc.render.film_transparent = False
    sc.world = sc.world or bpy.data.worlds.new('W')
    for look in ('check', 'look'):
        materials(project, slots, look, pieces)
        sh.color_type = 'MATERIAL' if look == 'check' else 'TEXTURE'
        for pose, steps in POSES.items():
            if poses and pose not in poses: continue
            set_pose(arm, steps)
            if look == 'check': check_layers(pose, pieces)
            moved = lambda bones: sum(((arm.matrix_world @ arm.pose.bones[b].head) - (arm.matrix_world @ arm.data.bones[b].head_local)
                                       for b in bones), Vector()) / len(bones)
            for group in SHOTS[pose]:
                for cam, (loc, at, scale) in group.items():
                    if group is ANKLE and pose != 'bind':
                        shift = moved(('foot_l', 'foot_r'))
                        loc, at, scale = Vector(loc) + shift, Vector(at) + shift, 0.9
                    if group is WRIST and pose != 'bind':
                        shift = moved(('hand' + cam[-2:],))
                        loc, at = Vector(loc) + shift, Vector(at) + shift
                    shoot(sc, loc, at, scale, os.path.join(outdir, '%s_%s_%s.png' % (look, pose, cam)),
                          (700, 1000) if group is FULL else (700, 700))
            if look == 'look' and pose in ('bind', 'walk', 'arms_forward', 'ads_hands'):
                # first person: from the eyes (7 cm over, 8 cm before the head joint, as PlayerBody) down each forearm,
                # and down at the shoes
                # (the head and balaclava hidden, as PlayerBody hides the head in first person)
                hidden = [pieces[k] for k in ('Head', 'Balaclava') if k in pieces]
                for o in hidden: o.hide_render = True
                mw = arm.matrix_world
                eye = mw @ arm.pose.bones['head'].head + Vector((0, -0.08, 0.07))
                for sfx in ('_l', '_r'):
                    persp(sc, eye, mw @ arm.pose.bones['hand' + sfx].head, 24, os.path.join(outdir, 'fp_%s%s.png' % (pose, sfx)))
                if pose == 'ads_hands':   # down the sights: between the hands
                    hands = (mw @ arm.pose.bones['hand_l'].head + mw @ arm.pose.bones['hand_r'].head) / 2
                    persp(sc, eye, hands, 30, os.path.join(outdir, 'fp_%s_sights.png' % pose))
                feet = (mw @ arm.pose.bones['ball_l'].head + mw @ arm.pose.bones['ball_r'].head) / 2
                persp(sc, eye, feet, 24, os.path.join(outdir, 'fp_%s_feet.png' % pose))
                for o in hidden: o.hide_render = False
    set_pose(arm, [])
