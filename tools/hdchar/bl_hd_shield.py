"""A drawn shield becomes its own solid piece of the HD model, on the shield arm.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_shield.py <game> <hd.blend> <shield.png> --share 0.35
        [--node L_ELBO] [--min-share 0.24] [--thick 0.05] [--bulge 0.06] [--gap 0]

The original shield (Valkyrie, Falconess) is a flat cut-out picture on the forearm object; the generated shape only
has a lump where the sheet showed the shield. Here the shield drawn in the sheet's profile view (hd_shieldcut.py:
picture with alpha = the outline) is built as a slab with that outline, slightly domed, the picture on its front, a
dark blurred copy of it on the back and the rim. It sits where the original shield sits: same centre, same plane,
long side the same way (top = the end that is up in READY:0), pushed out from the arm until its back clears the HD
forearm (and the lump). Height = --share of the model's height (the drawn proportion), at least --min-share.
Joined into every LOD as rigid geometry of the node, material shield_tex (work/shield_tex.png). Twice = no change.
"""
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402


def outline(alpha, n=96):
    """The outline of the picture's alpha as n points, picture coordinates 0..1 (x right, y up)."""
    import math
    h, w = alpha.shape
    cy, cx = np.argwhere(alpha > 127).mean(0)
    pts = []
    for k in range(n):
        a = 2 * math.pi * k / n
        dx, dy = math.cos(a), math.sin(a)
        r, last = 0.0, 0.0
        while True:
            x, y = cx + dx * r, cy + dy * r
            if not (0 <= x < w and 0 <= y < h):
                break
            if alpha[int(y), int(x)] > 127:
                last = r
            r += 0.5
        pts.append(((cx + dx * last) / w, 1.0 - (cy + dy * last) / h))
    return pts[::-1]            # counter-clockwise seen from the front (y is up here): the face looks out


