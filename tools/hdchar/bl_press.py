"""Presses a stray sliver of mesh flat onto the body (generated meshes keep small shards that stick out in some poses).

    blender_run.py bl_press.py <hd.blend> <x0> <x1> <y0> <y1> <z0> <z1> <limit>

Rest pose, metres of the scene. Vertices inside the box with y above <limit> (behind the leg) move to the limit, keeping 5 percent of their
depth so that no triangle collapses, and take the mean weights of the skin of the box that was already below the limit. All LODs.
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0])
    x0, x1, y0, y1, z0, z1, lim = map(float, args[1:8])
    out = []
    for o in bpy.context.scene.objects:
        if not (o.name.startswith("HD_") and "_LOD" in o.name):
            continue
        v = np.empty(len(o.data.vertices) * 3)
        o.data.vertices.foreach_get("co", v)
        W = np.array(o.matrix_world)
        v = v.reshape(-1, 3) @ W[:3, :3].T + W[:3, 3]
        box = (v[:, 0] > x0) & (v[:, 0] < x1) & (v[:, 1] > y0) & (v[:, 1] < y1) & (v[:, 2] > z0) & (v[:, 2] < z1)
        bad, ok = np.where(box & (v[:, 1] > lim))[0], np.where(box & (v[:, 1] <= lim))[0]
        if len(bad) and len(ok):
            for i in bad:
                near = ok[np.argsort(np.linalg.norm(v[ok] - [v[i, 0], lim, v[i, 2]], axis=1))[:6]]
                mean = {}
                for k in near:
                    for g in o.data.vertices[int(k)].groups:
                        mean[g.group] = mean.get(g.group, 0) + g.weight / len(near)
                for g in o.vertex_groups:
                    g.remove([int(i)])
                for g, w in sorted(mean.items(), key=lambda t: -t[1])[:4]:
                    o.vertex_groups[g].add([int(i)], w, 'REPLACE')
            v[bad, 1] = lim + .05 * (v[bad, 1] - lim)
            o.data.vertices.foreach_set("co", ((v - W[:3, 3]) @ np.linalg.inv(W[:3, :3]).T).ravel())
            o.data.update()
        out.append("%s %d of %d" % (o.name, len(bad), box.sum()))
    bpy.ops.wm.save_as_mainfile(filepath=args[0])
    return "press: " + ", ".join(out)


if "bl_press.py" in " ".join(sys.argv):
    C.main(run)
