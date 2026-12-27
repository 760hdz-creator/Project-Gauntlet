"""Reference views of an original character for the HD reconstruction: front / left / back / right, orthographic,
one shared frame, transparent background, in the "A pose" of apose.json (arms and legs moved away from the body so
the reconstruction does not fuse them).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_refviews.py <game> <CLS> <VARIANT> <out folder> [--size 1024]
        [--hide NODE,NODE] [--pelvis] [--nodes NODE,NODE [--fullframe]]
        [--frame-node NODE [--frame-fill 0.6]]

Writes <view>.png and frame.json (world units per pixel, centre, pose) into the folder.
"left" = camera on the character's left side.
"""
import json
import math
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402

# degrees about the forward axis (Blender Y); bone axes equal world axes in the rest pose
# second set of names: the classes with the other skeleton naming (Dwarf, Sorceress: LEFTU#0 = left upper arm,
# RIGHT#0 = right upper arm, LEFTU#1 / RIGHT#1 = upper legs); a name a character does not have is skipped
APOSE = {"L_SHOULD": -38.0, "R_SHOULD": 38.0, "L_HIP": -7.0, "R_HIP": 7.0,
         "LEFTU#0": -38.0, "RIGHT#0": 38.0, "LEFTU#1": -7.0, "RIGHT#1": 7.0}
ARMS = [("L_SHOULD", "L_ELBO", "L_WRIST"), ("R_SHOULD", "R_ELBO", "R_WRIST"),
        ("LEFTU#0", "LEFTL#0", "LEFTHAND"), ("RIGHT#0", "RIGHT#2", "RIGHTHAN")]
VIEW_AZ = {"front": 0.0, "left": 90.0, "back": 180.0, "right": -90.0}


def apply_apose(ch, pose=APOSE):
    for name, deg in pose.items():
        pb = ch.armature.pose.bones.get(name)
        if pb is not None:
            pb.matrix_basis = Matrix.Rotation(math.radians(deg), 4, 'Y')
    bpy.context.view_layer.update()
    # Wizard: the skeleton rests with the elbows bent 90 degrees, forearms forward. The generated body has straight
    # arms, so the A pose straightens such an elbow (forearm in line with the upper arm). Only a strong bend
    # (> 40 degrees): the other classes keep their pose.
    bones = ch.armature.pose.bones
    for sh, el, wr in ARMS:
        if not all(bones.get(k) for k in (sh, el, wr)):
            continue
        u = bones[el].head - bones[sh].head
        f = bones[wr].head - bones[el].head
        if u.length < 1e-6 or f.length < 1e-6 or math.degrees(u.angle(f)) <= 40.0:
            continue
        rp = bones[sh].matrix.to_3x3()
        q = f.rotation_difference(u).to_matrix()
        bones[el].matrix_basis = (rp.inverted() @ q @ rp).to_4x4()
        bpy.context.view_layer.update()


