"""Look at a model file: a sheet of views (clay or textured, optional wireframe).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_view.py <model.glb|.blend> <out.png>
        [--az 0,90,180,35] [--clay] [--wire] [--rotz deg] [--zoom name:cx,cy,cz,size] [--res 700x900]
"""
import math
import os
import sys

import bpy
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def load_model(path):
    if path.lower().endswith(".blend"):
        bpy.ops.wm.open_mainfile(filepath=path)
        for o in bpy.context.scene.objects:
            if o.type in ('LIGHT', 'CAMERA'):
                bpy.data.objects.remove(o)
        return [o for o in bpy.context.scene.objects if o.type == 'MESH' and not o.hide_render]
    before = set(bpy.data.objects)
    if path.lower().endswith((".glb", ".gltf")):
        bpy.ops.import_scene.gltf(filepath=path)
    elif path.lower().endswith(".obj"):
        bpy.ops.wm.obj_import(filepath=path)
    return [o for o in bpy.data.objects if o not in before and o.type == 'MESH']


def sheet(paths, out, cols=None):
    """Join pictures side by side with Blender's own image API (no PIL in Blender)."""
    imgs = [bpy.data.images.load(p) for p in paths]
    w, h = imgs[0].size
    cols = cols or len(imgs)
    rows = (len(imgs) + cols - 1) // cols
    import numpy as np
    big = np.zeros((rows * h, cols * w, 4), np.float32)
    big[..., 3] = 1
    for k, im in enumerate(imgs):
        a = np.empty(w * h * 4, np.float32)
        im.pixels.foreach_get(a)
        r, c = k // cols, k % cols
        y0 = (rows - 1 - r) * h
        big[y0:y0 + h, c * w:(c + 1) * w] = a.reshape(h, w, 4)
    o = bpy.data.images.new("sheet", cols * w, rows * h, alpha=False)
    o.pixels.foreach_set(big.reshape(-1))
    o.filepath_raw = out
    o.file_format = 'PNG'
    o.save()


def run(args):
    path, out = args[0], args[1]
    if not path.lower().endswith(".blend"):
        C.reset_scene()
    objs = load_model(path)
    scene = bpy.context.scene
    rz = float(C.opt(args, "--rotz", "0"))
    if rz:
        for o in objs:
            if o.parent is None or o.parent.type != 'ARMATURE':
                o.rotation_mode = 'XYZ'
                o.rotation_euler.z += math.radians(rz)
    C.log("objects %d, verts %d, tris %d" % (len(objs), sum(len(o.data.vertices) for o in objs),
                                            sum(len(p.vertices) - 2 for o in objs for p in o.data.polygons)))
    if "--clay" in args:
        m, b = C.principled("clay")
        b.inputs["Base Color"].default_value = (0.62, 0.6, 0.58, 1)
        b.inputs["Roughness"].default_value = 0.55
        for o in objs:
            o.data.materials.clear()
            o.data.materials.append(m)
    if "--smooth" in args:
        for o in objs:
            for p in o.data.polygons:
                p.use_smooth = True
    res = tuple(int(v) for v in C.opt(args, "--res", "700x900").split("x"))
    cam = C.studio(scene, res=res)
    lo, hi = C.bounds(objs)
    C.log("bounds", tuple(round(v, 3) for v in lo), tuple(round(v, 3) for v in hi))
    if "--wire" in args:
        C.wire_overlay(objs, thickness=(hi - lo).length * 0.0006)
    zoom = C.opt(args, "--zoom")
    centre = size = None
    if zoom:
        v = [float(x) for x in zoom.split(",")]
        centre = lo + Vector(((hi.x - lo.x) * v[0], (hi.y - lo.y) * v[1], (hi.z - lo.z) * v[2]))
        size = (hi - lo).length / 2 * v[3]
    tmp = []
    for k, az in enumerate(C.opt(args, "--az", "0,90,180,35").split(",")):
        C.aim(cam, lo, hi, float(az), float(C.opt(args, "--el", "8")), center=centre, size=size)
        p = out[:-4] + "_%d.png" % k
        C.render(scene, p)
        tmp.append(p)
    sheet(tmp, out)
    for p in tmp:
        os.remove(p)
    return "wrote " + out


C.main(run)
