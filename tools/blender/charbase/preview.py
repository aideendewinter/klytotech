"""Renders mh_tags.py's preview (mh_tags.obj and .mtl, the views in
mh_tags.json) to PNG files with Cycles on the CPU (Workbench needs a
display):

    blender -b --python preview.py -- <dir with mh_tags.obj> <output prefix>

Blender's paths are its own: from WSL, pass them through wslpath -w.
Writes <output prefix>_<view>.png per view (orthographic, a sun from the
camera; the OBJ's +Y up, +Z front)."""
import json
import math
import os
import sys

import bpy
import mathutils

args = sys.argv[sys.argv.index("--") + 1:]
src, out = args[0], args[1]
views = json.load(open(os.path.join(src, "mh_tags.json")))
bpy.ops.wm.read_factory_settings(use_empty=True)
bpy.ops.wm.obj_import(filepath=os.path.join(src, "mh_tags.obj"), forward_axis="Y", up_axis="Z")
sc = bpy.context.scene
for o in sc.objects:
    o.rotation_euler = (math.pi / 2, 0, 0)  # the OBJ's +Y up, +Z front
sc.render.engine = "CYCLES"
sc.cycles.device = "CPU"
sc.cycles.samples = 12
sc.cycles.use_denoising = False
sc.render.resolution_x = sc.render.resolution_y = 700
world = bpy.data.worlds.new("w")
sc.world = world
world.color = (0.6, 0.6, 0.6)
cam = bpy.data.cameras.new("c")
cam.type = "ORTHO"
co = bpy.data.objects.new("c", cam)
sc.collection.objects.link(co)
sc.camera = co
sun = bpy.data.lights.new("l", "SUN")
sun.energy = 2.5
so = bpy.data.objects.new("l", sun)
sc.collection.objects.link(so)
for i, v in enumerate(views):
    t = mathutils.Vector((v["t"][0], -v["t"][2], v["t"][1]))
    d = mathutils.Vector((v["d"][0], -v["d"][2], v["d"][1])).normalized()
    co.location = t + d * 30
    co.rotation_euler = (-d).to_track_quat("-Z", "Y").to_euler()
    cam.ortho_scale = v["s"]
    cam.clip_end = 100
    so.rotation_euler = co.rotation_euler
    sc.render.filepath = "%s_%d.png" % (out, i)
    bpy.ops.render.render(write_still=True)