def pelvis_proxy(ch, colour=(0.075, 0.028, 0.011)):
    """The original has no pelvis: the tunic part stands in for it. Without the tunic the chest and the thighs are
    loose pieces. This makes a plain hip block for the body under the cloth: the convex hull of the chest's lowest
    ring and the top ring of each thigh, in the armature's current pose, skin coloured. It is OURS, not original
    art. Returned as a static object with one vertex group ROOT_PELVIS (bl_hd_finish.py takes weights from it)."""
    import bmesh
    deps = bpy.context.evaluated_depsgraph_get()
    pts = []
    for p in ch.parts:
        node = p["gdl_node"]
        if node not in ("CHEST_SE", "L_HIP", "R_HIP", "TUNIC_FU"):
            continue
        e = p.evaluated_get(deps)
        me = e.to_mesh()
        co = [e.matrix_world @ v.co for v in me.vertices]
        e.to_mesh_clear()
        zs = [c.z for c in co]
        lo, hi = min(zs), max(zs)
        if node == "TUNIC_FU":
            # the hip block of the cloth part (not its hanging flaps), a little smaller: the body's hips stay
            # inside the cloth mesh that is built from the same part
            blk = [c for c in co if c.z > hi - 0.55 * (hi - lo)]
            mid = sum(blk, Vector()) / len(blk)
            pts += [mid + (c - mid) * 0.86 for c in blk]
        elif node == "CHEST_SE":
            pts += [c for c in co if c.z < lo + 0.10 * (hi - lo)]
        else:
            pts += [c for c in co if c.z > hi - 0.22 * (hi - lo)]
    bm = bmesh.new()
    for c in pts:
        bm.verts.new(c)
    bmesh.ops.convex_hull(bm, input=bm.verts[:])
    bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    me = bpy.data.meshes.new("pelvis_proxy")
    bm.to_mesh(me)
    bm.free()
    for f in me.polygons:
        f.use_smooth = True
    m, b = C.principled("pelvis_proxy")
    b.inputs["Base Color"].default_value = (*colour, 1)
    b.inputs["Roughness"].default_value = 0.9
    b.inputs["Specular IOR Level"].default_value = 0.1
    me.materials.append(m)
    ob = bpy.data.objects.new("pelvis_proxy", me)
    bpy.context.scene.collection.objects.link(ob)
    ob.vertex_groups.new(name="ROOT_PELVIS").add(list(range(len(me.vertices))), 1.0, 'REPLACE')
    ob["gdl_node"] = "ROOT_PELVIS"
    ob["gdl_object"] = "pelvis_proxy"
    bpy.context.view_layer.update()
    C.log("pelvis proxy: %d points, %d faces" % (len(pts), len(me.polygons)))
    return ob


def hair_polygons(part, value=0.12, grey=0.06):
    """Polygons of an original part whose texture is hair: dark and colourless (mean of four samples inside the
    polygon). Thresholds set on the Warrior YEL00 head (viewed)."""
    import numpy as np
    me = part.data
    uv = me.uv_layers.active.data
    imgs = {}
    for i, m in enumerate(me.materials):
        im = next((n.image for n in m.node_tree.nodes if n.type == 'TEX_IMAGE' and n.image), None)
        if im is not None:
            a = np.empty(im.size[0] * im.size[1] * 4, np.float32)
            im.pixels.foreach_get(a)
            imgs[i] = a.reshape(im.size[1], im.size[0], 4)[..., :3]
    out = []
    for f in me.polygons:
        img = imgs.get(f.material_index)
        if img is None:
            continue
        h, w = img.shape[:2]
        us = np.array([uv[l].uv[:] for l in f.loop_indices])
        c0 = us.mean(0)
        pts = [c0] + [0.6 * u + 0.4 * c0 for u in us[:3]]
        c = np.mean([img[int(q[1] % 1 * h) % h, int(q[0] % 1 * w) % w] for q in pts], 0)
        if c.max() < value and c.max() - c.min() < grey:
            out.append(f.index)
    return out


