"""HD step 6: write the runtime files of an HD character (runtime/src/hdmesh.c reads them).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_gtm.py <hd.blend> <game> <models folder> [--tex 4096]
        [--variant YEL10] [--keep NODE,NODE]

Writes <models folder>/players/<cls>/<variant>.gtm and <variant>_<n>.png (one picture per piece: body, tunic, ...).
--keep: nodes whose original object the game goes on drawing (an effect card, a rigid part that is not in the HD
mesh): their object name is left empty, so the runtime does not replace them.
--variant: file name of another variant that uses the same mesh (a tier built with bl_retex.py); the bones' object
names are then read from that variant.

File (little endian):
    "GTM3", u32 bones, u32 lods, u32 pictures
    bones:  char name[16], char object[24], float rest[3], i32 parent
            object = name of the bank object the bone's node draws ("" = none); rest = rest position, game axes
    per lod: u32 vertices, u32 indices, u32 pieces
             pieces: u32 first vertex, vertices, first index, indices, picture
             vertices: float pos[3], normal[3], uv[2], u8 bone[4], u8 weight[4] (sum 255, heaviest first)
             indices: u32, three per triangle, counted from the lod's first vertex
             sway: u8 per vertex (GTM3): how far hair may move, 255 = the largest sway
    after the lods (GTM3): i32 sway bone (-1 = none), float centre[3] (rest, game axes: the point of the head
             whose motion drives the hair), float largest sway
Game axes: (x, y, z) = (-bx, bz, -by) of Blender's; v is counted from the top of the picture.
"""
import os
import struct
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402


def base_image(mat):
    for n in mat.node_tree.nodes:
        if n.type == 'BSDF_PRINCIPLED':
            for l in n.inputs["Base Color"].links:
                node = l.from_node
                while node and node.type != 'TEX_IMAGE':      # a mix or colour node in between: follow its first input
                    ins = [i for i in node.inputs if i.links]
                    node = ins[0].links[0].from_node if ins else None
                if node:
                    return node.image
    return None


def mesh_arrays(ob, names):
    """Per material slot: vertices (pos, normal, uv, bones, weights) and triangles, split where uv or normal differ."""
    deps = bpy.context.evaluated_depsgraph_get()
    for m in ob.modifiers:
        if m.type == 'ARMATURE':
            m.show_viewport = False
    bpy.context.view_layer.update()
    me = ob.evaluated_get(deps).to_mesh()
    me.calc_loop_triangles()
    nl = len(me.loops)
    lv = np.empty(nl, np.int32)
    me.loops.foreach_get("vertex_index", lv)
    co = np.empty(len(me.vertices) * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3)
    mw = np.array(ob.matrix_world, np.float32)
    co = co @ mw[:3, :3].T + mw[:3, 3]
    nrm = np.empty(nl * 3, np.float32)
    me.corner_normals.foreach_get("vector", nrm)
    nrm = nrm.reshape(-1, 3) @ np.linalg.inv(mw[:3, :3])
    nrm /= np.linalg.norm(nrm, axis=1, keepdims=True) + 1e-12
    uv = np.empty(nl * 2, np.float32)
    me.uv_layers.active.data.foreach_get("uv", uv)
    uv = uv.reshape(-1, 2)
    tri = np.empty(len(me.loop_triangles) * 3, np.int32)
    me.loop_triangles.foreach_get("loops", tri)
    tri = tri.reshape(-1, 3)
    tmat = np.empty(len(me.loop_triangles), np.int32)
    me.loop_triangles.foreach_get("material_index", tmat)
    # weights: the four heaviest bones of a vertex, as bytes with sum 255
    gi = {g.index: names.index(g.name) for g in ob.vertex_groups if g.name in names}
    nvt = len(me.vertices)
    sway = np.zeros(nvt, np.float32)
    sg = ob.vertex_groups.get("SWAY")
    wb = np.zeros((nvt, 4), np.uint8)
    ww = np.zeros((nvt, 4), np.uint8)
    lost = 0
    for v in me.vertices:
        if sg is not None:
            for g in v.groups:
                if g.group == sg.index:
                    sway[v.index] = g.weight
        gs = sorted(((g.weight, gi[g.group]) for g in v.groups if g.group in gi and g.weight > 0), reverse=True)
        lost += max(0, len(gs) - 4)
        gs = gs[:4]
        if not gs:
            raise RuntimeError("vertex %d of %s has no weight" % (v.index, ob.name))
        s = sum(w for w, _ in gs)
        q = [int(round(w / s * 255)) for w, _ in gs]
        q[0] += 255 - sum(q)
        for k, (_, b) in enumerate(gs):
            wb[v.index, k], ww[v.index, k] = b, q[k]
    pieces = []
    for mi in sorted(set(tmat.tolist())):
        loops = tri[tmat == mi].ravel()
        key = np.concatenate([lv[loops, None].astype(np.float64), np.round(uv[loops], 6), np.round(nrm[loops], 4)], 1)
        _, first, inv = np.unique(key, axis=0, return_index=True, return_inverse=True)
        src = loops[first]
        vi = lv[src]
        p, n = co[vi], nrm[src]
        pos = np.stack([-p[:, 0], p[:, 2], -p[:, 1]], 1)
        nor = np.stack([-n[:, 0], n[:, 2], -n[:, 1]], 1)
        tex = np.stack([uv[src, 0], 1.0 - uv[src, 1]], 1)
        pieces.append({"mat": mi, "pos": pos.astype(np.float32), "nor": nor.astype(np.float32),
                       "uv": tex.astype(np.float32), "b": wb[vi], "w": ww[vi], "sway": np.clip(sway[vi] * 255, 0, 255).astype(np.uint8),
                       "idx": inv.reshape(-1).astype(np.uint32)})
    ob.evaluated_get(deps).to_mesh_clear()
    return pieces, lost


