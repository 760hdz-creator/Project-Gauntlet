"""Where does a character's surface stretch? Every sequence, every 2nd frame, measured on LOD0.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_stretch.py <hd.blend> <game> <out.png> [--top 10] [--step 2]

An edge counts when it is more than 2.2 times its rest length and longer than 0.07 units; a frame's score is the
summed extra length. Prints the worst frames with the bones and rest position of the stretched edges, and writes a sheet
with the worst frame of each sequence, seen from the side the stretched surface faces.
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402
import bl_compare as B  # noqa: E402


def run(args):
    blend, game, out = args[:3]
    top, step = int(C.opt(args, "--top", "10")), float(C.opt(args, "--step", "2"))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    ch.armature = arm
    ch.bone_names = [n.name for n in ch.nodes]
    ch.rest_world = [K.conv_matrix(m) for m in A.world_matrices(K.rest_pose(ch), ch.nodes)]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else K.Matrix.Identity(4)).inverted() @ m)
                     for n, m in zip(ch.nodes, ch.rest_world)]
    hd = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)[0]
    me = hd.data
    n = len(me.vertices)
    co = np.empty(n * 3)
    me.vertices.foreach_get("co", co)
    mw = np.array(hd.matrix_world)
    V = np.c_[co.reshape(-1, 3), np.ones(n)] @ mw.T
    names = [g.name for g in hd.vertex_groups]
    W = np.zeros((n, len(ch.bone_names)))
    idx = {b: k for k, b in enumerate(ch.bone_names)}
    for v in me.vertices:
        for g in v.groups:
            if names[g.group] in idx:
                W[v.index, idx[names[g.group]]] += g.weight
    W /= np.maximum(W.sum(1, keepdims=True), 1e-9)
    e = np.empty(len(me.edges) * 2, np.int64)
    me.edges.foreach_get("vertices", e)
    e = e.reshape(-1, 2)
    nr = np.empty(n * 3)
    me.vertices.foreach_get("normal", nr)
    nr = nr.reshape(-1, 3)
    L0 = np.linalg.norm(V[e[:, 0], :3] - V[e[:, 1], :3], axis=1)
    inv = [np.array(m.inverted()) for m in ch.rest_world]
    used = np.where(W.max(0) > 0)[0]
    WV = {b: W[:, b:b + 1] * V for b in used}
    rows = []
    for seq in ch.anim_tree.sequences:
        best = None
        for f in np.arange(0, max(1, seq.num_frames), step):
            M = [np.array(K.conv_matrix(m)) for m in A.world_matrices(A.sample(seq, ch.nodes, float(f)), ch.nodes)]
            P = np.zeros((n, 4))
            for b in used:
                P += WV[b] @ (M[b] @ inv[b]).T
            L = np.linalg.norm(P[e[:, 0], :3] - P[e[:, 1], :3], axis=1)
            bad = (L > 2.2 * L0) & (L > 0.07)
            s = float((L - L0)[bad].sum())
            if best is None or s > best[0]:
                best = (s, float(f), bad, M)
        rows.append((best[0], seq.name, best[1], best[2], best[3]))
    rows.sort(key=lambda r: -r[0])
    tag = "%s %s" % (scene["gdl_cls"], scene["gdl_variant"])
    C.log("STRETCH %s total %.0f" % (tag, sum(r[0] for r in rows)))
    for s, name, f, bad, M in rows[:top]:
        v = np.unique(e[bad])
        if not len(v):
            continue
        # by region: the two strongest bones of each stretched vertex
        o = np.sort(np.argsort(-W[v], 1)[:, :2], 1)
        o[W[v].max(1) > 0.98] = np.argmax(W[v], 1)[W[v].max(1) > 0.98][:, None]
        k, c = np.unique(o, axis=0, return_counts=True)
        t = []
        for q in np.argsort(-c)[:4]:
            z = v[(o == k[q]).all(1)]
            t.append("%s/%s %d at %s" % (ch.bone_names[k[q][0]], ch.bone_names[k[q][1]], c[q], np.round(V[z, :3].mean(0), 1)))
        C.log("  %6.1f %s:%d  %s" % (s, name, f, "; ".join(t)))
    for o in scene.objects:
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
    cam = C.studio(scene, res=(520, 620))
    scene.render.engine = 'BLENDER_EEVEE'
    for o in scene.objects:
        if o.type == 'MESH':
            o.hide_render = o is not hd
    ps = []
    for s, name, f, bad, M in rows[:top]:
        seq = ch.anim_tree.find_sequence(name)
        K.apply_pose(ch, A.sample(seq, ch.nodes, f))
        v = np.unique(e[bad])
        if not len(v):
            v = np.arange(n)
        d = np.zeros(3)
        P = np.zeros((n, 4))
        for b in used:
            P += WV[b] @ (M[b] @ inv[b]).T
            d += (W[v, b:b + 1] * nr[v]).sum(0) @ (M[b] @ inv[b])[:3, :3].T
        az = float(np.degrees(np.arctan2(d[0], -d[1])))
        lo, hi = B.Vector(P[:, :3].min(0)), B.Vector(P[:, :3].max(0))
        C.aim(cam, lo, hi, az, 10, center=(lo + hi) / 2, size=max((hi - lo)) * 1.12)
        p = "%s_%02d.png" % (out[:-4], len(ps))
        C.render(scene, p)
        ps.append(p)
    B.sheet(ps, out, 5)
    return "sheet " + out


if "bl_stretch.py" in " ".join(sys.argv):
    C.main(run)
