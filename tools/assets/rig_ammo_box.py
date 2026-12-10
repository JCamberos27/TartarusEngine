# Volkov ammo box (the website's full carton with its rounds) -> a skinned glb the engine can open.
#   blender -b --factory-startup -P tools/assets/rig_ammo_box.py -- <box<id>_full.glb> <out.glb> [preview_dir]
# The source keeps the website's opening as glTF extras: every moving pivot (lid, tuck, dustT, dustB, tray) carries
# `keys` = [qx, qy, qz, qw, px, py, pz] * 61, its local pose (three.js / glTF space, y up) at t = i / 60 of the opening.
# Here each pivot becomes a bone (rest = the closed pose, identity orientation), every mesh is joined into one object
# weighted wholly to its part's bone, and the keys become one action, "Open" (61 frames at 60 fps = 1 s). Big box
# textures are halved (a 12 cm carton does not need 4K).
import bpy, sys, os, math
from mathutils import Vector, Quaternion, Matrix

a = sys.argv[sys.argv.index('--') + 1:]
SRC, OUT = a[0], a[1]
PREV = a[2] if len(a) > 2 else None
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=SRC)
sc = bpy.context.scene
sc.render.fps = 60

root = next(o for o in bpy.data.objects if o.type == 'EMPTY' and o.parent is None)
cid = root.name.replace('box', '')
PARTS = ['lid', 'tuck', 'dustT', 'dustB', 'tray']
piv = {p: bpy.data.objects[p + cid] for p in PARTS}
N = 60


def blender_q(k, i):
    qx, qy, qz, qw = k[i * 7:i * 7 + 4]
    return Quaternion((qw, qx, -qz, qy))          # three (x, y, z) -> Blender (x, -z, y)


def blender_v(k, i):
    px, py, pz = k[i * 7 + 4:i * 7 + 7]
    return Vector((px, -pz, py))


keys = {p: list(piv[p]['keys']) for p in PARTS}
for p in PARTS:
    assert len(keys[p]) == 7 * (N + 1), (p, len(keys[p]))
    # t = 0 is the closed pose the glb holds
    assert (blender_v(keys[p], 0) - piv[p].location).length < 1e-4, (p, blender_v(keys[p], 0), piv[p].location)

# Which part every mesh rides on: the nearest moving pivot above it, else the root (carton, loose rounds).
def part_of(o):
    q = o.parent
    while q is not None:
        for p in PARTS:
            if q == piv[p]: return p
        q = q.parent
    return 'root'

meshes = [o for o in bpy.data.objects if o.type == 'MESH']
owner = {o.name: part_of(o) for o in meshes}
world = {o.name: o.matrix_world.copy() for o in bpy.data.objects}

# Armature: bones at each pivot's closed world position, pointing +Y (identity rest orientation, so a bone's pose is
# its pivot's motion relative to the closed pose, in the parent's frame).
arm_data = bpy.data.armatures.new('rig' + cid)
arm = bpy.data.objects.new('rig' + cid, arm_data)
sc.collection.objects.link(arm)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='EDIT')
eb = arm_data.edit_bones
L = 0.01
b = eb.new('root'); b.head = (0, 0, 0); b.tail = (0, L, 0)
parent_of = {'lid': 'root', 'tuck': 'lid', 'dustT': 'root', 'dustB': 'root', 'tray': 'root'}
for p in PARTS:
    h = world[piv[p].name].translation
    b = eb.new(p); b.head = h; b.tail = h + Vector((0, L, 0)); b.roll = 0
    b.parent = eb[parent_of[p]]; b.use_connect = False
bpy.ops.object.mode_set(mode='OBJECT')

# The website's rounds are ~3k triangles each (30 or 50 to a box, the bulk of it): collapsed to ~15%, the size the
# engine can afford four boxes of in the Forest. Nothing else is touched.
DECIMATE = {'rnd': 0.15, 'loose': 0.15}
TRIS = [0, 0]


def tris(o):
    return sum(len(f.vertices) - 2 for f in o.data.polygons)


