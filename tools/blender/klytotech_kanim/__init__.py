# SPDX-License-Identifier: GPL-3.0-or-later
"""Klytotech .kanim exporter for Blender.

File > Export > Klytotech Animation (.kanim): writes the active object's
action (or every action) as Klytotech clips with the engine's conventions.
The conversion lives in convert.py and needs no Blender, so it is
importable (and tested) on its own; this file only registers the operator
when bpy is there. See README.md."""

bl_info = {
    "name": "Klytotech Animation (.kanim)",
    "author": "Klytotech",
    "version": (1, 0, 0),
    "blender": (3, 6, 0),
    "location": "File > Export > Klytotech Animation (.kanim)",
    "description": "Export actions as Klytotech .kanim clips",
    "category": "Import-Export",
}

try:
    import bpy
    from bpy.props import BoolProperty, EnumProperty, FloatProperty, StringProperty
    from bpy_extras.io_utils import ExportHelper
except ImportError:  # plain Python: convert.py only
    bpy = None

if bpy is not None:
    from . import blender_export, convert

    class KLY_OT_export_kanim(bpy.types.Operator, ExportHelper):
        """Export actions as Klytotech .kanim clips"""

        bl_idname = "export_anim.klytotech_kanim"
        bl_label = "Export Klytotech Animation"
        filename_ext = ".kanim"
        filter_glob: StringProperty(default="*.kanim", options={"HIDDEN"})
        all_actions: BoolProperty(name="All Actions", default=False,
                                  description="Export every action (else the active object's)")
        axis_up: EnumProperty(name="Up", default="Y", items=(
            ("Y", "+Y Up", "Turn +Z up into +Y up, like the glTF exporter the engine imports skeletons from"),
            ("Z", "+Z Up", "Keep Blender's axes")))
        samples_per_second: FloatProperty(name="Bone Samples / s", default=0.0, min=0.0,
                                          description="Samples of curved bone segments (0 = the scene's frame rate)")

        def execute(self, context):
            obj = context.active_object
            if self.all_actions:
                actions = list(bpy.data.actions)
            else:
                played = blender_export.object_clip(obj)  # its action, through its slot
                actions = [played[0]] if played is not None else []
            if not actions:
                self.report({"ERROR"}, "No action to export")
                return {"CANCELLED"}
            opts = convert.Options(self.axis_up, self.samples_per_second or None)
            import os
            directory = os.path.dirname(self.filepath) if self.all_actions else None
            if self.all_actions:
                paths, warnings = blender_export.export_actions(actions, obj, context.scene, directory, opts)
            else:
                warnings = []
                action, slot, name = played
                text = convert.export_clip(blender_export.read_action(action, obj, context.scene, slot, name), opts,
                                           warnings)
                with open(self.filepath, "w", encoding="utf-8", newline="\n") as f:
                    f.write(text)
                paths = [self.filepath]
            for w in warnings:
                self.report({"WARNING"}, w)
            self.report({"INFO"}, "Wrote %d clip(s)" % len(paths))
            return {"FINISHED"}

    def _menu(self, context):
        self.layout.operator(KLY_OT_export_kanim.bl_idname, text="Klytotech Animation (.kanim)")

    def register():
        bpy.utils.register_class(KLY_OT_export_kanim)
        bpy.types.TOPBAR_MT_file_export.append(_menu)

    def unregister():
        bpy.types.TOPBAR_MT_file_export.remove(_menu)
        bpy.utils.unregister_class(KLY_OT_export_kanim)
else:
    def register():
        raise RuntimeError("the Klytotech exporter's operator needs Blender (bpy)")

    def unregister():
        pass
