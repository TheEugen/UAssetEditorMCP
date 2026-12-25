"""Write a small skinned FBX with two animation takes. Run: blender --background --factory-startup --python make_takes_fbx.py -- out.fbx"""
import math
import sys

import bpy

bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.fps = 30
data = bpy.data.armatures.new("Rig")
rig = bpy.data.objects.new("Rig", data)
scene.collection.objects.link(rig)
bpy.context.view_layer.objects.active = rig
bpy.ops.object.mode_set(mode="EDIT")
parent = None
for i, name in enumerate(("Base", "Tip")):
    bone = data.edit_bones.new(name)
    bone.head, bone.tail = (0, 0, i * .5), (0, 0, i * .5 + .5)
    bone.parent = parent
    parent = bone
bpy.ops.object.mode_set(mode="OBJECT")
bpy.ops.mesh.primitive_cube_add(size=.2, location=(0, 0, .5))
mesh = bpy.context.object
mesh.scale.z = 5
bpy.ops.object.transform_apply(location=True, scale=True)
for name, low in (("Base", True), ("Tip", False)):
    group = mesh.vertex_groups.new(name=name)
    group.add([v.index for v in mesh.data.vertices if (v.co.z < .5) == low], 1, "REPLACE")
mesh.parent = rig
mesh.modifiers.new("Rig", "ARMATURE").object = rig
rig.animation_data_create()
tip = rig.pose.bones["Tip"]
tip.rotation_mode = "XYZ"
for name, frames, degrees in (("Nod", 20, 30), ("Bow", 40, 80)):
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    rig.animation_data.action = action
    for f, angle in ((0, 0), (frames, degrees)):
        tip.rotation_euler = (math.radians(angle), 0, 0)
        tip.keyframe_insert("rotation_euler", frame=f)
scene.frame_start, scene.frame_end = 0, 40
bpy.ops.export_scene.fbx(filepath=sys.argv[sys.argv.index("--") + 1], object_types={"ARMATURE", "MESH"}, add_leaf_bones=False,
                         bake_anim_use_all_actions=True, bake_anim_use_nla_strips=False, bake_anim_force_startend_keying=True)
