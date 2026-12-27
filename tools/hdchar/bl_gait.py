"""Preview of the softer walk of the HD models: the swinging leg's knee bends less and its thigh comes forward.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_gait.py <hd.blend> <game> <out folder> [--seqs WALK1,WALK2]
        [--bend 40] [--keep 0.4] [--lift 0.35] [--toe 0.25] [--az 90] [--sub 2] [--off]

The game's WALK is its RUN played slower: the shin kicks up behind to the horizontal while the thigh hardly comes forward.
Rule per leg, from the angle between thigh and shin (k, degrees): what is over --bend is kept by --keep, the thigh turns
forward by --lift of it, the foot up by --toe of it. A leg that carries the body is bent less than --bend: untouched.

Only the Archer's walk is made like that. The other classes have a real walk; what they share is the shin that kicks up
behind in the RUN. Their rule (--kick 50) looks at how far the shin stands behind the vertical, counts only what is over
--kick, and only as far as the foot is above the other foot (0 at 5 percent of the leg's length, all at 25 percent).
"""
import math
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402

_local = A.local_matrix
A.local_matrix = lambda v: v if isinstance(v, list) else _local(v)      # gait() gives finished matrices

LEGS = (("L_HIP", "L_KNEE", "L_ANKLE"), ("R_HIP", "R_KNEE", "R_ANKLE"))


def legs(nodes):
    """[hip, knee, ankle] node numbers of the left and the right leg, for both kinds of skeleton."""
    nm = [n.name for n in nodes]
    if "L_HIP" in nm:
        return [[nm.index(x) for x in g] for g in LEGS]
    res = []
    for s in ("LEFTUPPERLEG", "RIGHTUPPERLEG"):
        i, leg = next(j for j, x in enumerate(nm) if x.startswith(s)), []
        for _ in range(3):
            i = next(j for j, n in enumerate(nodes) if n.parent == i and not n.name.startswith(("RIBB", "XS_")))
            leg.append(i)
        res.append(leg)
    return res


def gait(pose, nodes, bend, keep, lift, toe, kick=0):
    w = [Matrix(m).transposed() for m in A.world_matrices(pose, nodes)]          # column vectors
    out = list(w)
    kids = lambda r: [i for i in range(len(nodes)) if _under(nodes, i, r)]
    L = legs(nodes)
    foot = [w[g[2]].translation.y for g in L]
    for g, (h, k, a) in enumerate(L):
        H, N, F = (w[i].translation.copy() for i in (h, k, a))
        t = math.degrees(math.atan2(N.z - H.z, H.y - N.y))
        s = math.degrees(math.atan2(F.z - N.z, N.y - F.y))
        over = ((t - s) % 360) - bend
        if kick:
            x = min(1, max(0, ((foot[g] - foot[1 - g]) / ((N - H).length + (F - N).length) - 0.05) / 0.2))
            over = (((-s) % 360) - kick) * x * x * (3 - 2 * x) if (-s) % 360 < 180 else 0
        if over <= 0 or over > 180:
            continue
        # turning forward (toward +z) of a hanging leg is a negative turn about +x
        turn = lambda deg, at: Matrix.Translation(at) @ Matrix.Rotation(math.radians(-deg), 4, 'X') @ Matrix.Translation(-at)
        T = turn(lift * over, H)
        S = turn((1 - keep) * over, T @ N) @ T
        O = turn(toe * over, S @ F) @ S
        for i in kids(h):
            out[i] = T @ w[i]
        for i in kids(k):
            out[i] = S @ w[i]
        for i in kids(a):
            out[i] = O @ w[i]
    loc = []
    for i, n in enumerate(nodes):
        m = out[i] if n.parent < 0 else out[n.parent].inverted() @ out[i]
        loc.append([list(r) for r in m.transposed()])
    return loc


def _under(nodes, i, r):
    while i >= 0:
        if i == r:
            return True
        i = nodes[i].parent
    return False


def run(args):
    blend, game, out = args[:3]
    f = lambda n, d: float(C.opt(args, n, d))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    ch.armature = arm
    ch.bone_names = [n.name for n in ch.nodes]
    ch.rest_world = [K.conv_matrix(m) for m in A.world_matrices(K.rest_pose(ch), ch.nodes)]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else K.Matrix.Identity(4)).inverted() @ m)
                     for n, m in zip(ch.nodes, ch.rest_world)]
    orig = bpy.data.collections["original"]
    lo, hi = C.bounds(list(orig.objects))
    orig.hide_render = True
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    for o in lods:
        o.hide_render = o is not lods[0]
    for o in scene.objects:
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
    cam = C.studio(scene, res=(360, 440))
    scene.render.engine = 'BLENDER_EEVEE'
    os.makedirs(out, exist_ok=True)
    sub, k = int(f("--sub", "2")), 0
    for name in C.opt(args, "--seqs", "WALK1,WALK2").split(","):
        seq = ch.anim_tree.find_sequence(name)
        for i in range(seq.num_frames * sub):
            pose = A.sample(seq, ch.nodes, i / sub)
            if "--off" not in args:
                pose = gait(pose, ch.nodes, f("--bend", "40"), f("--keep", "0.4"), f("--lift", "0.35"), f("--toe", "0.25"),
                            f("--kick", "0" if ch.cls == "ARC" else "50"))
            K.apply_pose(ch, pose)
            C.aim(cam, lo, hi, f("--az", "90"), 8, center=(lo + hi) / 2 + Vector((0, 0, 0.1)), size=(hi - lo).length * 0.62)
            C.render(scene, os.path.join(out, "%03d.png" % k))
            k += 1
    return "%d frames in %s" % (k, out)


if "bl_gait.py" in " ".join(sys.argv):
    C.main(run)