def split_head(ch, mode, colour=(0.075, 0.028, 0.011)):
    """mode "bald": the head part without its hair polygons + a plain skull and neck (convex hull of an ellipsoid
    behind the face and the chest's top ring), skin coloured: OURS, not original art; the body under the hair.
    mode "hair": the hair polygons alone. The whole head part is hidden but stays in ch.parts (same frame)."""
    import bmesh
    head = next(p for p in ch.parts if p["gdl_node"] == "HEAD")
    hair = set(hair_polygons(head))
    cp = head.copy()
    cp.data = head.data.copy()
    cp.name = "head_" + mode
    bpy.context.scene.collection.objects.link(cp)
    bm = bmesh.new()
    bm.from_mesh(cp.data)
    bm.faces.ensure_lookup_table()
    kill = [f for f in bm.faces if (f.index in hair) == (mode == "bald")]
    keep_co = [cp.matrix_world @ v.co for f in bm.faces if f not in set(kill) for v in f.verts]
    bmesh.ops.delete(bm, geom=kill, context='FACES')
    bm.to_mesh(cp.data)
    bm.free()
    head.hide_render = True
    cp.hide_render = False
    C.log("head %s: %d hair polygons of %d" % (mode, len(hair), len(head.data.polygons)))
    if mode != "bald":
        return cp
    import numpy as np
    kc = np.array([c[:] for c in keep_co])
    q0, q1 = np.percentile(kc, 12, axis=0), np.percentile(kc, 88, axis=0)     # the face without stray polygons
    mid, half = (q0 + q1) / 2, (q1 - q0) / 2 * 1.3
    lo = Vector((mid[0] - half[0], float(np.percentile(kc[:, 1], 5)), mid[2] - half[2]))
    hi = Vector((mid[0] + half[0], float(q1[1]), mid[2] + half[2]))
    # stray polygons far from the face's core (hair tips with a lighter texel) go too
    bm = bmesh.new()
    bm.from_mesh(cp.data)
    far = [f for f in bm.faces if min((cp.matrix_world @ v.co).z for v in f.verts) < lo.z - 0.06 or not (lo.x - 0.03 <= (cp.matrix_world @ f.calc_center_median()).x <= hi.x + 0.03 and
                                       lo.z - 0.03 <= (cp.matrix_world @ f.calc_center_median()).z <= hi.z + 0.03)]
    bmesh.ops.delete(bm, geom=far, context='FACES')
    bm.to_mesh(cp.data)
    bm.free()
    fw, fh = hi.x - lo.x, hi.z - lo.z
    cen = Vector(((lo.x + hi.x) / 2, lo.y + 0.09 + 0.72 * fw, lo.z + 0.62 * fh))       # the face is the front
    rad = Vector((0.66 * fw, 0.72 * fw, 0.72 * fh))
    pts = []
    for i in range(12):
        for j in range(24):
            t, ph = math.pi * (i + 0.5) / 12, 2 * math.pi * j / 24
            pts.append(cen + Vector((rad.x * math.sin(t) * math.cos(ph), rad.y * math.sin(t) * math.sin(ph),
                                     rad.z * math.cos(t))))
    chest = next(p for p in ch.parts if p["gdl_node"] == "CHEST_SE")
    e = chest.evaluated_get(bpy.context.evaluated_depsgraph_get())
    cz = max((e.matrix_world @ v.co).z for v in e.data.vertices)
    for j in range(16):
        ph = 2 * math.pi * j / 16
        pts.append(Vector((cen.x + 0.21 * math.cos(ph), cen.y + 0.04 + 0.19 * math.sin(ph), cz - 0.12)))
    bm = bmesh.new()
    for c in pts:
        bm.verts.new(c)
    bmesh.ops.convex_hull(bm, input=bm.verts[:])
    bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    me = bpy.data.meshes.new("skull_proxy")
    bm.to_mesh(me)
    bm.free()
    for f in me.polygons:
        f.use_smooth = True
    m, b = C.principled("skull_proxy")
    b.inputs["Base Color"].default_value = (*colour, 1)
    b.inputs["Roughness"].default_value = 0.9
    b.inputs["Specular IOR Level"].default_value = 0.1
    me.materials.append(m)
    ob = bpy.data.objects.new("skull_proxy", me)
    bpy.context.scene.collection.objects.link(ob)
    C.log("skull proxy: centre %s radii %s, neck ring at z %.2f" % (tuple(round(x, 2) for x in cen),
                                                                    tuple(round(x, 2) for x in rad), cz - 0.12))
    return cp


