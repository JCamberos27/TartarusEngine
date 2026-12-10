# A gun attachment (a suppressor, its adapter) as a one-bone skinned glb, so the engine draws it as it draws the gun it
# rides: a first-person view model's own FOV and depth squeeze only reach skinned models (Model::SetViewModelScale /
# SetViewModelDepth). Same origin, axes and material names as the source (the .meta's materialRemap still applies).
#   blender -b --factory-startup -P tools/assets/skin_attachment.py -- <in.fbx> <out.glb>
import bpy, sys

a = sys.argv[sys.argv.index('--') + 1:]
SRC, OUT = a[0], a[1]
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.import_scene.fbx(filepath=SRC)
sc = bpy.context.scene
meshes = [o for o in bpy.data.objects if o.type == 'MESH']
assert meshes, 'no mesh in ' + SRC

arm = bpy.data.objects.new('Rig', bpy.data.armatures.new('Rig'))
sc.collection.objects.link(arm)
bpy.context.view_layer.objects.active = arm
bpy.ops.object.mode_set(mode='EDIT')
b = arm.data.edit_bones.new('root')
b.head = (0.0, 0.0, 0.0); b.tail = (0.0, 0.0, 0.01)
bpy.ops.object.mode_set(mode='OBJECT')

for o in meshes:
    w = o.matrix_world.copy()
    o.parent = None
    o.matrix_world = w
bpy.ops.object.select_all(action='DESELECT')
for o in meshes: o.select_set(True)
bpy.context.view_layer.objects.active = meshes[0]
bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
if len(meshes) > 1: bpy.ops.object.join()
body = bpy.context.view_layer.objects.active
vg = body.vertex_groups.new(name='root')
vg.add(range(len(body.data.vertices)), 1.0, 'REPLACE')
body.parent = arm
mod = body.modifiers.new('Armature', 'ARMATURE'); mod.object = arm
for o in list(bpy.data.objects):
    if o.type == 'EMPTY': bpy.data.objects.remove(o)

print('SKINNED', body.name, 'tris', sum(len(p.vertices) - 2 for p in body.data.polygons),
      'mats', [m.name for m in body.data.materials if m])
bpy.ops.export_scene.gltf(filepath=OUT, export_format='GLB', export_skins=True, export_animations=False,
                          export_materials='EXPORT', export_image_format='NONE', export_extras=False)
