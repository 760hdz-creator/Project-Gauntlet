"""Bone weights that keep the skin's length in every animation (step 1 and 3 of relax_weights.py).

    blender_run.py bl_relax.py <hd.blend> <game> <io.npz> dump     LOD0 in the A pose, its edges, weights, the bones of every 3rd frame
    blender_run.py bl_relax.py <hd.blend> <game> <io.npz> apply    writes the solved weights (key "w1") into all LODs; the A pose keeps its shape

Run it after bl_hd_finish.py and before post_grip.sh (the hands are built anew there).
"""
import os
import sys

import bpy
import numpy as np
from mathutils import kdtree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_refviews as R  # noqa: E402
import gdl_anim as A  # noqa: E402


def verts(ob):
    v = np.empty(len(ob.data.vertices) * 3, np.float64)
    ob.data.vertices.foreach_get("co", v)
    return v.reshape(-1, 3)


def weights(ob, names):
    idx = {b: k for k, b in enumerate(names)}
    g2 = {g.index: idx[g.name] for g in ob.vertex_groups if g.name in idx}
    w = np.zeros((len(ob.data.vertices), len(names)))
    for v in ob.data.vertices:
        for g in v.groups:
            if g.group in g2:
                w[v.index, g2[g.group]] = g.weight
    return w / np.maximum(w.sum(1, keepdims=True), 1e-9)


def skin(v, w, M):
    b = np.einsum("nb,bij->nij", w, M)
    return np.einsum("nij,nj->ni", b[:, :3, :3], v) + b[:, :3, 3]


def unskin(v, w, M):
    b = np.einsum("nb,bij->nij", w, M)
    return np.linalg.solve(b[:, :3, :3], (v - b[:, :3, 3])[..., None])[..., 0]


def run(args):
    blend, game, io, what = args[:4]
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = ch.armature = next(o for o in scene.objects if o.type == 'ARMATURE')
    names = ch.bone_names = [n.name for n in ch.nodes]
    ch.rest_world = [K.conv_matrix(m) for m in A.world_matrices(K.rest_pose(ch), ch.nodes)]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else K.Matrix.Identity(4)).inverted() @ m) for n, m in zip(ch.nodes, ch.rest_world)]
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    if what == "dump":
        R.apply_apose(ch)
        bpy.context.view_layer.update()
        mats = np.array([np.array(arm.pose.bones[b].matrix @ arm.pose.bones[b].bone.matrix_local.inverted()) for b in names])
        inv = [np.array(m.inverted()) for m in ch.rest_world]
        rest = np.array([np.array(m) for m in ch.rest_world])
        o = lods[0]
        w = weights(o, names)
        J = np.einsum("bij,bj->bi", mats[:, :3], rest[:, :, 3])        # the joints in the A pose
        F, tag = [], []
        for seq in ch.anim_tree.sequences:
            for f in np.arange(0, max(1, seq.num_frames), 3):
                F.append([np.array(K.conv_matrix(m)) @ i for m, i in zip(A.world_matrices(A.sample(seq, ch.nodes, float(f)), ch.nodes), inv)])
                tag.append("%s:%d" % (seq.name, f))
        e = np.array([x.vertices[:] for x in o.data.edges])
        o.data.calc_loop_triangles()
        f = np.array([t.vertices[:] for t in o.data.loop_triangles])
        rigid = np.zeros(len(w), np.int32)
        if "rigid" in o.data.attributes:
            o.data.attributes["rigid"].data.foreach_get("value", rigid)
        np.savez(io, v=skin(verts(o), w, mats), w=w, e=e, f=f, amat=mats, frames=np.array(F, np.float32), tag=tag, names=names, rigid=rigid > 0, joints=J)
        return "dumped %d vertices, %d frames" % (len(w), len(F))
    with np.load(io) as z:                                      # once: an open npz reads the file again at every access
        d = {k: z[k] for k in z.files if k != "frames"}
    M, w1 = d["amat"], d["w1"]
    p0 = d["v"]
    kd = kdtree.KDTree(len(p0))
    for i, p in enumerate(p0):
        kd.insert(p, i)
    kd.balance()
    for k, o in enumerate(lods):
        w = weights(o, names)
        a = skin(verts(o), w, M)
        if k == 0:
            assert len(w) == len(w1)
            new = w1
            if "v1" in d:
                a = d["v1"]
        else:                                                       # the coarser meshes take the weights of the places beside them
            new = np.zeros_like(w)
            if "v1" in d:                                            # a tidied rim: the coarse mesh moves along
                a = a + (d["v1"] - p0)[[kd.find(p)[1] for p in a]]
            for i, p in enumerate(a):
                for _, j, r in kd.find_n(p, 12):                    # a shield beside the leg does not take the leg's: like old weights only
                    new[i] += w1[j] / (r + 1e-3) ** 2 * np.exp(-6 * np.abs(w[i] - d["w"][j]).sum())
            np.put_along_axis(new, np.argsort(-new, 1)[:, 4:], 0, 1)
            new /= new.sum(1, keepdims=True)
        sw = o.vertex_groups.get("SWAY")
        if sw is not None and "arm" in d and d["arm"].any():             # arm skin that was taken for hair does not sway
            m = d["arm"] if k == 0 else d["arm"][[kd.find(p)[1] for p in a]]
            sw.remove([int(i) for i in np.nonzero(m)[0]])
        o.data.vertices.foreach_set("co", unskin(a, new, M).astype(np.float32).ravel())
        o.data.update()
        for b, nm in enumerate(names):
            g = o.vertex_groups.get(nm)
            old = np.nonzero(w[:, b])[0]
            if g is not None and len(old):
                g.remove([int(i) for i in old])
            nz = np.nonzero(new[:, b] > 1e-4)[0]
            if len(nz) and g is None:
                g = o.vertex_groups.new(name=nm)
            for i in nz:
                g.add([int(i)], float(new[i, b]), 'REPLACE')
    np.save(os.path.join(os.path.dirname(blend), "weights.npy"), w1.astype(np.float32))
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    bpy.ops.wm.open_mainfile(filepath=blend)                      # read back: the file must hold the solved weights
    o = sorted((o for o in bpy.context.scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)[0]
    off = np.abs(weights(o, names) - w1).max()
    assert off < 0.01, "saved weights differ from the solved ones by %.3f" % off
    return "relax: applied and read back, largest difference %.4f" % off


if "bl_relax.py" in " ".join(sys.argv):
    C.main(run)
