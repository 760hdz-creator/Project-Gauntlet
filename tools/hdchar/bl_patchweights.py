"""A new cloth piece moves like the cloth it is sewn to: its points take the bone weights of the older cloth touching it, by height.
blender_run.py bl_patchweights.py <hd.blend> <X0,Y0,X1,Y1> [...]   boxes = the piece's places in the texture (4096 px, from the top). All LODs.
Called by portrait_relite.sh when work/patchweights.txt exists (one box per line)."""
import os, sys
import bpy, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0]); box = [[float(q) / 4096 for q in a.split(",")] for a in args[1:]]; out = []
    for ob in bpy.data.objects:
        if ob.type != "MESH" or not ob.name.startswith("HD_") or "_LOD" not in ob.name: continue
        me = ob.data; n = len(me.vertices); uv = me.uv_layers.active.data; new = np.zeros(n, bool); old = np.zeros(n, bool)
        for l in me.loops:
            u, w = uv[l.index].uv[0], 1 - uv[l.index].uv[1]; hit = any(b[0] <= u <= b[2] and b[1] <= w <= b[3] for b in box); (new if hit else old)[l.vertex_index] = True
        new &= ~old; P = np.array([v.co for v in me.vertices]); W = np.zeros((n, len(ob.vertex_groups)))
        for v in me.vertices:
            for g in v.groups: W[v.index, g.group] = g.weight
        N = np.where(new)[0]; O = np.where(~new)[0]; h = float(np.ptp(P[:, 2]))
        if not len(N): out.append(ob.name + " no piece"); continue
        near = O[[np.linalg.norm(P[N] - P[i], axis=1).min() < .006 * h for i in O]]
        assert len(near) > 3, "%s: %d points of old cloth touch the piece" % (ob.name, len(near))
        for i in N:
            q = P[near] - P[i]; e = -(q[:, 2] / (.008 * h)) ** 2 / 2 - ((q[:, :2] ** 2).sum(1)) / (.05 * h) ** 2 / 2; k = np.exp(e - e.max()); w = (k[:, None] * W[near]).sum(0) / k.sum()
            w[w < .01] = 0; w /= w.sum()
            for g in ob.vertex_groups:
                if w[g.index] > 0: g.add([int(i)], float(w[g.index]), "REPLACE")
                elif W[i, g.index] > 0: g.remove([int(i)])
        out.append("%s piece %d, old cloth %d" % (ob.name, len(N), len(near)))
    bpy.ops.wm.save_as_mainfile(filepath=args[0]); return "; ".join(out)
C.main(run)
