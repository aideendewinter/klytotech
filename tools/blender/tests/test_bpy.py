# SPDX-License-Identifier: GPL-3.0-or-later
"""The add-on's bpy side against a real Blender (skipped without one).

Blender is $KLY_BLENDER or `blender` on PATH. A scene is built in Blender
(an armature with keyed bones, a mesh with a keyed shape key, an object
property curve, markers, a kly_guid), exported through the add-on's
operator and through tools/blender/blend_export.py (the engine's headless
.blend pipeline), and the output is checked here."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOLS = os.path.dirname(HERE)

BUILD = r'''
import sys, os
sys.path.insert(0, TOOLS)
import bpy
import klytotech_kanim
klytotech_kanim.register()
bpy.ops.wm.read_factory_settings(use_empty=True)
scene = bpy.context.scene
scene.render.fps = 24
arm = bpy.data.armatures.new("Rig")
rig = bpy.data.objects.new("Rig", arm)
scene.collection.objects.link(rig)
bpy.context.view_layer.objects.active = rig
bpy.ops.object.mode_set(mode="EDIT")
root = arm.edit_bones.new("Root"); root.head = (0, 0, 0); root.tail = (0, 0, 1)
up = arm.edit_bones.new("Arm"); up.head = (0, 0, 1); up.tail = (0, 1, 1); up.parent = root
bpy.ops.object.mode_set(mode="POSE")
pb = rig.pose.bones["Arm"]
pb.rotation_mode = "QUATERNION"
for f, w, z in ((1, 1.0, 0.0), (13, 0.7071, 0.7071), (25, 1.0, 0.0)):
    pb.rotation_quaternion = (w, 0.0, 0.0, z)
    pb.keyframe_insert("rotation_quaternion", frame=f)
pr = rig.pose.bones["Root"]
for f, y in ((1, 0.0), (25, 2.0)):
    pr.location = (0.0, y, 0.0)
    pr.keyframe_insert("location", frame=f)
bpy.ops.object.mode_set(mode="OBJECT")
rig["TestLamp.intensity"] = 0.0
rig.keyframe_insert('["TestLamp.intensity"]', frame=1)
rig["TestLamp.intensity"] = 3.0
rig.keyframe_insert('["TestLamp.intensity"]', frame=25)
action = rig.animation_data.action
action.name = "wave"
action["kly_guid"] = "0x5a17e"
m = action.pose_markers.new("contact"); m.frame = 13
m = action.pose_markers.new("event:step"); m.frame = 19
# a mesh with a keyed shape key (its own action)
bpy.ops.mesh.primitive_cube_add(size=1.0)
cube = bpy.context.active_object
cube.shape_key_add(name="Basis")
sk = cube.shape_key_add(name="Smile")
sk.value = 0.0; sk.keyframe_insert("value", frame=1)
sk.value = 1.0; sk.keyframe_insert("value", frame=13)
cube.data.shape_keys.animation_data.action.name = "smile"
# the add-on's operator (the active object's action)
bpy.context.view_layer.objects.active = rig
rig.select_set(True)
res = bpy.ops.export_anim.klytotech_kanim(filepath=os.path.join(OUT, "op_wave.kanim"))
print("OPERATOR", res)
# Blender 4.4+: one layered action with two slots, animating two objects
if hasattr(bpy.types, "ActionSlot"):
    lamp = bpy.data.objects.new("Lamp", None); scene.collection.objects.link(lamp)
    door = bpy.data.objects.new("Door", None); scene.collection.objects.link(door)
    lamp.location = (0, 0, 0); lamp.keyframe_insert("location", frame=1)
    lamp.location = (1, 0, 0); lamp.keyframe_insert("location", frame=13)
    duo = lamp.animation_data.action
    duo.name = "duo"
    door.animation_data_create()
    door.animation_data.action = duo
    door.animation_data.action_slot = duo.slots.new(id_type="OBJECT", name="Door")
    door.scale = (1, 1, 1); door.keyframe_insert("scale", frame=1)
    door.scale = (1, 1, 2); door.keyframe_insert("scale", frame=7)
    print("SLOTS", len(duo.slots), [s.name_display for s in duo.slots])
    for o in scene.objects: o.select_set(False)
    bpy.context.view_layer.objects.active = door
    door.select_set(True)
    print("OPERATOR2", bpy.ops.export_anim.klytotech_kanim(filepath=os.path.join(OUT, "op_door.kanim")))
    bpy.context.view_layer.objects.active = rig
bpy.ops.wm.save_as_mainfile(filepath=os.path.join(OUT, "scene.blend"))
'''


def find_blender():
    b = os.environ.get("KLY_BLENDER")
    if b:
        return b if os.path.exists(b) else None
    return shutil.which("blender")


@unittest.skipUnless(find_blender(), "Blender not found (set KLY_BLENDER or put blender on PATH)")
class BlenderTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp(prefix="kly_bpy_")
        script = os.path.join(cls.dir, "build.py")
        with open(script, "w", encoding="utf-8") as f:
            f.write("TOOLS = %r\nOUT = %r\n" % (TOOLS, cls.dir) + BUILD)
        cls.build = subprocess.run([find_blender(), "--background", "--factory-startup", "--python-exit-code", "1",
                                    "--python", script], capture_output=True, text=True, timeout=600)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.dir, ignore_errors=True)

    def read(self, name):
        with open(os.path.join(self.dir, name), encoding="utf-8") as f:
            return f.read()

    def test_operator_exports_the_active_action(self):
        self.assertEqual(self.build.returncode, 0, self.build.stdout + self.build.stderr)
        self.assertIn("OPERATOR {'FINISHED'}", self.build.stdout)
        text = self.read("op_wave.kanim")
        self.assertIn('kanim version=1 name="wave" guid=0x5a17e fps=24.0 start=0.0 end=1.0 {', text)
        self.assertIn('channel "bone:Arm.rot"', text)
        self.assertIn('channel "bone:Root.loc"', text)
        self.assertIn('channel "TestLamp.intensity" index=0 {', text)
        self.assertIn('marker 0.5 "contact"', text)
        self.assertIn('event 0.75 "step"', text)

    def test_bone_channels_carry_the_rest(self):
        """Bone channels are absolute (rest * channel), read from Blender's
        bones: Arm's rotation has all four components, and Root's location
        starts at its rest (the armature origin) at time 0."""
        text = self.read("op_wave.kanim")
        block = text[text.index('channel "bone:Root.loc" index=1'):]
        first = block[block.index("key "):].split("\n", 1)[0].split()
        self.assertAlmostEqual(float(first[1]), 0.0, places=5)  # time
        rot = [line for line in text.split("\n") if line.strip().startswith("channel \"bone:Arm.rot\"")]
        self.assertEqual(len(rot), 4)

    def test_headless_blend_pipeline(self):
        self.assertEqual(self.build.returncode, 0, self.build.stdout + self.build.stderr)
        out = os.path.join(self.dir, "scene.blend.export")
        r = subprocess.run([find_blender(), "--background", "--factory-startup", os.path.join(self.dir, "scene.blend"),
                            "--python-exit-code", "1", "--python", os.path.join(TOOLS, "blend_export.py"), "--", out],
                           capture_output=True, text=True, timeout=600)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        manifest = self.read(os.path.join("scene.blend.export", ".manifest")).split()
        self.assertEqual(manifest[-1], "ok")
        self.assertIn("wave.kanim", manifest)
        self.assertIn("smile.kanim", manifest)
        self.assertIn("scene.glb", manifest)
        self.assertIn('channel "morph:Smile" index=0 {', self.read(os.path.join("scene.blend.export", "smile.kanim")))
        with open(os.path.join(out, "scene.glb"), "rb") as f:
            glb = f.read()
        self.assertEqual(glb[:4], b"glTF")
        # the actions ride along as the model's animations (a placed model plays one)
        json_len = int.from_bytes(glb[12:16], "little")
        self.assertIn(b'"animations"', glb[20:20 + json_len])
        if "SLOTS" in self.build.stdout:  # Blender 4.4+: one clip per slot of the two-slot action
            self.assertNotIn("duo.kanim", manifest)
            lamp = self.read(os.path.join("scene.blend.export", "duo_Lamp.kanim"))
            door = self.read(os.path.join("scene.blend.export", "duo_Door.kanim"))
            self.assertIn('name="duo_Lamp"', lamp)
            self.assertIn('channel "loc"', lamp)
            self.assertNotIn('channel "scale"', lamp)
            self.assertIn('name="duo_Door"', door)
            self.assertIn('channel "scale"', door)
            self.assertNotIn('channel "loc"', door)
            guid = lambda t: t.split("guid=", 1)[1].split()[0]
            self.assertNotEqual(guid(lamp), guid(door))

    def test_layered_action_slots(self):
        """Blender 4.4+ layered actions: the operator exports the channel bag
        of the slot the active object plays, not every slot's curves."""
        self.assertEqual(self.build.returncode, 0, self.build.stdout + self.build.stderr)
        if "SLOTS" not in self.build.stdout:
            self.skipTest("Blender before 4.4 has no layered actions (action slots)")
        self.assertIn("SLOTS 2 ['Lamp', 'Door']", self.build.stdout)
        self.assertIn("OPERATOR2 {'FINISHED'}", self.build.stdout)
        text = self.read("op_door.kanim")
        self.assertIn('name="duo_Door"', text)
        self.assertIn('channel "scale" index=2', text)
        self.assertNotIn('channel "loc"', text)


if __name__ == "__main__":
    sys.exit(unittest.main())
