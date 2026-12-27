"""Animation preview outside the game: the original and the HD model play the game's own sequences, frame by frame.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_preview.py <game> <hd.blend> <out folder>
        [--seqs READY,RUN1,ATTCHOPR,COMBOVAL,ATTPWRB,VICTORY] [--sub 4] [--res 480x560] [--az 28] [--el 8] [--size 9]

Writes <index>_orig.png and <index>_hd.png and frames.json (sequence name of each index). --sub = pictures between
two keyframes (the sequences are sparse keyframes; the game's playback speed is NOT traced, so the speed of the
film is ours). The axe is drawn with the R_WRIST matrix (measured fit, as in bl_closeup.py). Fixed camera.
"""
import json
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402


def run(args):
    game, blend, out = args[:3]
    seqs = C.opt(args, "--seqs", "READY,RUN1,ATTCHOPR,COMBOVAL,ATTPWRB,VICTORY").split(",")
    sub = int(C.opt(args, "--sub", "4"))
    res = tuple(int(v) for v in C.opt(args, "--res", "480x560").split("x"))
    os.makedirs(out, exist_ok=True)
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    ch.armature = arm
    ch.bone_names = [n.name for n in ch.nodes]
    world = A.world_matrices(K.rest_pose(ch), ch.nodes)
    ch.rest_world = [K.conv_matrix(m) for m in world]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else Matrix.Identity(4)).inverted() @ m)
                     for n, m in zip(ch.nodes, ch.rest_world)]
    orig = bpy.data.collections["original"]
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    for o in list(scene.objects):
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
    import bl_gdl as B
    wo = ch.bank.by_name.get("WEAP_HOLD")
    if wo is not None:
        me = B.object_mesh(ch.bank, wo, B.bank_materials(ch.bank, "weap"))
        me.transform(K.CONV)
        me.flip_normals()
        me.transform(Matrix.Translation(arm.data.bones["R_WRIST"].head_local))
        weapon = bpy.data.objects.new("WEAP_HOLD", me)
        scene.collection.objects.link(weapon)
        weapon.vertex_groups.new(name="R_WRIST").add(list(range(len(me.vertices))), 1.0, 'REPLACE')
        weapon.modifiers.new("Armature", 'ARMATURE').object = arm
        weapon.parent = arm
    cam = C.studio(scene, res=res)
    scene.render.engine = 'BLENDER_EEVEE'
    first = ch.anim_tree.find_sequence(seqs[0])
    K.apply_pose(ch, A.sample(first, ch.nodes, 0.0))
    bpy.context.view_layer.update()
    lo, hi = C.bounds(list(orig.objects))
    C.aim(cam, lo, hi, float(C.opt(args, "--az", "28")), float(C.opt(args, "--el", "8")), center=(lo + hi) / 2,
          size=float(C.opt(args, "--size", "9")))
    names = []
    for name in seqs:
        seq = ch.anim_tree.find_sequence(name)
        if seq is None:
            C.log("no sequence", name)
            continue
        steps = max(1, (seq.num_frames - 1) * sub)
        for s in range(steps + 1):
            K.apply_pose(ch, A.sample(seq, ch.nodes, min(s / sub, seq.num_frames - 1)))
            i = len(names)
            for row in ("orig", "hd"):
                orig.hide_render = row != "orig"
                for o in lods:
                    o.hide_render = True
                lods[0].hide_render = row == "orig"
                C.render(scene, os.path.join(out, "%04d_%s.png" % (i, row)))
            names.append(name)
        C.log(name, seq.num_frames, "keyframes")
    json.dump(names, open(os.path.join(out, "frames.json"), "w"))
    return "%d frames" % len(names)


if "bl_hd_preview.py" in " ".join(sys.argv):
    C.main(run)
