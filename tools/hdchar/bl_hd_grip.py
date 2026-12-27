"""Make the HD hand hold the weapon: move the fist onto the weapon's handle and close it round the handle.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_grip.py <game> <hd.blend> [--weapon-bone L|R|<node>]
        [--max-shift 0.3] [--wrap 1.25] [--own 1] [--dry]

Why: the portrait arm is fitted to the shoulder and wrist BONES, but the game's hand part reaches beyond the wrist bone
and the weapon (WEAP_HOLD, drawn with the wrist bone's matrix) passes through that part. An HD fist that ends at the
bone leaves the handle half outside the fingers (most classes) or next to the hand (Archer's bow: 0.24 away).
Handle = bl_gripmeasure.handle(): the weapon piece inside the original hand part.
Step 1, move: the fist's cross-section centre (vertices of the hand bone near the handle) goes onto the handle axis;
        every vertex moves by its hand-bone weight, so the wrist follows smoothly.
Step 2, wrap: hand vertices nearer to the axis than wrap x radius are pushed out to that distance, over the handle's
        length in the hand: the skin lies outside the handle all round, as fingers do.
--own n: the weapon is part of the hand node's own object (wand in the Jester's LEFTHAND; its first n parts are the
old hand, see bl_hd_wand.py).
All LODs of the file get the same change; the file is saved in place. Running it twice changes nothing more.
"""
import os
import sys

import bpy
import numpy as np
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
from bl_closeup import alias  # noqa: E402
from bl_gripmeasure import handle  # noqa: E402


def run(args):
    game, blend = args[:2]
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    wb = C.opt(args, "--weapon-bone", "R")
    wb = alias({"R": "R_WRIST", "L": "L_WRIST"}.get(wb, wb), arm.data.bones.keys())
    own = int(C.opt(args, "--own", "0"))
    hh = handle(ch, wb, own)
    if hh is None:
        return "%s %s: no weapon handle, nothing done" % (ch.cls, ch.variant)
    c, ax, rad, near, half = hh
    max_shift, wrap = float(C.opt(args, "--max-shift", "0.3")), float(C.opt(args, "--wrap", "1.25"))
    origin = np.array(arm.matrix_world @ arm.data.bones[wb].head_local)
    a0 = origin + c
    R = rad * wrap + 0.008
    out = []
    for hd in sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name):
        me = hd.data
        n = len(me.vertices)
        co = np.empty(n * 3)
        me.vertices.foreach_get("co", co)
        mw = np.array(hd.matrix_world)
        P = co.reshape(n, 3) @ mw[:3, :3].T + mw[:3, 3]

        def weights(name):
            w = np.zeros(n)
            gi = hd.vertex_groups[name].index if name in hd.vertex_groups else -1
            for v in me.vertices:
                for g in v.groups:
                    if g.group == gi:
                        w[v.index] = g.weight
            return w
        w = weights(wb)
        if w.max() < 0.5:
            # the hand bone has no weights (Jester / Hyena: built with --skip LEFTHAND, the fist hangs on the forearm
            # bone): the forearm's weights, fading in over the last 0.35 before the hand bone
            par = arm.data.bones[wb].parent
            el = np.array(arm.matrix_world @ par.head_local)
            fd = origin - el
            L = float(np.linalg.norm(fd))
            sdist = (P - el) @ (fd / L)
            w = weights(par.name) * np.clip((sdist - (L - 0.35)) / 0.25, 0, 1)
        if w.max() < 0.5:
            out.append("%s: no hand weights (%s)" % (hd.name, wb))
            continue

        def polar(P):
            rel = P - a0
            t = rel @ ax
            rv = rel - np.outer(t, ax)
            return t, rv, np.linalg.norm(rv, axis=1)
        t, rv, d = polar(P)
        core = (w > 0.6) & (np.abs(t) < half + 0.06) & (d < 0.32)
        if core.sum() < 20:                       # the fist is not near the handle at all: the hand's end
            core = w > 0.9
        g = rv[core].mean(0) if core.any() else np.zeros(3)
        gl = float(np.linalg.norm(g))
        if gl > max_shift:
            g *= max_shift / gl
        if gl > 0.01:
            # the forearm turns about the elbow with the fist, else the wrist kinks (Archer: fist 0.2 beside its forearm)
            par = arm.data.bones[wb].parent
            el = np.array(arm.matrix_world @ par.head_local)
            fd = origin - el
            share = np.clip((P - el) @ fd / float(fd @ fd), 0, 1) * weights(par.name)
            P = P - np.outer(np.maximum(w, np.minimum(w + share, 1)), g)
        t, rv, d = polar(P)
        # wrap: full push inside the hand's length, fading out over 0.04 beyond it
        fade = np.clip((half + 0.04 - np.abs(t)) / 0.04, 0, 1) * np.clip((w - 0.25) / 0.25, 0, 1)
        need = (d < R) & (fade > 0)
        dirs = rv / np.maximum(d, 1e-6)[:, None]
        flat = need & (d < 1e-5)                  # on the axis itself: any direction across it
        if flat.any():
            side = np.cross(ax, [0.0, 0.0, 1.0])
            dirs[flat] = side / max(1e-6, np.linalg.norm(side))
        P[need] += dirs[need] * ((R - d[need]) * fade[need])[:, None]
        if "--dry" not in args:
            inv = np.linalg.inv(mw)
            me.vertices.foreach_set("co", (P @ inv[:3, :3].T + inv[:3, 3]).reshape(-1))
            me.update()
        out.append("%s: fist moved %.3f, %d vertices pushed out to %.3f" % (hd.name, min(gl, max_shift), int(need.sum()), R))
    if "--dry" not in args:
        bpy.ops.wm.save_mainfile()
    return "%s %s %s handle radius %.3f half length %.3f\n" % (ch.cls, ch.variant, wb, rad, half) + "\n".join(out)


if "bl_hd_grip.py" in " ".join(sys.argv):
    C.main(run)
