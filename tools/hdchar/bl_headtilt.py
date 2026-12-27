"""Tips the HD head back so that it sits on the head bone like the original's head (generated heads look slightly down).

    blender_run.py bl_headtilt.py <hd.blend> <degrees> [--tall F] [--full Z] [--none Z]

Turns about the head joint. Everything above --full (default: joint - 0.14, just below the chin) turns by the whole angle, so the face
stays one stiff piece; hair and ribbons hanging below fade out down to --none (default: joint - 0.65). Only skin of the HEAD bone moves.
Run it once per build, after relax.sh: angle and height are stored in the scene and a second run applies the difference only.
--tall 1.08 makes the head 8 percent taller, measured from the chin up (portraits have longer faces than some generated heads).
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    blend, want = args[0], float(args[1])
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    turn = want - float(scene.get("headtilt", 0.0))
    tall = float(C.opt(args, "--tall", "1"))
    grow = tall / float(scene.get("headtall", 1.0)) - 1
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    J = np.array(arm.matrix_world @ arm.data.bones["HEAD"].head_local)
    full, none = float(C.opt(args, "--full", str(J[2] - 0.14))), float(C.opt(args, "--none", str(J[2] - 0.65)))
    n = 0
    for o in scene.objects:
        if not (o.name.startswith("HD_") and "_LOD" in o.name):
            continue
        g = o.vertex_groups["HEAD"].index
        w = np.array([next((x.weight for x in v.groups if x.group == g), 0.0) for v in o.data.vertices])
        v = np.empty(len(w) * 3)
        o.data.vertices.foreach_get("co", v)
        W = np.array(o.matrix_world)
        v = v.reshape(-1, 3) @ W[:3, :3].T + W[:3, 3]
        t = np.clip((v[:, 2] - none) / (full - none), 0, 1)
        a = -np.radians(turn) * w * t * t * (3 - 2 * t)
        v[:, 2] += grow * w * np.maximum(v[:, 2] - full, 0)          # before the turn: along the face
        q = v - J
        y, z = q[:, 1] * np.cos(a) - q[:, 2] * np.sin(a), q[:, 1] * np.sin(a) + q[:, 2] * np.cos(a)
        v = np.c_[v[:, 0], y + J[1], z + J[2]]
        o.data.vertices.foreach_set("co", ((v - W[:3, 3]) @ np.linalg.inv(W[:3, :3]).T).ravel())
        o.data.update()
        n += int((np.abs(a) > 1e-4).sum())
    scene["headtilt"], scene["headtall"] = want, tall
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    return "headtilt: %.0f degrees about z %.2f, %d vertices moved, custom normals: %s" % (want, J[2], n, any(o.type == 'MESH' and o.name.startswith("HD_") and o.data.has_custom_normals for o in scene.objects))


if "bl_headtilt.py" in " ".join(sys.argv):
    C.main(run)