def run(args):
    blend, game, out = args[:3]
    size = int(C.opt(args, "--tex", "4096"))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    cls = scene["gdl_cls"]
    variant = C.opt(args, "--variant", scene["gdl_variant"])
    ch = K.load(game, cls, variant)
    names = [n.name for n in ch.nodes]
    world = A.world_matrices(K.rest_pose(ch), ch.nodes)
    lods = sorted((o for o in scene.objects if o.type == 'MESH' and o.name.startswith("HD_") and "_LOD" in o.name),
                  key=lambda o: o.name)[:3]
    folder = os.path.join(out, "players", cls.lower())
    os.makedirs(folder, exist_ok=True)
    stem = os.path.join(folder, variant.lower())
    # pictures: one per material of LOD0, the same order in every LOD (by material name)
    mats = [m for m in lods[0].data.materials]
    pics = {}
    for k, m in enumerate(mats):
        img = base_image(m)
        if img is None:
            raise RuntimeError("material %s has no base colour picture" % m.name)
        gp = os.path.join(os.path.dirname(bpy.path.abspath(img.filepath)), "basecolor_game.png")
        if os.path.basename(img.filepath) == "basecolor.png" and os.path.exists(gp):
            img = bpy.data.images.load(gp)             # hd_maps.py: the base colour with the folds shaded in
        c = img.copy()
        w, h = c.size
        s = min(1.0, size / max(w, h))
        if s < 1.0:
            c.scale(max(1, int(w * s)), max(1, int(h * s)))
        c.filepath_raw = "%s_%d.png" % (stem, k)
        c.file_format = 'PNG'
        c.save()
        pics[m.name] = k
        C.log("picture %d: %s %dx%d -> %dx%d" % (k, m.name, w, h, c.size[0], c.size[1]))
    used = set()
    keep = [x for x in (C.opt(args, "--keep") or "").split(",") if x]
    blob = []
    for ob in lods:
        pieces, lost = mesh_arrays(ob, names)
        nv = sum(len(p["pos"]) for p in pieces)
        ni = sum(len(p["idx"]) for p in pieces)
        head = struct.pack("<3I", nv, ni, len(pieces))
        vdat, idat, sdat, v0, i0 = [], [], [], 0, 0
        for p in pieces:
            pic = pics[ob.data.materials[p["mat"]].name]
            head += struct.pack("<5I", v0, len(p["pos"]), i0, len(p["idx"]), pic)
            rec = np.zeros(len(p["pos"]), np.dtype([("p", "<f4", 3), ("n", "<f4", 3), ("uv", "<f4", 2), ("b", "u1", 4), ("w", "u1", 4)]))
            rec["p"], rec["n"], rec["uv"], rec["b"], rec["w"] = p["pos"], p["nor"], p["uv"], p["b"], p["w"]
            vdat.append(rec.tobytes())
            idat.append((p["idx"] + v0).astype("<u4").tobytes())
            sdat.append(p["sway"].tobytes())
            used.update(np.unique(p["b"][p["w"] > 0]).tolist())
            v0 += len(p["pos"])
            i0 += len(p["idx"])
        blob.append(head + b"".join(vdat) + b"".join(idat) + b"".join(sdat))
        C.log("%s: %d vertices, %d triangles, %d pieces, %d weights dropped (more than 4 bones)" % (ob.name, nv, ni // 3, len(pieces), lost))
    with open(stem + ".gtm", "wb") as f:
        f.write(b"GTM3" + struct.pack("<3I", len(names), len(lods), len(mats)))
        no_obj = []
        for k, n in enumerate(ch.nodes):
            o = K.node_object(ch, k)
            oname = o.name if o is not None and any(p.strips for p in o.parts) else ""
            if n.name in keep:
                oname = ""
            if not oname and k in used:
                no_obj.append(n.name)
            t = world[k][3][:3] if len(world[k]) == 4 else world[k].translation
            f.write(struct.pack("<16s24s3fi", n.name.encode()[:15], oname.encode()[:23], float(t[0]), float(t[1]), float(t[2]), int(n.parent)))
        for b in blob:
            f.write(b)
        amp = float(scene.get("gdl_sway_amp", 0.0))
        if amp > 0 and "HEAD" in names:
            c = scene["gdl_sway_c"]
            f.write(struct.pack("<i4f", names.index("HEAD"), -float(c[0]), float(c[2]), -float(c[1]), amp))
        else:
            f.write(struct.pack("<i4f", -1, 0.0, 0.0, 0.0, 0.0))
    C.log("bones with weight and no object (matrix from the node tree): %s" % (", ".join(no_obj) or "none"))
    return "%s.gtm %d bytes" % (stem, os.path.getsize(stem + ".gtm"))


C.main(run)
