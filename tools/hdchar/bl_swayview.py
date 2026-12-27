"""Check picture of the hair region of an HD character: red = hair found by bl_hd_finish.hair_region, green = how
far the engine may sway it. Second row: the mesh with the largest sway applied to the left.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_swayview.py <hd.blend> <out png>
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_compare as P  # noqa: E402


def run(args):
    blend, out = args[:2]
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    hd = sorted((o for o in scene.objects if o.name.startswith("HD_") and o.name.endswith("_LOD0")), key=lambda o: o.name)[0]
    for o in scene.objects:
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
        elif o is not hd:
            o.hide_render = True
    bpy.data.collections["original"].hide_render = True
    hd.hide_render = False
    me = hd.data
    n = len(me.vertices)
    hm = os.path.join(os.path.dirname(blend), "hairmask.npy")
    mask = np.load(hm).astype(np.float32) if os.path.exists(hm) else np.zeros(n, np.float32)
    sway = np.zeros(n, np.float32)
    vg = hd.vertex_groups.get("SWAY")
    if vg is not None:
        for v in me.vertices:
            for g in v.groups:
                if g.group == vg.index:
                    sway[v.index] = g.weight
    col = me.color_attributes.new("hairdbg", 'FLOAT_COLOR', 'POINT')
    rgba = np.stack([0.15 + 0.85 * mask, 0.15 + 0.85 * sway, np.full(n, 0.15, np.float32), np.ones(n, np.float32)], 1)
    col.data.foreach_set("color", rgba.reshape(-1))
    mat = bpy.data.materials.new("hairdbg")
    mat.use_nodes = True
    nt = mat.node_tree
    bsdf = next(x for x in nt.nodes if x.type == 'BSDF_PRINCIPLED')
    at = nt.nodes.new("ShaderNodeAttribute")
    at.attribute_name = "hairdbg"
    nt.links.new(at.outputs["Color"], bsdf.inputs["Base Color"])
    old = me.materials[0]
    cam = C.studio(scene, res=(500, 700))
    scene.render.engine = 'BLENDER_EEVEE'
    lo, hi = C.bounds([hd])
    ps = []
    me.materials[0] = mat
    for az in (0, 180, 90, -90):
        C.aim(cam, lo, hi, az, 8)
        p = out + "_m%d.png" % az
        C.render(scene, p)
        ps.append(p)
    me.materials[0] = old
    amp = float(scene.get("gdl_sway_amp", 0))
    co = np.empty(n * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3)
    co[:, 0] += sway * amp
    me.vertices.foreach_set("co", co.reshape(-1))
    me.update()
    for az in (0, 180, 90, -90):
        C.aim(cam, lo, hi, az, 8)
        p = out + "_s%d.png" % az
        C.render(scene, p)
        ps.append(p)
    P.sheet(ps, out, 4)
    return out


C.main(run)
