"""The HD soles go to the height of the original soles, so the feet stand on the ground and not in it.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_feet.py <game> <hd.blend> [--dry] [--min 0.01] [--max 0.6] [--pose READY:0]

The game puts a character on the ground by its skeleton: the ground is where the soles of the ORIGINAL parts are.
The generated shape's legs are often longer than the original's (Jester, Hyena, Sorceress, Medusa 0.2 - 0.3, Knight and
Dwarf 0.1 of about 3 units of height): the feet sank into the floor.
Per leg (the bones below the pelvis on that side): the soles are compared in the standing pose (READY:0); in the
bind pose the HD vertices of that leg are scaled along the height, hip joint fixed, until the soles agree (the
bind pose alone is no measure: the Jester's bind feet differ by 0.44, standing by 0.30). A vertex moves by its share
of leg-bone weight, so a skirt on the pelvis stays. All LODs. Saves hd.blend in place. Running it twice changes nothing.
Measure with bl_footmeasure.py.
"""
import os
import sys

import bpy
import numpy as np
from mathutils import Matrix

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402


def leg_chains(arm):
    """Two lists of bone names: the legs. The pelvis = the last common ancestor of the lowest bone (a foot) and the
    highest one (the head); a leg = the pelvis's child towards a foot, with all below it. (The trees start with
    DUMMY / ROOT levels and differ per skeleton, so no names.)"""
    bones = arm.data.bones
    z = lambda b: (arm.matrix_world @ b.head_local).z
    low = sorted(bones, key=z)
    up = lambda b: [b] + list(b.parent_recursive)
    head_line = set(x.name for x in up(low[-1]))
    chains = []
    for b in low:
        line = up(b)
        k = next((i for i, x in enumerate(line) if x.name in head_line), None)
        if not k:
            continue
        top = line[k - 1]
        if z(top) - z(b) < 0.5 or any(top.name == c[0] for c in chains):
            continue
        chains.append([top.name] + [c.name for c in top.children_recursive])
        if len(chains) == 2:
            break
    return chains


def lowest(objs, dg, pick):
    z = []
    for o in objs:
        ev = o.evaluated_get(dg)
        em = ev.to_mesh()
        zz = np.array([(o.matrix_world @ v.co).z for v in em.vertices])
        ev.to_mesh_clear()
        m = pick(o, len(zz))
        if m is not None and len(zz) and m.any():
            z.append(float(zz[m].min()))
    return min(z) if z else None


def run(args):
    game, blend = args[:2]
    lo_lim, hi_lim = float(C.opt(args, "--min", "0.01")), float(C.opt(args, "--max", "0.6"))
    pose = C.opt(args, "--pose", "READY:0").split(":")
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
    seq = ch.anim_tree.find_sequence(pose[0])
    if seq is None:
        return "%s %s: no sequence %s" % (ch.cls, ch.variant, pose[0])
    orig = [o for o in bpy.data.collections["original"].objects if o.type == 'MESH']
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    for o in orig + lods:
        o.hide_viewport = False
        o.hide_set(False)
    bpy.data.collections["original"].hide_viewport = False
    out = []
    chains = leg_chains(arm)

    def set_pose(on):
        if on:
            K.apply_pose(ch, A.sample(seq, ch.nodes, min(float(pose[1]), max(0, seq.num_frames - 1))))
        else:
            for pb in arm.pose.bones:
                pb.matrix_basis.identity()
        bpy.context.view_layer.update()
        return bpy.context.evaluated_depsgraph_get()

    for hd in lods:
        me = hd.data
        mw, mwi = hd.matrix_world, hd.matrix_world.inverted()
        gi = {g.index: g.name for g in hd.vertex_groups}
        for chain in chains:
            cs = set(chain)
            ztop = (arm.matrix_world @ arm.data.bones[chain[0]].head_local).z
            w = np.zeros(len(me.vertices))
            for v in me.vertices:
                tot = sum(g.weight for g in v.groups)
                if tot > 0:
                    w[v.index] = sum(g.weight for g in v.groups if gi[g.group] in cs) / tot
            leg = w > 0.5
            if leg.sum() < 20:
                out.append("%s %s: no leg vertices" % (hd.name, chain[0]))
                continue
            first, kk, moved = None, 1.0, 0
            for it in range(4):
                # in the standing pose: HD sole against the original sole of this leg
                dg = set_pose(True)
                zo = lowest(orig, dg, lambda o, n: np.ones(n, bool) if o.get("gdl_node") in cs else None)
                zh = lowest([hd], dg, lambda o, n: leg if n == len(leg) else None)
                if zo is None or zh is None:
                    out.append("%s %s: nothing to measure" % (hd.name, chain[0]))
                    break
                d = zh - zo
                if first is None:
                    first = d
                if abs(d) < lo_lim or abs(first) > hi_lim or "--dry" in args:
                    break
                # in the bind pose: the leg is scaled along the height, hip joint fixed, sole raised by -d
                set_pose(False)
                zb = float(np.array([(mw @ v.co).z for v in me.vertices])[leg].min())
                if ztop - zb < 0.2:
                    break
                k = (ztop - (zb - d)) / (ztop - zb)
                kk *= k
                for v in me.vertices:
                    if w[v.index] <= 0:
                        continue
                    q = mw @ v.co
                    if q.z >= ztop:
                        continue
                    q.z += w[v.index] * ((ztop - (ztop - q.z) * k) - q.z)
                    v.co = mwi @ q
                moved = int((w > 0).sum())
                me.update()
            if first is not None:
                out.append("%s %s: sole was %+.3f from the original sole in %s, now %+.3f, leg scaled by %.3f (%d vertices)" % (
                    hd.name, chain[0], first, ":".join(pose), d, kk, moved))
    set_pose(False)
    if "--dry" not in args:
        bpy.ops.wm.save_mainfile()
    return "\n".join(out)


if "bl_hd_feet.py" in " ".join(sys.argv):
    C.main(run)
