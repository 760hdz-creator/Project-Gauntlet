"""The HD legs are bent onto the resting skeleton, so that the knees bend in the game as the original's do.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_knees.py <hd.blend> [--dry] [--min 5] [--force]

The skeletons of all classes but the Dwarf rest with bent knees (knee 0.2 - 0.4 in front of the hip, ankle 0.25 - 0.45
behind it). The generated shapes stand with straight legs and were bound to that skeleton as they are, so every pose
lost the resting knee bend: stiff, over-long legs, a trailing foot below the ground (seen first on the Archer's left leg).
Per leg: the HD knee and ankle are the middle of the leg's cross section at the height of the two joints. The thigh is
turned and stretched about the hip until its knee lies on the knee joint, the shin until its ankle lies on the ankle
joint, the foot is only moved (it stays flat). Vertices follow by their weights, so a skirt on the pelvis stays.
Measured on LOD0, applied to all LODs. Run it after bl_hd_finish.py / the grip and BEFORE bl_hd_feet.py. A file that
has been done is left alone (scene["hd_knees"]); --force does it again. Legs that need less than --min degrees stay.
"""
import math
import os
import re
import sys

import bpy
import numpy as np
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402

FOOT = re.compile(r"ANKLE|HEE|FOO")


def bone_fit(a, b, a2, b2):
    """Matrix that takes the line a-b to a2-b2: turn by the smallest angle, stretch along the line only."""
    d, e = b - a, b2 - a2
    q = d.rotation_difference(e).to_matrix().to_4x4()
    n = e.normalized()
    k = e.length / d.length
    s = Matrix.Identity(3)
    for i in range(3):
        for j in range(3):
            s[i][j] += (k - 1) * n[i] * n[j]
    return Matrix.Translation(a2) @ s.to_4x4() @ q @ Matrix.Translation(-a)


def run(args):
    blend = args[0]
    least = float(C.opt(args, "--min", "5"))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    if scene.get("hd_knees") and "--force" not in args:
        return "knees: done before, nothing changed"
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    head = lambda b: arm.matrix_world @ b.head_local
    feet = [b for b in arm.data.bones if FOOT.search(b.name) and b.parent and b.parent.parent]
    hd = lods[0]
    names = {g.index: g.name for g in hd.vertex_groups}
    P = np.array([(hd.matrix_world @ v.co)[:] for v in hd.data.vertices])
    out, mats = [], {}
    for f in feet:
        knee, hip = f.parent, f.parent.parent
        below = {f.name} | {c.name for c in f.children_recursive}
        line = {hip.name, knee.name} | below
        w = np.zeros(len(P))
        for v in hd.data.vertices:
            tot = sum(g.weight for g in v.groups if names[g.group] != "SWAY")
            if tot > 0:
                w[v.index] = sum(g.weight for g in v.groups if names[g.group] in line) / tot
        H, K, A = head(hip), head(knee), head(f)

        def middle(z):
            m = (w > 0.9) & (abs(P[:, 2] - z) < 0.06)
            if m.sum() < 12:
                return None
            q = P[m]
            return Vector((*((q.min(0) + q.max(0)) / 2)[:2], z))
        Kh, Ah = middle(K.z), middle(A.z + 0.2)   # above the instep: at the joint's height the slice holds the foot
        if Kh is None or Ah is None:
            out.append("knees: %s: no leg section found, left alone" % hip.name)
            continue
        Ah.z = A.z
        # --side <share>: how far the leg is moved sideways onto the joints (the knee's hinge runs sideways, so an offset there
        # does no harm; all the way made slim figures bow-legged)
        side = float(C.opt(args, "--side", "1"))
        K, A = K.copy(), A.copy()
        K.x, A.x = Kh.x + side * (K.x - Kh.x), Ah.x + side * (A.x - Ah.x)
        bend = lambda h, k, a: math.degrees((k - h).angle(a - k))
        was, want = bend(H, Kh, Ah), bend(H, K, A)
        out.append("knees: %s: HD knee bend %.0f deg, skeleton %.0f; knee moves %.2f, ankle %.2f" % (
            hip.name, was, want, (K - Kh).length, (A - Ah).length))
        if abs(want - was) < least:
            continue
        mats[hip.name] = bone_fit(H, Kh, H, K)
        mats[knee.name] = bone_fit(Kh, Ah, K, A)
        for n in below:
            mats[n] = Matrix.Translation(A - Ah)
        for c in knee.children_recursive:
            mats.setdefault(c.name, mats[knee.name])
        for c in hip.children_recursive:
            mats.setdefault(c.name, mats[hip.name])
    if mats and "--dry" not in args:
        for o in lods:
            names = {g.index: g.name for g in o.vertex_groups}
            mw, mwi = o.matrix_world, o.matrix_world.inverted()
            for v in o.data.vertices:
                gs = [(names[g.group], g.weight) for g in v.groups if names[g.group] != "SWAY" and g.weight > 0]
                tot = sum(x for _, x in gs)
                if tot <= 0 or not any(n in mats for n, _ in gs):
                    continue
                p = mw @ v.co
                q = Vector((0, 0, 0))
                for n, x in gs:
                    q += (x / tot) * ((mats[n] @ p) if n in mats else p)
                v.co = mwi @ q
            o.data.update()
        scene["hd_knees"] = 1
        bpy.ops.wm.save_mainfile()
    return "\n".join(out)


if "bl_hd_knees.py" in " ".join(sys.argv):
    C.main(run)
