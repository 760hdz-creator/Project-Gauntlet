"""New texture places for some faces of LOD0, from uv_mirror.py.  blender_run.py bl_setuv.py <in.blend> <uv.npz> <all.obj> <out.blend>
A quad with a changed triangle is split into the two triangles of the obj; vertices and their order stay the same."""
import os, sys
import bpy, bmesh, numpy as np
from mathutils import kdtree
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0]); ob = bpy.data.objects["LOD0"]; me = ob.data; d = np.load(args[1]); mw = ob.matrix_world; nv = len(me.vertices)
    V, T, F = [], [], []
    for l in open(args[2]):
        if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
        elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
        elif l.startswith('f '): F.append([[int(q) - 1 for q in p.split('/')[:2]] for p in l.split()[1:4]])
    V, T, F = np.array(V), np.array(T), np.array(F)
    kd = kdtree.KDTree(nv)
    for v in me.vertices: kd.insert(mw @ v.co, v.index)
    kd.balance(); vm = {}
    def vert(i):
        if i not in vm:
            _, j, r = kd.find(V[i].tolist()); assert r < 1e-4, r; vm[i] = j
        return vm[i]
    tri = {tuple(np.round(P.mean(0), 5)) for P in d["pos"]}; cen = V[F[:, :, 0]].mean(1); moved = {i for i in range(len(F)) if tuple(np.round(cen[i], 5)) in tri}
    fv = [tuple(vert(k) for k in t[:, 0]) for t in F]; at = {}
    for i, t in enumerate(fv):
        for k in t: at.setdefault(k, set()).add(i)
    bm = bmesh.new(); bm.from_mesh(me); bm.verts.ensure_lookup_table(); uv = bm.loops.layers.uv.active; n = 0; done = set()
    for p in list(bm.faces):
        s = [v.index for v in p.verts]; ins = [i for i in set().union(*(at.get(k, set()) for k in s)) if set(fv[i]) <= set(s)]
        if not (set(ins) & moved): continue
        if len(ins) > len(s) - 2 == 2:                       # a fin beside the quad uses three of its corners too: take the two triangles that make up the quad
            ins = next(list(q) for q in ((i, j) for i in ins for j in ins if i < j) if len(set(fv[q[0]]) | set(fv[q[1]])) == 4 and len(set(fv[q[0]]) & {s[0], s[2]}) == 2 == len(set(fv[q[1]]) & {s[0], s[2]}) or len(set(fv[q[0]]) | set(fv[q[1]])) == 4 and len(set(fv[q[0]]) & {s[1], s[3]}) == 2 == len(set(fv[q[1]]) & {s[1], s[3]}))
        assert len(ins) == len(s) - 2, (len(ins), len(s)); mat, sm = p.material_index, p.smooth; bm.faces.remove(p)
        for i in ins:
            f = bm.faces.new([bm.verts[k] for k in fv[i]]); f.material_index = mat; f.smooth = sm; n += 1; done.add(i)
            for lp, (a, t) in zip(f.loops, F[i]): lp[uv].uv = T[t].tolist()
    assert moved <= done, len(moved - done); bm.to_mesh(me); bm.free(); me.update(); assert len(me.vertices) == nv
    bpy.ops.wm.save_as_mainfile(filepath=args[3]); return "triangles written %d (changed %d), vertices %d" % (n, len(moved), nv)
C.main(run)