# Meshes: unparent keeping world, weight wholly to their bone, join into one skinned object.
for o in meshes:
    if o.data.users > 1: o.data = o.data.copy()
    TRIS[0] += tris(o)
    kind = ''.join(ch for ch in o.name if not ch.isdigit()).split('.')[0].rstrip('_')
    if kind in DECIMATE:
        bpy.context.view_layer.objects.active = o
        d = o.modifiers.new('Decimate', 'DECIMATE'); d.ratio = DECIMATE[kind]
        bpy.ops.object.select_all(action='DESELECT'); o.select_set(True)
        bpy.ops.object.modifier_apply(modifier=d.name)
    TRIS[1] += tris(o)
    o.parent = None
    o.matrix_world = world[o.name]
    vg = o.vertex_groups.new(name=owner[o.name])
    vg.add(range(len(o.data.vertices)), 1.0, 'REPLACE')
bpy.ops.object.select_all(action='DESELECT')
for o in meshes: o.select_set(True)
bpy.context.view_layer.objects.active = meshes[0]
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
bpy.ops.object.join()
body = bpy.context.view_layer.objects.active
body.name = 'AmmoBox' + cid
print(f'TRIS {cid}: {TRIS[0]} -> {TRIS[1]}')
body.parent = arm
mod = body.modifiers.new('Armature', 'ARMATURE'); mod.object = arm

# The opening as one action.
act = bpy.data.actions.new('Open')
arm.animation_data_create(); arm.animation_data.action = act
for p in PARTS:
    pb = arm.pose.bones[p]
    pb.rotation_mode = 'QUATERNION'
    q0, v0 = blender_q(keys[p], 0), blender_v(keys[p], 0)
    for i in range(N + 1):
        q, v = blender_q(keys[p], i), blender_v(keys[p], i)
        # pivot local = (v, q) in its parent's frame; rest = (v0, q0 = identity). Bone rest orientation is identity
        # and the parent's too, so the pose basis is: rotation q, location v - v0.
        pb.rotation_quaternion = q0.inverted() @ q
        pb.location = v - v0
        pb.keyframe_insert('rotation_quaternion', frame=i)
        pb.keyframe_insert('location', frame=i)
sc.frame_start, sc.frame_end = 0, N

# Clean up the old empties.
for o in list(bpy.data.objects):
    if o.type == 'EMPTY': bpy.data.objects.remove(o)

# Halve the 4K box textures.
for im in bpy.data.images:
    w, h = im.size
    if max(w, h) > 2048:
        im.scale(w // 2, h // 2)

if PREV:
    os.makedirs(PREV, exist_ok=True)
    sc.render.engine = 'BLENDER_EEVEE'; sc.render.resolution_x = 800; sc.render.resolution_y = 600
    w = bpy.data.worlds.new('w'); sc.world = w; w.use_nodes = True
    w.node_tree.nodes['Background'].inputs['Strength'].default_value = 1.0
    sun = bpy.data.objects.new('sun', bpy.data.lights.new('sun', 'SUN')); sun.data.energy = 3.5
    sun.rotation_euler = (0.9, 0.1, -0.7); sc.collection.objects.link(sun)
    cam = bpy.data.objects.new('cam', bpy.data.cameras.new('cam')); sc.collection.objects.link(cam); sc.camera = cam
    cam.data.lens = 60
    a_, e_ = math.radians(-125), math.radians(24)
    tgt = Vector((-0.03, 0, 0))
    cam.location = tgt + Vector((math.cos(a_) * math.cos(e_), math.sin(a_) * math.cos(e_), math.sin(e_))) * 0.42
    cam.rotation_euler = (tgt - cam.location).to_track_quat('-Z', 'Y').to_euler()
    for f in (0, 20, 40, 60):
        sc.frame_set(f)
        sc.render.filepath = os.path.join(PREV, f'{cid}_f{f:02d}.png')
        bpy.ops.render.render(write_still=True)
    bpy.data.objects.remove(cam); bpy.data.objects.remove(sun)
    sc.frame_set(0)

bpy.ops.export_scene.gltf(filepath=OUT, export_format='GLB', export_animations=True, export_skins=True,
                          export_image_format='AUTO', export_extras=False, export_force_sampling=True,
                          export_frame_range=True, export_anim_single_armature=True)
print('RIGGED', cid, 'verts', len(body.data.vertices), 'mats', [m.name for m in body.data.materials])
