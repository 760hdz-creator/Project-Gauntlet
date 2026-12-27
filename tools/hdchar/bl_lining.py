"""Puts the inner layer of a hanging cloth back behind the outer one and lets both move alike (no lining that pokes through).

    blender_run.py bl_lining.py <hd.blend> <front|back> <x0> <x1> <z0> <z1> [<front|back> <x0> <x1> <z0> <z1> ...]

Rest pose, metres of the scene. The outer layer is the surface turned to that side that is joined to its first
point in the middle of the box, inside the box. Vertices turned the other way that lie
less than BEHIND behind it, or in front of it, belong to the lining: they go at least GAP behind it and take the outer layer's weights at that
place. Rim vertices keep their place and take the same weights. All LODs. The painted outer layer does not move.
"""
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Vector
from mathutils.bvhtree import BVHTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402

GAP, NEAR, BEHIND, RIM, CUT, TUCK = 0.018, 0.12, 0.05, 0.012, 0.5, 0.012


def sheet(f, cand, v, s, x, z):
    """The faces of cand joined edge to edge to the first one met at x, z: the cloth without the legs beside it."""
    if not len(cand):
        return cand
    tree = BVHTree.FromPolygons([tuple(p) for p in v], f[cand].tolist())
    _, _, k, _ = tree.ray_cast(Vector((x, s * 20, z)), Vector((0, -s, 0)))
    if k is None:
        return cand[:0]
    by = {}
    for j, t in enumerate(f[cand]):
        for a, b in ((0, 1), (1, 2), (2, 0)):
            by.setdefault(tuple(sorted((int(t[a]), int(t[b])))), []).append(j)
    near = [[] for _ in cand]
    for q in by.values():
        for a in q:
            near[a] += [b for b in q if b != a]
    seen, todo = {k}, [k]
    while todo:
        for b in near[todo.pop()]:
            if b not in seen:
                seen.add(b)
                todo.append(b)
    return cand[sorted(seen)]


def apart0(w, a, b):
    return sum(abs(w[a].get(g, 0) - w[b].get(g, 0)) for g in set(w[a]) | set(w[b]))


