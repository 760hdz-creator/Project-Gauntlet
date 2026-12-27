"""Dump the original rigid parts of a character as triangles + UVs + textures, for the rule tools
(hd_partid.py, hd_tierpaint.py).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_partdump.py <game> <CLS> <VARIANT> <out.npz>
        [--nodes TUNIC_FU,...] [--apose]

Writes tris (n,3,3) world space, uvs (n,3,2), mats (n) = index into the image list, node (n) = index into nodes,
nodes (names), img0..imgK (h,w,4; row 0 = bottom, display values). --apose: the A pose of the reference views
(the space of lod0_apose.obj); without it the bind pose.
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_refviews as R  # noqa: E402


def run(args):
    game, cls, variant, out = args[:4]
    want = [n for n in C.opt(args, "--nodes", "").split(",") if n]
    C.reset_scene()
    ch = K.build(game, cls, variant)
    if "--apose" in args:
        R.apply_apose(ch)
    tris, uvs, mats, node, nodes, imgs, key = [], [], [], [], [], [], {}
    for p in ch.parts:
        if want and p["gdl_node"] not in want:
            continue
        nodes.append(p["gdl_node"])
        me = p.data
        me.calc_loop_triangles()
        ev = p.evaluated_get(bpy.context.evaluated_depsgraph_get())      # the parts follow the bones by modifier
        pv = [p.matrix_world @ v.co for v in ev.data.vertices]
        uv = me.uv_layers.active.data
        slot = []
        for m in me.materials:
            im = next((n.image for n in m.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image), None)
            if im is None:
                slot.append(-1)
                continue
            if im.name not in key:
                w, h = im.size
                a = np.empty(w * h * 4, np.float32)
                im.pixels.foreach_get(a)
                key[im.name] = len(imgs)
                imgs.append(a.reshape(h, w, 4))
            slot.append(key[im.name])
        for t in me.loop_triangles:
            tris.append([pv[v][:] for v in t.vertices])
            uvs.append([uv[l].uv[:] for l in t.loops])
            mats.append(slot[t.material_index] if slot else -1)
            node.append(len(nodes) - 1)
    np.savez(out, tris=np.array(tris), uvs=np.array(uvs), mats=np.array(mats), node=np.array(node),
             nodes=np.array(nodes), **{"img%d" % i: a for i, a in enumerate(imgs)})
    C.log("%s %s: %d parts, %d triangles, %d textures" % (cls, variant, len(nodes), len(tris), len(imgs)))
    return "saved " + out


if "bl_partdump.py" in " ".join(sys.argv):
    C.main(run)
