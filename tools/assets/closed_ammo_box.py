# Volkov ammo box, shut: the website's full carton (the same source as rig_ammo_box.py) without what a closed box
# hides - the tray, its rounds and the two loose rounds - as one static mesh in the closed pose. The game's boxes on
# shelves and counters; the opening one (rig_ammo_box.py) is for inspecting later.
#   blender -b --factory-startup -P tools/assets/closed_ammo_box.py -- <box<id>_full.glb> <out.glb> [preview.png]
import bpy, sys, math
from mathutils import Vector

a = sys.argv[sys.argv.index('--') + 1:]
SRC, OUT = a[0], a[1]
PREV = a[2] if len(a) > 2 else None
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.gltf(filepath=SRC)
sc = bpy.context.scene

root = next(o for o in bpy.data.objects if o.type == 'EMPTY' and o.parent is None)
cid = root.name.replace('box', '')
tray = bpy.data.objects['tray' + cid]


def under(o, p):
    while o is not None:
        if o == p: return True
        o = o.parent
    return False


def tris(objs):
    return sum(len(f.vertices) - 2 for o in objs for f in o.data.polygons)


meshes = [o for o in bpy.data.objects if o.type == 'MESH']
before = tris(meshes)
gone = [o for o in meshes if under(o, tray) or o.name.startswith('loose')]
for o in gone: bpy.data.objects.remove(o)
keep = [o for o in bpy.data.objects if o.type == 'MESH']

# One static mesh in the closed pose: world transforms applied, the pivots and their keys dropped.
world = {o.name: o.matrix_world.copy() for o in keep}
for o in keep:
    if o.data.users > 1: o.data = o.data.copy()
    o.parent = None
    o.matrix_world = world[o.name]
bpy.ops.object.select_all(action='DESELECT')
for o in keep: o.select_set(True)
bpy.context.view_layer.objects.active = keep[0]
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
bpy.ops.object.join()
body = bpy.context.view_layer.objects.active
body.name = 'AmmoBox' + cid + '_Closed'
for o in list(bpy.data.objects):
    if o.type == 'EMPTY': bpy.data.objects.remove(o)
bpy.data.orphans_purge(do_local_ids=True, do_linked_ids=True, do_recursive=True)

# Halve the 4K box textures (a 12 cm carton does not need 4K).
for im in bpy.data.images:
    w, h = im.size
    if max(w, h) > 2048: im.scale(w // 2, h // 2)

print(f'CLOSED {cid}: tris {before} -> {tris([body])}, verts {len(body.data.vertices)}, '
      f'mats {[m.name for m in body.data.materials]}, images {[i.name for i in bpy.data.images]}')

if PREV:
    sc.render.engine = 'BLENDER_EEVEE'; sc.render.resolution_x = 800; sc.render.resolution_y = 600
    w = bpy.data.worlds.new('w'); sc.world = w; w.use_nodes = True
    sun = bpy.data.objects.new('sun', bpy.data.lights.new('sun', 'SUN')); sun.data.energy = 3.5
    sun.rotation_euler = (0.9, 0.1, -0.7); sc.collection.objects.link(sun)
    cam = bpy.data.objects.new('cam', bpy.data.cameras.new('cam')); sc.collection.objects.link(cam); sc.camera = cam
    cam.data.lens = 60
    a_, e_ = math.radians(-125), math.radians(24)
    tgt = Vector((-0.03, 0, 0))
    cam.location = tgt + Vector((math.cos(a_) * math.cos(e_), math.sin(a_) * math.cos(e_), math.sin(e_))) * 0.42
    cam.rotation_euler = (tgt - cam.location).to_track_quat('-Z', 'Y').to_euler()
    sc.render.filepath = PREV
    bpy.ops.render.render(write_still=True)
    bpy.data.objects.remove(cam); bpy.data.objects.remove(sun)

bpy.ops.export_scene.gltf(filepath=OUT, export_format='GLB', export_animations=False, export_skins=False,
                          export_image_format='AUTO', export_extras=False, use_selection=False)
