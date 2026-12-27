"""Render every object of a model bank side by side (reader check: winding, texture coordinates, textures).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_parts_sheet.py <bank folder> <out.png> [--az 0]
"""
import os
import sys

import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_gdl as B  # noqa: E402
import gdl_model as G  # noqa: E402


def run(args):
    folder, out = args[0], args[1]
    az = float(C.opt(args, "--az", "20"))
    scene = C.reset_scene()
    bank = G.load_bank(folder)
    mats = B.bank_materials(bank, "o")
    objs = []
    cols = 5
    for k, o in enumerate(bank.objects):
        ob = bpy.data.objects.new(o.name, B.object_mesh(bank, o, mats))
        scene.collection.objects.link(ob)
        ob.location = ((k % cols) * 4.0, 0, -(k // cols) * 4.0)
        ob.rotation_euler = (1.5708, 0, 0)     # game Y up -> Blender Z up
        objs.append(ob)
        C.log("%-16s verts %4d faces %4d" % (o.name, len(ob.data.vertices), len(ob.data.polygons)))
    cam = C.studio(scene, res=(1600, 1300))
    lo, hi = C.bounds(objs)
    C.aim(cam, lo, hi, az, 5.0, fill=0.95)
    C.render(scene, out)
    return "wrote " + out


C.main(run)