def run(args):
    game, cls, variant, out = args[:4]
    size = int(C.opt(args, "--size", "1024"))
    scene = C.reset_scene()
    obj_name = C.opt(args, "--object")
    if obj_name:
        # one rigid bank object alone (a weapon), in its own space
        import bl_gdl as B
        ch = K.load(game, cls, variant)
        o = ch.bank.by_name[obj_name]
        me = B.object_mesh(ch.bank, o, B.bank_materials(ch.bank, "orig"))
        me.transform(K.CONV)
        me.flip_normals()
        ob = bpy.data.objects.new(obj_name, me)
        scene.collection.objects.link(ob)
        ch.parts = [ob]
        ch.armature = None
    else:
        ch = K.build(game, cls, variant)
    for m in bpy.data.materials:
        if m.node_tree:
            for n in m.node_tree.nodes:
                if n.type == 'TEX_IMAGE':
                    n.interpolation = 'Cubic'
    if ch.armature is not None:
        apply_apose(ch)
    all_parts = list(ch.parts)
    only = [n for n in (C.opt(args, "--nodes") or "").split(",") if n]
    if only:
        # some parts alone (a hand), still in the A pose and in character space
        keep = [p for p in ch.parts if p["gdl_node"] in only]
        for p in ch.parts:
            p.hide_render = p not in keep
        part_lo, part_hi = C.bounds(keep)
        if "--fullframe" not in args:
            ch.parts = keep
    if "--pelvis" in args and ch.armature is not None:
        pelvis_proxy(ch)                     # not in ch.parts: the frame stays the one of the original
    hide = [n for n in (C.opt(args, "--hide") or "").split(",") if n]
    if hide:
        # parts left out of the pictures (cloth that becomes its own mesh); the frame stays the one of the whole
        # character, so the views line up with the views of the whole character
        for p in ch.parts:
            if p["gdl_node"] in hide:
                p.hide_render = True
                C.log("hidden:", p.name, p["gdl_node"])
    if "--bald" in args:
        split_head(ch, "bald")
    if "--hair-only" in args:
        split_head(ch, "hair")
    if not only:
        part_lo = part_hi = None
    cam = C.studio(scene, res=(size, size), bg=(1, 1, 1))
    scene.render.film_transparent = True
    scene.world.node_tree.nodes["Background"].inputs[1].default_value = 1.6     # mostly ambient: little baked shading
    for o in bpy.data.objects:
        if o.type == 'LIGHT':
            o.data.energy *= 0.35
    # --hide-frame: the hidden parts are left out of the frame too (Wizard: the CFXPGLOW effect card sits a full
    # unit beside the hand and pushed the frame centre 0.5 off the body)
    lo, hi = C.bounds([p for p in ch.parts if not ("--hide-frame" in args and p["gdl_node"] in hide)])
    if "--sym-x" in args:        # one hand longer than the other (Wizard): keep the frame centred on the body
        mx = max(abs(lo.x), abs(hi.x))
        lo.x, hi.x = -mx, mx
    C.log("A pose bounds", tuple(round(v, 3) for v in lo), tuple(round(v, 3) for v in hi))
    height = hi.z - lo.z
    span = max(height, hi.x - lo.x, hi.y - lo.y) / 0.9
    centre = Vector(((lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2))
    fnode = C.opt(args, "--frame-node")
    if fnode:
        # close-up frame on one part with the figure still around it: the part gets the picture's resolution and
        # the painter still sees what it is (hd_partviews.py cuts it out afterwards)
        flo, fhi = C.bounds([p for p in all_parts if p["gdl_node"] == fnode])
        span = max(fhi.x - flo.x, fhi.y - flo.y, fhi.z - flo.z) / float(C.opt(args, "--frame-fill", "0.6"))
        centre = (flo + fhi) / 2
    cam.data.type = 'ORTHO'
    cam.data.ortho_scale = span
    for name, az in VIEW_AZ.items():
        a = math.radians(az)
        cam.location = centre + Vector((math.sin(a), -math.cos(a), 0)) * 20
        cam.data.clip_start, cam.data.clip_end = 0.1, 60
        C.look_at(cam, centre)
        C.render(scene, os.path.join(out, name + ".png"))
    with open(os.path.join(out, "frame.json"), "w") as f:
        json.dump({"cls": cls, "variant": variant, "size": size, "span": span, "centre": list(centre),
                   "lo": list(lo), "hi": list(hi), "apose": APOSE,
                   "object": obj_name, "nodes": only,
                   "part_lo": list(part_lo) if part_lo else None, "part_hi": list(part_hi) if part_hi else None},
                  f, indent=1)
    return "views in " + out


if __name__ == "__main__" or True:
    if "bl_refviews.py" in " ".join(sys.argv):
        C.main(run)
