"""A weapon that is part of an original hand object becomes a piece of the HD model.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_wand.py <game> <hd.blend> --node LEFTHAND [--hand-parts 1]

Jester / Hyena: the bank object of LEFTHAND = the hand (first part) + the wand / bone. With bl_gtm.py --keep LEFTHAND
the game went on drawing that whole object: its box hand showed next to the HD fist (two left hands). Here the parts
after the first --hand-parts are added to every HD LOD as rigid geometry of that node, with the original pictures (one
material per picture), and bl_gtm.py runs WITHOUT --keep, so the game's own hand is no longer drawn.
Run bl_hd_grip.py --own <hand-parts> BEFORE it (the HD fist goes onto the wand; after it the grip step would take the
wand's own vertices for the hand). Running it twice adds nothing.
"""
import os
import sys

import bpy
from mathutils import Matrix

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_gdl as B  # noqa: E402
from bl_gripmeasure import sub_object  # noqa: E402


def run(args):
    game, blend = args[:2]
    node = C.opt(args, "--node", "LEFTHAND")
    nh = int(C.opt(args, "--hand-parts", "1"))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    names = [n.name for n in ch.nodes]
    ho = K.node_object(ch, names.index(node))
    if ho is None or not sub_object(ho, nh).parts:
        return "%s %s: %s has no weapon parts" % (ch.cls, ch.variant, node)
    wo = sub_object(ho, nh)
    work = os.path.dirname(blend)
    mats = {}
    for t in sorted({p.tex for p in wo.parts}):
        tx = ch.bank.textures[t] if t < len(ch.bank.textures) and ch.bank.textures[t].index == t else next(x for x in ch.bank.textures if x.index == t)
        img = C.image_from_rgba("wand_tex%02d" % t, tx.w, tx.h, tx.rgba)
        img.filepath_raw = os.path.join(work, "wand_tex%02d.png" % t)
        img.file_format = 'PNG'
        img.save()
        mats[t] = C.original_material("wand_tex%02d" % t, img, False)
    out = []
    for hd in sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name):
        if any(m and m.name.startswith("wand_tex") for m in hd.data.materials):
            out.append("%s: has the weapon already" % hd.name)
            continue
        me = B.object_mesh(ch.bank, wo, mats, name="wand_" + hd.name)
        me.transform(K.CONV)
        me.flip_normals()
        me.transform(Matrix.Translation(arm.matrix_world @ arm.data.bones[node].head_local))
        me.transform(hd.matrix_world.inverted())
        me.uv_layers[0].name = hd.data.uv_layers.active.name
        ob = bpy.data.objects.new(me.name, me)
        scene.collection.objects.link(ob)
        ob.vertex_groups.new(name=node).add(list(range(len(me.vertices))), 1.0, 'REPLACE')
        nv = len(me.vertices)
        for o in scene.objects:
            o.select_set(False)
        ob.select_set(True)
        hd.select_set(True)
        was_hidden = hd.hide_get()
        hd.hide_set(False)
        bpy.context.view_layer.objects.active = hd
        bpy.ops.object.join()
        hd.hide_set(was_hidden)
        out.append("%s: + %d weapon vertices, %d materials" % (hd.name, nv, len(hd.data.materials)))
    bpy.ops.wm.save_mainfile()
    return "\n".join(out)


if "bl_hd_wand.py" in " ".join(sys.argv):
    C.main(run)