def run(args):
    game, blend, pic = args[:3]
    node = C.opt(args, "--node", "L_ELBO")
    share = max(float(C.opt(args, "--share", "0.3")), float(C.opt(args, "--min-share", "0.24")))
    thick, bulge, gap = (float(C.opt(args, k, d)) for k, d in (("--thick", "0.05"), ("--bulge", "0.06"), ("--gap", "0.0")))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    ch.armature = arm
    ch.bone_names = [n.name for n in ch.nodes]
    world = A.world_matrices(K.rest_pose(ch), ch.nodes)
    ch.rest_world = [K.conv_matrix(m) for m in world]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else Matrix.Identity(4)).inverted() @ m)
                     for n, m in zip(ch.nodes, ch.rest_world)]
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    names = [n.name for n in ch.nodes]
    ho = K.node_object(ch, names.index(node))
    # the original shield: the flat parts of the node's object that reach far from the bone (two quads, front / back)
    P = None
    for part in ho.parts:
        ps = np.array([p for s in part.strips for p in s.pos])
        sv = np.linalg.svd(ps - ps.mean(0), compute_uv=False) if len(ps) > 3 else None
        if sv is not None and np.ptp(ps, axis=0).max() > 1.3 and sv[2] < 0.2 * sv[0]:
            P = ps
            break
    free = "--free" in args
    if P is None and not free:
        return "%s %s: no flat shield part on %s" % (ch.cls, ch.variant, node)
    origin = np.array(arm.matrix_world @ arm.data.bones[node].head_local)
    if free:
        # Knights: their original has no shield. It is held in the ready pose: on the outer side of the forearm, upright, its
        # middle a little above the fist's side of the forearm (--along, share elbow -> wrist)
        hand_b = next(b for b in arm.data.bones[node].children)
        elbow, wrist = origin, np.array(arm.matrix_world @ hand_b.head_local)
        c = elbow + (wrist - elbow) * float(C.opt(args, "--along", "0.6"))
        K.apply_pose(ch, A.sample(ch.anim_tree.find_sequence("READY"), ch.nodes, 0))
        bpy.context.view_layer.update()
        R0 = np.array((arm.matrix_world @ arm.pose.bones[node].matrix @ arm.data.bones[node].matrix_local.inverted()).to_3x3())
        ax = R0 @ (wrist - elbow)
        ax /= np.linalg.norm(ax)
        up = np.array([0.0, 0.0, 1.0])
        T = arm.matrix_world @ arm.pose.bones[node].matrix @ arm.data.bones[node].matrix_local.inverted()
        spine = np.array((arm.matrix_world @ arm.pose.bones[node].parent.parent.matrix).translation)
        away = np.array(T @ Vector(c)) - spine
        away[2] = 0
        n0 = away - (away @ ax) * ax                         # square to the forearm, away from the body
        n0[2] = 0
        n0 /= np.linalg.norm(n0)
        u0 = up - (up @ n0) * n0
        nrm, u = R0.T @ n0, R0.T @ (u0 / np.linalg.norm(u0))
        nrm, u = nrm / np.linalg.norm(nrm), u / np.linalg.norm(u)
        Pw, oh = c[None], 0.0
        print("shield place: ready forearm %s, front %s" % (np.round(ax, 2), np.round(n0, 2)))
        for b in arm.pose.bones:
            b.matrix_basis.identity()
        bpy.context.view_layer.update()
    else:
        conv = np.array(K.CONV.to_3x3())
        Pw = P @ conv.T + origin                               # bind pose, world
        c = (Pw.max(0) + Pw.min(0)) / 2
        _, sv, vt = np.linalg.svd(Pw - Pw.mean(0), full_matrices=False)
        u, nrm = vt[0], vt[2]
        oh = float(np.ptp((Pw - c) @ u))
    # top: the end of the long side that is up when the character stands ready
    seq = ch.anim_tree.find_sequence("READY")
    K.apply_pose(ch, A.sample(seq, ch.nodes, 0))
    bpy.context.view_layer.update()
    pb = arm.pose.bones[node]
    R = (arm.matrix_world @ pb.matrix @ arm.data.bones[node].matrix_local.inverted()).to_3x3()
    if not free and (R @ Vector(u)).z < 0:
        u = -u
    # front: away from the body (in the ready pose the shield arm is before the chest)
    root = np.array((arm.matrix_world @ arm.pose.bones[0].matrix).translation)
    cpose = np.array(arm.matrix_world @ pb.matrix @ arm.data.bones[node].matrix_local.inverted() @ Vector(c))
    spine = np.array((arm.matrix_world @ arm.pose.bones[node].parent.parent.matrix).translation)
    out_dir = cpose - np.array([spine[0], spine[1], cpose[2]])
    if not free and np.dot(np.array(R @ Vector(nrm)), out_dir) < 0:
        nrm = -nrm
    for b in arm.pose.bones:
        b.matrix_basis.identity()
    bpy.context.view_layer.update()
    right = np.cross(u, nrm)
    hd0 = lods[0]
    zs = np.array([(hd0.matrix_world @ v.co).z for v in hd0.data.vertices])
    height = share * float(zs.max() - zs.min())
    img_src = bpy.data.images.load(pic)
    w, h = img_src.size
    px = np.array(img_src.pixels[:], np.float32).reshape(h, w, 4)[::-1]          # top row first
    width = height * w / h
    pts2 = outline((px[:, :, 3] * 255).astype(np.uint8))
    # the texture: left half = the front, right half = the back / rim (dark, blurred: no second emblem inside)
    rgb = px[:, :, :3].copy()
    a = px[:, :, 3:4]
    mean = (rgb * a).sum((0, 1)) / max(1e-6, float(a.sum()))
    rgb = rgb * a + mean * (1 - a)                          # no background colour at the rim
    back = np.broadcast_to(mean * 0.45, rgb.shape)
    tex = np.concatenate([np.concatenate([rgb, back], 1), np.ones((h, 2 * w, 1), np.float32)], 2)[::-1]
    work = os.path.dirname(blend)
    img = bpy.data.images.new("shield_tex", 2 * w, h, alpha=False)
    img.pixels[:] = tex.ravel()
    img.filepath_raw = os.path.join(work, "shield_tex.png")
    img.file_format = 'PNG'
    img.save()
    mat = C.original_material("shield_tex", img, False)
    for nd in mat.node_tree.nodes:
        if nd.type == 'TEX_IMAGE':
            nd.interpolation = 'Linear'
    # how far the HD arm (with the lump of the generated shield) reaches out under the shield
    # (85th percentile, not the outermost point: the shield should lie on the arm, a bump may sink into its back)
    reach = float(((Pw - c) @ nrm).max())
    gi = {g.index: g.name for g in hd0.vertex_groups}
    rs = []
    hs = []                                                 # the hand under the shield (L_WRIST for L_ELBO)
    hand = arm.data.bones[node].children[0].name if free else node.replace("ELBO", "WRIST")
    for v in hd0.data.vertices:
        if any(gi[g.group] == node and g.weight > 0.5 for g in v.groups):
            q = np.array(hd0.matrix_world @ v.co) - c
            if abs(q @ u) < height / 2 and abs(q @ right) < width / 2:
                rs.append(float(q @ nrm))
        elif hand != node and any(gi[g.group] == hand and g.weight > 0.5 for g in v.groups):
            q = np.array(hd0.matrix_world @ v.co) - c
            if abs(q @ u) < height / 2 and abs(q @ right) < width / 2:
                hs.append(float(q @ nrm))
    if rs:
        # the shield lies ON the HD forearm. The original's plane is no lower limit: the HD arm is often slimmer
        # and nearer to the body than the original's, and the shield then hung in the air beside it (Valkyrie RED)
        reach = float(np.percentile(rs, 85))
        if hs:
            # the fist is thicker than the forearm and turns at the wrist: the shield clears it (the fist came
            # through the shield in the game, Valkyrie GRE), with a little room for the turn
            # ... but only half of the way: fully clear of the fist, the shield hung beside the forearm with a
            # visible gap (Valkyrie YEL: "the shield arm looks distorted")
            reach = max(reach, (reach + float(np.percentile(hs, 97)) + 0.03) / 2)
    out = ["%s %s: shield %.2f x %.2f (original %.2f high), %.3f out from the original plane" % (
        ch.cls, ch.variant, width, height, oh, reach + gap)]
    for hd in lods:
        if any(m and m.name.startswith("shield_tex") for m in hd.data.materials):
            out.append("%s: has the shield already" % hd.name)
            continue
        bm = bmesh.new()
        vs = [bm.verts.new((x - 0.5, y - 0.5, 0.0)) for x, y in pts2]
        f = bm.faces.new(vs)
        bmesh.ops.triangulate(bm, faces=[f])
        bmesh.ops.subdivide_edges(bm, edges=bm.edges[:], cuts=2, use_grid_fill=True)
        bmesh.ops.triangulate(bm, faces=bm.faces[:])
        uvl = bm.loops.layers.uv.new(hd.data.uv_layers.active.name)
        for f in bm.faces:
            for l in f.loops:
                l[uvl].uv = ((l.vert.co.x + 0.5) * 0.5, l.vert.co.y + 0.5)
        me = bpy.data.meshes.new("shield_" + hd.name)
        bm.to_mesh(me)
        bm.free()
        ob = bpy.data.objects.new(me.name, me)
        scene.collection.objects.link(ob)
        me.materials.append(mat)
        for o in scene.objects:
            o.select_set(False)
        ob.select_set(True)
        bpy.context.view_layer.objects.active = ob
        sol = ob.modifiers.new("Solidify", 'SOLIDIFY')
        sol.thickness = thick / height
        sol.offset = -1.0
        sol.use_rim = True
        nfront = len(me.polygons)
        bpy.ops.object.modifier_apply(modifier=sol.name)
        me = ob.data
        uv = me.uv_layers.active.data
        for p in me.polygons[nfront:]:                      # back and rim: the dark half of the picture
            for li in p.loop_indices:
                uv[li].uv = (0.75, 0.5)
        # dome (edges bend back), then into place: x = right, y = up, z = out
        M = Matrix(((right[0] * width, u[0] * height, nrm[0] * height, 0), (right[1] * width, u[1] * height, nrm[1] * height, 0),
                    (right[2] * width, u[2] * height, nrm[2] * height, 0), (0, 0, 0, 1)))
        for v in me.vertices:
            v.co.z += (bulge * (1 - (2 * v.co.x) ** 2)) / height * width
        me.transform(Matrix.Translation(Vector(c + nrm * (reach + gap + thick))) @ M)
        me.transform(hd.matrix_world.inverted())
        for p in me.polygons:
            p.use_smooth = True
        ob.vertex_groups.new(name=node).add(list(range(len(me.vertices))), 1.0, 'REPLACE')
        nv = len(me.vertices)
        hd.select_set(True)
        was_hidden = hd.hide_get()
        hd.hide_set(False)
        bpy.context.view_layer.objects.active = hd
        bpy.ops.object.join()
        hd.hide_set(was_hidden)
        out.append("%s: + %d shield vertices" % (hd.name, nv))
    bpy.ops.wm.save_mainfile()
    return "\n".join(out)


if "bl_hd_shield.py" in " ".join(sys.argv):
    C.main(run)