def lining(o, side, x0, x1, z0, z1):
    me = o.data
    me.calc_loop_triangles()
    f = np.array([t.vertices[:] for t in me.loop_triangles])
    v = np.empty(len(me.vertices) * 3)
    me.vertices.foreach_get("co", v)
    M = np.array(o.matrix_world)
    v = v.reshape(-1, 3) @ M[:3, :3].T + M[:3, 3]
    s = -1.0 if side == "front" else 1.0          # the side the viewer stands on
    n = np.cross(v[f[:, 1]] - v[f[:, 0]], v[f[:, 2]] - v[f[:, 0]])
    vn = np.zeros_like(v)
    for k in range(3):
        np.add.at(vn, f[:, k], n)
    vn /= np.linalg.norm(vn, axis=1, keepdims=True) + 1e-12
    n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-12
    c = v[f].mean(1)
    cand = np.where((n[:, 1] * s > 0.05) & (c[:, 0] > x0) & (c[:, 0] < x1) & (c[:, 2] > z0) & (c[:, 2] < z1) & (c[:, 1] * s > 0))[0]
    out = sheet(f, cand, v, s, (x0 + x1) / 2, (z0 + z1) / 2)
    if not len(out):
        return "%s %s: NO CLOTH FOUND" % (o.name[-4:], side)
    tree = BVHTree.FromPolygons([tuple(p) for p in v], f[out].tolist())
    box = np.where((v[:, 0] > x0) & (v[:, 0] < x1) & (v[:, 2] > z0) & (v[:, 2] < z1) & (vn[:, 1] * s < 0.15) & (v[:, 1] * s > 0))[0]     # only that half of the body
    arm = next(a for a in bpy.context.scene.objects if a.type == 'ARMATURE')
    bone = {g.index for g in o.vertex_groups if g.name in arm.data.bones}      # other groups hold hair and hand marks: not touched
    old = [{g.group: g.weight for g in p.groups if g.group in bone and g.weight > 0} for p in me.vertices]
    moved, same, done = 0, 0, set()
    place = [p.co.copy() for p in me.vertices]
    inv = np.linalg.inv(M)
    for i in box:
        i = int(i)
        h, _, k, _ = tree.ray_cast(Vector((v[i, 0], s * 20, v[i, 2])), Vector((0, -s, 0)))
        inner = vn[i, 1] * s < -0.15
        if h is None or not inner:
            h, _, k, d = tree.find_nearest(Vector(v[i]), RIM)
            if h is None:
                continue
        depth = (h.y - v[i, 1]) * s               # how far behind the outer layer
        if not -NEAR < depth < BEHIND:          # further behind: a leg
            continue
        t = f[out[k]]
        a, b, c = v[t]
        q = np.linalg.lstsq(np.c_[b - a, c - a], np.array(h) - a, rcond=None)[0]
        w = np.array([1 - q.sum(), q[0], q[1]]).clip(0, 1)
        w /= w.sum()
        mix = {}
        for q, u in zip(t, w):
            for g, x in old[int(q)].items():
                mix[g] = mix.get(g, 0) + x * u
        top = sorted(mix.items(), key=lambda p: -p[1])[:4]
        tot = sum(x for _, x in top)
        for g in old[i]:
            o.vertex_groups[g].remove([i])
        for g, x in top:
            o.vertex_groups[g].add([i], x / tot, 'REPLACE')
        same += 1
        done.add(i)
        if inner and depth < GAP:
            p = np.array([v[i, 0], h.y - s * GAP, v[i, 2], 1.0])
            me.vertices[i].co = (inv @ p)[:3]
            moved += 1
    me.update()
    # generated meshes fuse the lining to the leg behind it: faces between two points that now move differently are separated
    new = [{g.group: g.weight for g in p.groups if g.group in bone} for p in me.vertices]

    bm = bmesh.new()
    bm.from_mesh(me)
    cut = [p for p in bm.faces if any(q.index in done for q in p.verts) and max(apart0(new, e.verts[0].index, e.verts[1].index) for e in p.edges) > CUT]
    cut = [p for p in cut if max(apart0(old, e.verts[0].index, e.verts[1].index) for e in p.edges) < CUT]
    ncut, twin = len(cut), {}                 # those faces stay with the leg: they get their own points with the old weights, tucked in behind the lining
    for q in {q for p in cut for q in p.verts if q.index in done}:
        w = M[:3, :3] @ np.array(place[q.index]) + M[:3, 3]
        w[1] = s * min(s * w[1], s * (M[:3, :3] @ np.array(me.vertices[q.index].co) + M[:3, 3])[1] - TUCK)
        twin[q] = bm.verts.new((inv @ np.append(w, 1.0))[:3], q)
    for p in cut:
        n1 = bm.faces.new([twin.get(q, q) for q in p.verts], p)
        for x, y in zip(n1.loops, p.loops):
            x.copy_from(y)
    source = {w: q.index for q, w in twin.items()}
    bmesh.ops.delete(bm, geom=cut, context='FACES')
    bm.verts.index_update()
    source = {w.index: i for w, i in source.items()}
    bm.to_mesh(me)
    bm.free()
    for i, j in source.items():
        for g in bone:
            o.vertex_groups[g].remove([i])
        for g, x in old[j].items():
            o.vertex_groups[g].add([i], x, 'REPLACE')
    me.update()
    return "%s %s: %d moved back, %d move with the outer layer, %d faces given back to the leg" % (o.name[-4:], side, moved, same, ncut)


def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0])
    r = []
    for o in bpy.context.scene.objects:
        if o.name.startswith("HD_") and "_LOD" in o.name:
            for k in range(1, len(args) - 4, 5):
                r.append(lining(o, args[k], *map(float, args[k + 1:k + 5])))
    bpy.ops.wm.save_mainfile()
    return "lining: " + "; ".join(r)


if "bl_lining.py" in " ".join(sys.argv):
    C.main(run)
