"""Hands as their own rigid meshes: a generated fist (hd_gen.py + hd_shape.py) on each wrist bone, with its own
triangles and its own normal / AO maps, instead of a fist melted into the body's surface.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_fist.py <game> <CLS> <VARIANT> <fist.glb> <work folder>
        [--fit 1.3] [--tris 4000] [--size 1024] [--colour 0.325,0.205,0.141] [--grip R_WRIST] [--grip-r 1.1]
        [--taper 0.8] [--taper-len 0.25] [--cut 0.15]

Why: melted into the body (bl_hd_prepare.py --hands) a fist gets about 500 quads of the body's retopology and a
corner of the body's texture: the finger creases are lost. The original hand is a rigid part on the wrist bone, so
a rigid mesh is also what the game does.
The fist stands on its wrist (wrist down, fingers to the front, thumb to +x): a right hand; the left is its mirror.
It is scaled to the original hand box (same rule as the graft) and built in the BIND pose.
Base colour: one skin colour (--colour, sRGB 0..1; take the body's hand colour) shaded by the cavities.
--grip: the hand on this bone holds the weapon (object WEAP_HOLD, drawn with the wrist bone's matrix: MEASURED fit,
the handle runs through the original hand box). The fist's surface is pushed out of the handle (radius = handle
radius x --grip-r), so the fingers close AROUND the handle instead of the handle cutting through a solid fist.
--cut: part of the generated fist's height that is cut off at the wrist (stand and cuff).
--taper: the wrist end of the fist (last --taper-len of its height) is narrowed to this factor, so it goes inside
the forearm end instead of standing out as a cuff.
Writes <work>/hd.blend with HD_<CLS>_handL_LOD0..2 and HD_<CLS>_handR_LOD0..2 (weight 1 on L_WRIST / R_WRIST),
bl_hd_assemble.py joins them into the body.
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_hd_finish as F  # noqa: E402


def load_fist(path, cut_at=0.15):
    import bmesh
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=path)
    fo = [o for o in bpy.data.objects if o not in before and o.type == 'MESH'][0]
    bpy.ops.object.select_all(action='DESELECT')
    fo.select_set(True)
    bpy.context.view_layer.objects.active = fo
    bpy.ops.object.parent_clear(type='CLEAR_KEEP_TRANSFORM')
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    bm = bmesh.new()
    bm.from_mesh(fo.data)
    bmesh.ops.remove_doubles(bm, verts=bm.verts[:], dist=1e-6)
    zs = [v.co.z for v in bm.verts]
    cut = min(zs) + cut_at * (max(zs) - min(zs))                # the stand under the wrist goes
    bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], plane_co=(0, 0, cut),
                           plane_no=(0, 0, 1), clear_inner=True)
    bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=0)
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    P = np.array([v.co[:] for v in bm.verts])
    T = np.array([[v.index for v in f.verts] for f in bm.faces])
    bm.free()
    for o in [o for o in bpy.data.objects if o not in before]:
        bpy.data.objects.remove(o)
    return P, T


def save_image(arr, path, colorspace):
    h, w = arr.shape[:2]
    img = bpy.data.images.new(os.path.basename(path), w, h, alpha=False)
    img.colorspace_settings.name = colorspace
    rgba = np.ones((h, w, 4), np.float32)
    rgba[..., :3] = arr
    img.pixels.foreach_set(rgba.reshape(-1))
    img.filepath_raw = path
    img.file_format = 'PNG'
    img.save()
    bpy.data.images.remove(img)


def load_image(path):
    img = bpy.data.images.load(path)
    w, h = img.size
    a = np.empty(w * h * 4, np.float32)
    img.pixels.foreach_get(a)
    bpy.data.images.remove(img)
    return a.reshape(h, w, 4)[..., :3]


def run(args):
    game, cls, variant, fist, work = args[:5]
    fit = float(C.opt(args, "--fit", "1.3"))
    tris = int(C.opt(args, "--tris", "4000"))
    size = int(C.opt(args, "--size", "1024"))
    colour = np.array([float(x) for x in C.opt(args, "--colour", "0.325,0.205,0.141").split(",")], np.float32)
    grip = C.opt(args, "--grip", "")
    grip_r = float(C.opt(args, "--grip-r", "1.1"))
    taper = float(C.opt(args, "--taper", "1.0"))
    taper_len = float(C.opt(args, "--taper-len", "0.25"))
    scene = C.reset_scene()
    os.makedirs(work, exist_ok=True)
    Fp, T = load_fist(fist, float(C.opt(args, "--cut", "0.15")))
    ch = K.build(game, cls, variant)
    out = []
    for p_ in list(ch.parts):
        node = p_["gdl_node"]
        if node not in ("L_WRIST", "R_WRIST"):
            continue
        tag = "handL" if node.startswith("L") else "handR"
        co = np.array([(p_.matrix_world @ v.co)[:] for v in p_.data.vertices])
        lo, hi = co.min(0), co.max(0)
        left = node.startswith("L")
        # right hand: x' = -y, y' = -x, z' = -z (a rotation); left hand: x' = y, y' = -x, z' = -z (its mirror)
        P = np.stack([Fp[:, 1] if left else -Fp[:, 1], -Fp[:, 0], -Fp[:, 2]], 1)
        size_b, fs = hi - lo, P.max(0) - P.min(0)
        sc = fit * (size_b.prod() / fs.prod()) ** (1 / 3)
        P = P * sc
        c = (P.min(0) + P.max(0)) / 2
        P = P + np.array([(lo[0] + hi[0]) / 2 - c[0], (lo[1] + hi[1]) / 2 - c[1], lo[2] - P[:, 2].min()])
        T_use = T
        if taper < 1.0:
            z0 = P[:, 2].max() - taper_len * (P[:, 2].max() - P[:, 2].min())
            t = np.clip((P[:, 2] - z0) / (P[:, 2].max() - z0), 0, 1)
            t = t * t * (3 - 2 * t)
            top = P[P[:, 2] > z0]
            cxy = (top[:, :2].min(0) + top[:, :2].max(0)) / 2
            P[:, :2] = cxy + (P[:, :2] - cxy) * (1 - (1 - taper) * t)[:, None]
        if node == grip and "WEAP_HOLD" in ch.bank.by_name:
            import bl_gdl as B
            wm = B.object_mesh(ch.bank, ch.bank.by_name["WEAP_HOLD"], B.bank_materials(ch.bank, "weap"))
            wm.transform(K.CONV)
            head = np.array(ch.armature.data.bones[node].head_local[:])
            wv = np.array([v.co[:] for v in wm.vertices]) + head
            bpy.data.meshes.remove(wm)
            near = wv[wv[:, 1] > wv[:, 1].max() - 0.3]         # the handle's butt ring: a prism has no vertices between
            ax = (near[:, [0, 2]].min(0) + near[:, [0, 2]].max(0)) / 2
            r0 = grip_r * np.linalg.norm(near[:, [0, 2]] - ax, axis=1).max()
            d = P[:, [0, 2]] - ax
            dist = np.maximum(np.linalg.norm(d, axis=1), 1e-5)
            new = (dist ** 4 + r0 ** 4) ** 0.25
            P[:, [0, 2]] = ax + d * (new / dist)[:, None]
            # the skin that lay across the handle is crowded onto the hole's rim: it goes, the handle fills the hole
            keep = ~(dist[T] < 0.85 * r0).any(1)
            T_use = T[keep]
            C.log("%s grip: handle axis x %.3f z %.3f, radius %.3f, %d vertices were inside" % (
                node, ax[0], ax[1], r0, int((dist < r0).sum())))
        me = bpy.data.meshes.new("fist_high_" + tag)
        me.from_pydata(P.tolist(), [], (T_use[:, ::-1] if left else T_use).tolist())
        for f in me.polygons:
            f.use_smooth = True
        high = bpy.data.objects.new("fist_high_" + tag, me)
        scene.collection.objects.link(high)
        low = high.copy()
        low.data = me.copy()
        low.name = "HD_%s_%s_LOD0" % (cls, tag)
        scene.collection.objects.link(low)
        bpy.ops.object.select_all(action='DESELECT')
        low.select_set(True)
        bpy.context.view_layer.objects.active = low
        d = low.modifiers.new("dec", 'DECIMATE')
        d.ratio = tris / len(low.data.polygons)
        bpy.ops.object.modifier_apply(modifier="dec")
        bpy.ops.object.mode_set(mode='EDIT')
        bpy.ops.mesh.select_all(action='SELECT')
        bpy.ops.mesh.normals_make_consistent(inside=False)
        bpy.ops.uv.smart_project(angle_limit=1.15, island_margin=0.006, area_weight=0.0, correct_aspect=True)
        bpy.ops.object.mode_set(mode='OBJECT')
        tmp, _ = C.principled("bake_" + tag)
        low.data.materials.append(tmp)
        normal, ao = (os.path.join(work, "%s_%s.png" % (tag, n)) for n in ("normal", "ao"))
        for o in scene.objects:
            if o.type == 'MESH' and o not in (low, high):
                o.hide_render = True
        F.bake(scene, low, high, 'NORMAL', normal, size, extrusion=0.02)
        high.hide_render = True
        F.bake(scene, low, None, 'AO', ao, size, samples=64)
        a = load_image(ao)[..., :1]
        cav = np.clip(0.45 + 0.75 * a, 0, 1.08)               # creases between the fingers darker, knuckles lighter
        base, orm = (os.path.join(work, "%s_%s.png" % (tag, n)) for n in ("basecolor", "orm"))
        save_image(np.clip(colour[None, None, :] * cav, 0, 1), base, 'sRGB')    # 8 bit pixels hold sRGB values
        o3 = np.zeros((size, size, 3), np.float32)
        o3[..., 0] = np.clip(0.35 + 0.65 * a[..., 0], 0, 1)
        o3[..., 1] = 0.66
        save_image(o3, orm, 'Non-Color')
        low.data.materials.clear()
        low.data.materials.append(F.hd_material("HD_%s_%s" % (cls, tag), base, normal, orm))
        vg = low.vertex_groups.new(name=node)
        vg.add(list(range(len(low.data.vertices))), 1.0, 'REPLACE')
        md = low.modifiers.new("Armature", 'ARMATURE')
        md.object = ch.armature
        low.parent = ch.armature
        lods = [low]
        n0 = len(low.data.polygons)
        for k, r in ((1, 0.45), (2, 0.16)):
            lods.append(F.make_lod(low, "HD_%s_%s_LOD%d" % (cls, tag, k), int(n0 * r)))
        for o in lods:
            C.log("%s: %d tris (fist scale %.3f)" % (o.name, len(o.data.polygons), sc))
        bpy.data.objects.remove(high)
        out += lods
    for p_ in ch.parts:
        bpy.data.objects.remove(p_)
    scene["gdl_cls"], scene["gdl_variant"] = cls, variant
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(work, "hd.blend"))
    return "saved hd.blend"


C.main(run)
