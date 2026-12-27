"""HD step 3: textures on LOD0, normal map from the master, skin weights from the original rigid parts, un-pose
from the A pose to the game's bind pose, LOD1 / LOD2.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_finish.py <game> <CLS> <VARIANT> <work folder>
        --base basecolor.png [--smooth 10] [--lod1 22000] [--lod2 8000] [--nobake] [--rigid TUNIC_FU]
        [--skip TUNIC_FU --pelvis]      body made WITHOUT that cloth part: its weights never come from the part;
                                        the hips take ROOT_PELVIS from the hip block of bl_refviews.pelvis_proxy()
        [--bone TUNIC_FU --tag tunic]   the mesh is ONE rigid part: every vertex weight 1 on that bone
        [--fit-arms L_SHOULD:L_HAND,R_SHOULD:R_HAND [--palm 0.87]]
                                        shape made from a portrait: its arms have another length and angle than the
                                        original's. Turn and stretch each arm about the shoulder joint so the palm
                                        lies on the original hand (the game hangs the weapon on the hand bone).

Reads <work>/master.blend (bl_hd_prepare.py). Writes <work>/hd.blend, normal.png, ao.png.
Skin weights: every HD vertex takes the bone of the nearest original part (the original is rigid: one bone per
part), then the weights are smoothed over the surface so joints bend instead of breaking (4 bones per vertex).
"""
import json
import math
import os
import sys

import bpy
import mathutils
import mathutils.kdtree
import numpy as np
from mathutils import Matrix, Vector
from mathutils.bvhtree import BVHTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_refviews as R  # noqa: E402


def hd_material(name, base, normal=None, orm=None):
    m, b = C.principled(name)
    nt = m.node_tree

    def tex(path, colorspace, x, y):
        t = nt.nodes.new("ShaderNodeTexImage")
        t.location = (x, y)
        t.image = bpy.data.images.load(path, check_existing=True)
        t.image.colorspace_settings.name = colorspace
        return t
    tb = tex(base, 'sRGB', -700, 300)
    nt.links.new(tb.outputs["Color"], b.inputs["Base Color"])
    b.inputs["Roughness"].default_value = 0.62
    b.inputs["Specular IOR Level"].default_value = 0.22
    if normal and os.path.exists(normal):
        tn = tex(normal, 'Non-Color', -700, -300)
        nm = nt.nodes.new("ShaderNodeNormalMap")
        nm.location = (-350, -300)
        nt.links.new(tn.outputs["Color"], nm.inputs["Color"])
        nt.links.new(nm.outputs["Normal"], b.inputs["Normal"])
    if orm and os.path.exists(orm):
        to = tex(orm, 'Non-Color', -700, 0)
        sep = nt.nodes.new("ShaderNodeSeparateColor")
        sep.location = (-350, 0)
        nt.links.new(to.outputs["Color"], sep.inputs["Color"])
        nt.links.new(sep.outputs["Green"], b.inputs["Roughness"])
        nt.links.new(sep.outputs["Blue"], b.inputs["Metallic"])
    return m


def bake(scene, low, high, kind, path, size, samples=1, extrusion=0.03):
    scene.render.engine = 'CYCLES'
    scene.cycles.samples = samples
    try:
        scene.cycles.device = 'CPU'
    except Exception:
        pass
    img = bpy.data.images.new("bake_" + kind, size, size, alpha=False)
    img.colorspace_settings.name = 'Non-Color'
    m = low.data.materials[0]
    n = m.node_tree.nodes.new("ShaderNodeTexImage")
    n.image = img
    m.node_tree.nodes.active = n
    bpy.ops.object.select_all(action='DESELECT')
    if high is not None:
        high.select_set(True)
        if not high.data.materials:
            hm, _ = C.principled("bake_high")
            high.data.materials.append(hm)
    low.select_set(True)
    bpy.context.view_layer.objects.active = low
    scene.render.bake.use_selected_to_active = high is not None
    scene.render.bake.cage_extrusion = extrusion
    scene.render.bake.max_ray_distance = extrusion * 2
    scene.render.bake.margin = 8
    bpy.ops.object.bake(type=kind)
    img.filepath_raw = path
    img.file_format = 'PNG'
    img.save()
    m.node_tree.nodes.remove(n)
    bpy.data.images.remove(img)


def nearest_parts(ch, ob, skip=()):
    """Per vertex of `ob`: bone index of the nearest original part (parts of the bones in `skip` left out), distance."""
    deps = bpy.context.evaluated_depsgraph_get()
    trees = []
    for p in ch.parts:
        if p["gdl_node"] == "DUMMY" or p.vertex_groups[0].name in skip:
            continue
        trees.append((ch.bone_names.index(p.vertex_groups[0].name), BVHTree.FromObject(p, deps)))
    n = len(ob.data.vertices)
    bone = np.zeros(n, np.int32)
    dist = np.zeros(n, np.float32)
    for i, v in enumerate(ob.data.vertices):
        best, bd = 0, 1e9
        for b, t in trees:
            r = t.find_nearest(v.co)
            if r[0] is not None and r[3] < bd:
                best, bd = b, r[3]
        bone[i], dist[i] = best, bd
    return bone, dist, trees


def split_rigid(ch, ob, bones, thickness=0.02, sink=0.04):
    """Cloth that the original draws as its own rigid part (the Warrior's tunic: hip wrap + hanging flaps) must not
    be one skin with the thighs: it tears when the legs spread. The faces of `ob` on such a part are copied to a
    shell that follows that one bone only, as in the game. The faces left behind become the body under the cloth:
    pulled onto the original body parts and sunk a little, skinned like the rest. Same UVs for both.
    Marks the shell's vertices in the integer attribute "rigid" (bone index + 1).
    EXPERIMENT, REJECTED AS IT IS (Warrior pass f, 2026-12-19): the border of "nearest part" is ragged, so the
    shell has torn edges and shards in every pose, and the body under it pulled onto the low-poly original
    collapses (edge stretch 3x -> 19x). Off unless --rigid is given. A clean tunic needs its own mesh."""
    import bmesh
    me = ob.data
    near, _, _ = nearest_parts(ch, ob)
    ids = [ch.bone_names.index(b) for b in bones]
    flag = np.isin(near, ids).astype(np.float32)
    e = np.array([ed.vertices[:] for ed in me.edges], np.int64)
    deg = np.maximum(np.bincount(e.reshape(-1), minlength=len(flag)), 1).astype(np.float32)
    for _ in range(4):                                   # the border follows the quad grid in steps: round it off
        s = np.zeros_like(flag)
        np.add.at(s, e[:, 0], flag[e[:, 1]])
        np.add.at(s, e[:, 1], flag[e[:, 0]])
        flag = ((0.5 * flag + 0.5 * s / deg) > 0.5).astype(np.float32)
    flag = flag > 0.5
    _, _, body_trees = nearest_parts(ch, ob, skip=bones)
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.verts.ensure_lookup_table()
    lay = bm.verts.layers.int.new("rigid")
    faces = [f for f in bm.faces if all(flag[v.index] for v in f.verts)]
    inner = {v for f in faces for v in f.verts}
    fset = set(faces)
    border = {v for v in inner if any(f not in fset for f in v.link_faces)}
    depth = {v: 0 for v in border}
    ring = list(border)
    while ring:
        nxt = []
        for v in ring:
            for ed in v.link_edges:
                o = ed.other_vert(v)
                if o in inner and o not in depth:
                    depth[o] = depth[v] + 1
                    nxt.append(o)
        ring = nxt
    # the shell
    bone_of = {v: int(near[v.index]) if int(near[v.index]) in ids else ids[0] for v in inner}
    dup = bmesh.ops.duplicate(bm, geom=faces)
    vmap = dup["vert_map"]
    new_faces = [g for g in dup["geom"] if isinstance(g, bmesh.types.BMFace)]
    for v in inner:
        vmap[v][lay] = bone_of[v] + 1
    # its inner side: a second copy, moved in by the thickness and turned round (bmesh.ops.solidify threw
    # vertices far off at the stepped border)
    back = bmesh.ops.duplicate(bm, geom=new_faces)
    bf = [g for g in back["geom"] if isinstance(g, bmesh.types.BMFace)]
    for v in {v for f in bf for v in f.verts}:
        v.co = v.co - v.normal * thickness
    bmesh.ops.reverse_faces(bm, faces=bf)
    # the body under it
    moved = 0
    for v in inner:
        d = depth.get(v, 99)
        if d == 0:
            continue
        best, bd = None, 1e9
        for _, t in body_trees:
            r = t.find_nearest(v.co)
            if r[0] is not None and r[3] < bd:
                best, bd = r, r[3]
        k = min(1.0, d / 3.0)
        target = best[0] - v.normal * sink if bd > sink else v.co - v.normal * sink
        v.co = v.co.lerp(target, k)
        moved += 1
    bm.normal_update()
    bm.to_mesh(me)
    bm.free()
    me.update()
    C.log("rigid %s: %d faces to the shell, %d body vertices moved under it, mesh now %d verts %d faces"
          % (bones, len(faces), moved, len(me.vertices), len(me.polygons)))


HAIR = {}        # set by hair_region: "sway" [n] 0..1, "amp" (largest sway, Blender units), "c" (skull centre)
SPINE = ("HEAD", "HEAD_END", "NECK", "UPPERTOR", "LOWERTORSO", "ROOT", "CHEST_SE", "TORSO_SEC", "ROOT_PEL", "ROOT_PELVIS")
HEADISH = ("HEAD", "NECK", "HAIR", "BRADE", "BEARD")


def smoothstep(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


BACKGAP = [0.02]                                            # --hair-back: behind the head, hair may lie this near (x height) to the original's surface (a thick ponytail on the back: yellow Archer 0.004)
FLOOR = [6.0]                                               # --hair-floor: hair reaches at most this many skull radii below the skull centre (Medusa 1.3: snake hair in the skin's colour ran over a shoulder)
LOWMAX = [0.02]                                             # --hair-low: a hair colour may cover this share of the mesh on the body below the shoulders (curls that lie on the back count as "on the body": green Archer 0.05 with --hair-floor 3.6)
TOLMIN = [0.05]                                             # --hair-tol: smallest colour tolerance of the hair flood (dark curls with highlights need more)
CHIN = []                                                       # --chin <z>,<y>: underside of the chin and the front of the chin (out/chinview.py), A pose
HAIRBLEND = [0.0]                                               # --hair-blend: hair goes from the head bone to the back over the distance 1.4 .. this many skull radii (0 = one step at 1.8: a high ponytail folded into a box there when the head leaned, Archers)
HEADDROP = [0.0]                                            # --head-drop: skull centre lower by this many skull radii (tall hat)


def hair_region(ch, hd, base, bone, dist, skip, sway=1.0, headr=1.0, sway_low=False):
    """Hair (and what else hangs from the head: beard, hat tails) of a one-surface portrait mesh, in the A pose.

    The mesh has no hair piece: hair is found by colour. Seeds = vertices behind / above the skull whose nearest
    original part is the head; the seed colours (3 clusters) are flooded over the surface. Returns the mask and the
    bone each hair vertex follows: the head near the skull, further down the nearest spine part, never an arm (hair
    on a shoulder skinned to the arm stretched into a tent when the arm rose: red Sorceress).
    HAIR["sway"]: how far the engine may move a vertex (hdmesh.c): more with the distance from the skull, never more
    than 0.8 x the gap to the body under it, so moving hair cannot reach the clothes."""
    HAIR.clear()
    me = hd.data
    n = len(me.vertices)
    co = np.empty(n * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3)
    if "HEAD" not in ch.bone_names or sway <= 0:
        return None, None
    arm = ch.armature
    H = np.array(arm.matrix_world @ arm.pose.bones["HEAD"].head, np.float32)
    height = float(co[:, 2].max() - co[:, 2].min())
    r = 0.075 * height * headr
    c = H + np.array([0, 0, 0.8 * r], np.float32)
    # The head bone is no measure of the portrait's head height: a figure with no hat is scaled to the original's
    # full height, hat included or not (Wizards: skull centre 0.3 radii under the mesh top = no vertex "behind the
    # skull"). So the skull's top never lies over the mesh top; under a tall hat --head-drop <radii> lowers it more.
    c[2] = min(c[2], float(co[:, 2].max()) - 1.0 * r) - HEADDROP[0] * r
    names = ch.bone_names
    headnear = np.isin(bone, [i for i, b in enumerate(names) if b.startswith(HEADISH)])
    # The skull centre from the mesh, not from the bone: one skull radius behind the face's front, at face height
    # (the Archer's head bone lies 0.3 behind her portrait's head: no vertex counted as "behind the skull").
    band = (np.abs(co[:, 2] - c[2]) < 0.5 * r) & (np.abs(co[:, 0] - c[0]) < 0.8 * r)
    if band.sum() > 20:
        fy = float(np.percentile(co[band, 1], 2))
        face = band & (co[:, 1] < fy + 0.4 * r)
        c = np.array([float(np.median(co[face, 0])), fy + 1.05 * r, c[2]], np.float32)
    rel = co - c
    re = r
    d = np.linalg.norm(rel, axis=1)
    # Seeds: what stands behind / above the skull, over the skull base. Not by the nearest original part: a big
    # ponytail lies nearer to the original's back than to its head (yellow Archer: no seed at all).
    seeds = (d > 1.15 * re) & (-rel[:, 1] < 0.2 * re) & (rel[:, 2] > -0.6 * r) & (np.hypot(rel[:, 0], rel[:, 1]) < 3.5 * r)
    armv = np.zeros(n, bool)
    for mask, _ in ARMS:                                    # never a fitted arm or what it carries (a brown shield
        if len(mask) == n:                                  # took the colour of the yellow Valkyrie's dark hair)
            armv |= mask
    C.log("hair: skull centre %s, %d seed vertices before the arm masks (%d arm vertices), far %d, behind %d, high %d, near axis %d" % (
        np.round(c, 2), int(seeds.sum()), int(armv.sum()), int((d > 1.15 * re).sum()), int((-rel[:, 1] < 0.2 * re).sum()),
        int((rel[:, 2] > -0.6 * r).sum()), int((np.hypot(rel[:, 0], rel[:, 1]) < 3.5 * r).sum())))
    seeds &= ~armv
    C.log("hair: head %s, skull radius %.2f, %d seed vertices" % (np.round(H, 2), re, int(seeds.sum())))
    if seeds.sum() < 50:
        return None, None
    # colour per vertex from the base colour picture
    img = bpy.data.images.load(base, check_existing=True)
    w_, h_ = img.size
    px = np.empty(w_ * h_ * 4, np.float32)
    img.pixels.foreach_get(px)
    px = px.reshape(h_, w_, 4)
    nl = len(me.loops)
    lv = np.empty(nl, np.int32)
    me.loops.foreach_get("vertex_index", lv)
    uv = np.empty(nl * 2, np.float32)
    me.uv_layers.active.data.foreach_get("uv", uv)
    uv = uv.reshape(-1, 2)
    vuv = np.zeros((n, 2), np.float32)
    vuv[lv] = uv
    xs = np.clip((vuv[:, 0] * w_).astype(int), 0, w_ - 1)
    ys = np.clip((vuv[:, 1] * h_).astype(int), 0, h_ - 1)
    rgb = np.zeros((n, 3), np.float32)
    for dx in (-3, 0, 3):
        for dy in (-3, 0, 3):
            rgb += px[np.clip(ys + dy, 0, h_ - 1), np.clip(xs + dx, 0, w_ - 1), :3]
    rgb /= 9
    lum = rgb @ np.array([0.3, 0.59, 0.11], np.float32)
    feat = np.stack([0.35 * lum, rgb[:, 0] - lum, rgb[:, 2] - lum], 1)
    fs = feat[seeds]
    cen = fs[np.linspace(0, len(fs) - 1, 3).astype(int)].copy()
    for _ in range(12):
        dd = np.linalg.norm(fs[:, None] - cen[None], axis=2)
        k = dd.argmin(1)
        for j in range(3):
            if (k == j).any():
                cen[j] = fs[k == j].mean(0)
    dd = np.linalg.norm(fs[:, None] - cen[None], axis=2)
    k = dd.argmin(1)
    tol = max(TOLMIN[0], 2.2 * float(dd.min(1).mean()))
    e = np.array([ed.vertices[:] for ed in me.edges], np.int64)
    si = np.nonzero(seeds)[0]
    hair = np.zeros(n, bool)
    # One flood per seed colour. A colour whose flood runs over the body is not hair but a hood, a collar or a hat of
    # the costume's cloth (blue Sorceress collar, Archer head scarf): it is left out, the others stay.
    for j in range(3):
        sj = np.zeros(n, bool)
        sj[si[k == j]] = True
        if sj.sum() < 25:
            continue
        near = np.linalg.norm(feat - cen[j], axis=1) < tol
        cand = near & (headnear | (dist > 0.02 * height) | ((dist > BACKGAP[0] * height) & (rel[:, 1] > 0.5 * re))) & (rel[:, 2] > -FLOOR[0] * re) & ~armv
        hj = sj & near
        for _ in range(600):
            g = np.zeros(n, bool)
            g[e[hj[e[:, 1]], 0]] = True
            g[e[hj[e[:, 0]], 1]] = True
            g &= cand & ~hj
            if not g.any():
                break
            hj |= g
        # A hair tie or a band of another colour stops the flood (Archer: the curls under the tie stayed still). Step
        # over it: up to 8 edges through any colour that is off the body, and go on where the hair colour returns.
        off = (headnear | (dist > 0.02 * height)) & (rel[:, 2] > -FLOOR[0] * re) & ~armv & (rel[:, 1] > 0.5 * re)   # behind the head only: in front it ran from blond hair over the skin of the chest (red Archer)
        for _ in range(4):
            br = hj.copy()
            for _ in range(8):
                g = np.zeros(n, bool)
                g[e[br[e[:, 1]], 0]] = True
                g[e[br[e[:, 0]], 1]] = True
                br |= g & off
            new = br & cand & ~hj & (rel[:, 1] > 0.5 * re)
            C.log("hair: colour %d: step over a band: %d bridge vertices, %d hair-coloured vertices behind it" % (j, int((br & ~hj).sum()), int(new.sum())))
            if new.sum() < 30:
                break
            h2 = hj | new
            for _ in range(600):
                g = np.zeros(n, bool)
                g[e[h2[e[:, 1]], 0]] = True
                g[e[h2[e[:, 0]], 1]] = True
                g &= cand & ~h2 & (rel[:, 1] > 0.5 * re)
                if not g.any():
                    break
                h2 |= g
            # the band itself: bridge vertices that lie between the two hair parts (reached from both sides)
            b2 = h2 & ~hj
            for _ in range(8):
                g = np.zeros(n, bool)
                g[e[b2[e[:, 1]], 0]] = True
                g[e[b2[e[:, 0]], 1]] = True
                b2 |= g & off
            hj = h2 | (br & b2)
        low = float((hj & (rel[:, 2] < -2.2 * re) & (dist < 0.03 * height)).mean())
        C.log("hair: colour %d: %d seeds, flood %.1f %% of the mesh, %.1f %% on the body below the shoulders" % (
            j, int(sj.sum()), 100 * hj.mean(), 100 * low))
        if hj.mean() < 0.3 and low < LOWMAX[0]:
            hair |= hj
    if hair.sum() < 50:
        C.log("hair: no hair region")
        return None, None
    deg = np.bincount(e.reshape(-1), minlength=n).astype(np.float32)
    deg[deg == 0] = 1
    for _ in range(3):                                      # specks of another colour inside the hair (highlights)
        t = np.zeros(n, np.float32)
        np.add.at(t, e[:, 0], hair[e[:, 1]])
        np.add.at(t, e[:, 1], hair[e[:, 0]])
        hair |= (t / deg > 0.6) & ~armv
    frac = hair.mean()
    if frac > 0.33:
        C.log("hair: the colour flood took %.0f %% of the mesh (hair colour = body colour?): no hair region" % (100 * frac))
        return None, None
    # the bone a hair vertex follows
    spine = [b for b in names if b in SPINE]
    b2, _, _ = nearest_parts(ch, hd, skip=sorted(set(skip) | (set(names) - set(spine))))
    hb = np.where(d < 1.8 * re, names.index("HEAD"), b2)
    # sway: gap to the body = distance to the faces without a hair vertex
    polys = [p.vertices[:] for p in me.polygons if not any(hair[v] for v in p.vertices)]
    tree = BVHTree.FromPolygons([tuple(v) for v in co.tolist()], polys)
    gap = np.zeros(n, np.float32)
    for i in np.nonzero(hair)[0]:
        rr = tree.find_nearest(co[i].tolist())
        gap[i] = rr[3] if rr[0] is not None else 1.0
    amp = 0.09 * height * sway
    s = hair * smoothstep(1.25 * re, 2.6 * re, d) * amp
    if sway_low:                                            # a helmet, horns or a hat in the hair's colour stay still:
        s = s * smoothstep(0.0, 0.6 * r, -rel[:, 2])        # only what hangs below the skull centre sways (beard, long hair)
    s = np.minimum(s, 0.8 * gap)
    for _ in range(3):
        t = np.zeros_like(s)
        np.add.at(t, e[:, 0], s[e[:, 1]])
        np.add.at(t, e[:, 1], s[e[:, 0]])
        s = np.minimum(s, 0.5 * s + 0.5 * t / deg)          # only down: the gap limit holds
    HAIR.update(sway=(s / amp).astype(np.float32), amp=amp, c=c.tolist(), mask=hair)
    if HAIRBLEND[0] > 0:
        HAIR.update(head=1 - smoothstep(1.4 * re, HAIRBLEND[0] * re, d), low=b2)
    C.log("hair: %d vertices (%.1f %%), colour tolerance %.3f, %d vertices sway, largest %.2f" % (
        int(hair.sum()), 100 * frac, tol, int((s > 0.02 * amp).sum()), float(s.max())))
    return hair, hb


def skin_weights(ch, hd, iterations, skip_bones=(), base=None, sway=1.0, headr=1.0, loose_skirt=False, sway_low=False, skirt=None):
    """(weights [n, bones], bone names): nearest original part, then surface smoothing."""
    me = hd.data
    n = len(me.vertices)
    nb = len(ch.bone_names)
    rigid = np.zeros(n, np.int32)
    if "rigid" in me.attributes:
        me.attributes["rigid"].data.foreach_get("value", rigid)
    skip = sorted({ch.bone_names[b - 1] for b in rigid[rigid > 0]} | set(skip_bones))
    bone, dist, _ = nearest_parts(ch, hd, skip=skip)
    # Fitted arms (fit_arm): an arm vertex takes arm bones only, and nothing else takes a forearm / hand bone.
    # Else cloth that hangs beside the fist or the shield is skinned to the arm and tears (yellow Valkyrie skirt).
    if ARMS and len(ARMS[0][0]) == n:
        every = [b for b in ch.bone_names]
        lower = {b for _, chain in ARMS for b in chain[1:]}
        other = np.ones(n, bool)
        for mask, chain in ARMS:
            other &= ~mask
            b2, _, _ = nearest_parts(ch, hd, skip=sorted(set(skip) | (set(every) - set(chain))))
            bone[mask] = b2[mask]
        b2, _, _ = nearest_parts(ch, hd, skip=sorted(set(skip) | lower))
        wrong = other & np.isin(bone, [every.index(b) for b in lower])
        bone[wrong] = b2[wrong]
        if ARMPIT[0] > 0:
            # the flank under the arm, or cloth far below it, never hangs on the upper arm: it was pulled up as a web
            # when the arm rose (Warriors, spell pose)
            ups = [every.index(chain[0]) for _, chain in ARMS]
            pv = np.empty(n * 3, np.float32)
            me.vertices.foreach_get("co", pv)
            pv = pv.reshape(-1, 3)
            b3, _, _ = nearest_parts(ch, hd, skip=sorted(set(skip) | {b for _, chain in ARMS for b in chain}))
            far = np.zeros(n, bool)
            for ui in ups:
                S = np.array(ch.armature.matrix_world @ ch.armature.pose.bones[every[ui]].head)
                far |= other & (bone == ui) & (pv[:, 2] < S[2] - ARMPIT[0])
            bone[far] = b3[far]
            C.log("armpit: %d vertices taken off the upper arms" % int(far.sum()))
        C.log("arm masks: %s arm vertices, %d other vertices taken off the forearm / hand bones" % (
            [int(m.sum()) for m, _ in ARMS], int(wrong.sum())))
    if base:
        hair, hb = hair_region(ch, hd, base, bone, dist, skip, sway, headr, sway_low)
        if hair is not None:
            bone[hair] = hb[hair]
    bone[rigid > 0] = rigid[rigid > 0] - 1
    C.log("nearest part distance: mean %.3f, 95%% %.3f, max %.3f" % (dist.mean(), np.percentile(dist, 95), dist.max()))
    w = np.zeros((n, nb), np.float32)
    w[np.arange(n), bone] = 1
    if "head" in HAIR:
        h = np.nonzero(HAIR["mask"])[0]
        w[h] = 0
        w[h, HAIR["low"][h]] = 1 - HAIR["head"][h]
        w[h, ch.bone_names.index("HEAD")] += HAIR["head"][h]
    hard = w[rigid > 0].copy()
    e = np.array([ed.vertices[:] for ed in me.edges], np.int64)
    deg = np.bincount(e.reshape(-1), minlength=n).astype(np.float32)
    deg[deg == 0] = 1
    for _ in range(iterations):
        s = np.zeros_like(w)
        np.add.at(s, e[:, 0], w[e[:, 1]])
        np.add.at(s, e[:, 1], w[e[:, 0]])
        w = 0.5 * w + 0.5 * s / deg[:, None]
    if ARMPIT[0] > 0 and ARMS:
        # the armpit stretches far when the arm goes up: spread that over the flank and the inner upper arm
        pv = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", pv)
        pv = pv.reshape(-1, 3)
        zone = np.zeros(n)
        for _, chain in ARMS:
            S = np.array(ch.armature.matrix_world @ ch.armature.pose.bones[chain[0]].head)
            zone = np.maximum(zone, (1 - smoothstep(0.5, 0.95, np.linalg.norm(pv - S - (0, 0, -0.45), axis=1))) * smoothstep(0.1, 0.35, S[2] - pv[:, 2]))
            if os.environ.get("ARMSOFT"):    # <full radius>,<end radius>,<rounds>: the whole shoulder joint too, not only the armpit below it
                q = [float(t) for t in os.environ["ARMSOFT"].split(",")]
                zone = np.maximum(zone, 1 - smoothstep(q[0], q[1], np.linalg.norm(pv - S, axis=1)))
        for _ in range(int(os.environ.get("ARMSOFT", "0,0,16").split(",")[2])):
            s = np.zeros_like(w)
            np.add.at(s, e[:, 0], w[e[:, 1]])
            np.add.at(s, e[:, 1], w[e[:, 0]])
            w += (0.5 * zone)[:, None] * (s / deg[:, None] - w)
    if os.environ.get("ROBE"):
        # A closed long robe: front and back cloth changed from the left leg to the right within a finger's width, so a
        # step pulled that strip out to a plain panel (yellow Wizard). ROBE=<half width>,<z of the feet's top>,<z of the
        # belt>[,<strength>]: the legs share the cloth over that width. The feet keep their own leg.
        q = [float(t) for t in os.environ["ROBE"].split(",")]
        pv = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", pv)
        pv = pv.reshape(-1, 3)
        nm = ch.bone_names
        hips = [k for k in ("L_HIP", "R_HIP") if k in nm]
        side = {}
        for k in hips:
            side[k] = [k] + [b.name for b in ch.armature.pose.bones[k].children_recursive if b.name in nm]
        if len(hips) == 2 and len(side["L_HIP"]) == len(side["R_HIP"]):
            xl, xr = [(ch.armature.matrix_world @ ch.armature.pose.bones[k].head).x for k in hips]
            mid = 0.5 * (xl + xr)
            r = smoothstep(-q[0], q[0], (pv[:, 0] - mid) * (1 if xr > xl else -1))         # share of the right leg
            f = smoothstep(q[1], q[1] + 0.05, pv[:, 2]) * (1 - smoothstep(q[2] - 0.3, q[2], pv[:, 2])) * (q[3] if len(q) > 3 else 1)
            hem = None
            if os.environ.get("ROBEHEM"):
                # Cloth down to the floor between, before and behind the feet (Jackal): skinned to the feet its hem was
                # trodden flat. ROBEHEM=<half width between the feet>,<y in front of the toes>,<y behind the heels>.
                h = [float(t) for t in os.environ["ROBEHEM"].split(",")]
                hem = np.maximum.reduce([1 - smoothstep(h[0] - 0.06, h[0], np.abs(pv[:, 0] - mid)),
                                         1 - smoothstep(h[1] - 0.05, h[1], pv[:, 1]), smoothstep(h[2], h[2] + 0.05, pv[:, 1])])
                hem *= 1 - smoothstep(q[2] - 0.3, q[2], pv[:, 2])
                f = np.maximum(f, hem * (q[3] if len(q) > 3 else 1))
            for a_, b_ in zip(side["L_HIP"], side["R_HIP"]):
                i, j = nm.index(a_), nm.index(b_)
                t = w[:, i] + w[:, j]
                w[:, i] += f * (t * (1 - r) - w[:, i])
                w[:, j] += f * (t * r - w[:, j])
            coat = [nm.index(b) for b in nm if b.startswith("COAT")]
            if len(q) > 4 and q[4] and coat:
                # 5th value: share of the coat tail bones' weight that goes to the legs. The original's coat was open and
                # its tails swing free; on a closed robe they came out as spikes (blue Wizard).
                hi, kn = ([nm.index(side[k][m]) for k in hips] for m in (0, 1))
                kz = (ch.armature.matrix_world @ ch.armature.pose.bones[side["L_HIP"][1]].head).z
                k = np.maximum(q[4] * f, 1 - smoothstep(q[1] + 0.05, q[1] + 0.15, pv[:, 2]))    # shoes: nothing of the tails
                t = k * w[:, coat].sum(1)
                w[:, coat] *= (1 - k)[:, None]
                up = smoothstep(kz - 0.5, kz + 0.5, pv[:, 2])
                for m, side_share in enumerate((1 - r, r)):
                    w[:, hi[m]] += t * side_share * up
                    w[:, kn[m]] += t * side_share * (1 - up)
                C.log("loose robe: %d vertices taken off the coat tails, knee at %.2f" % (int((t > 0.05).sum()), kz))
            if len(q) > 5 and q[5] and "ROOT_PEL" in nm:
                # 6th value: share of the hips. A run brings both feet to the middle line: hung on the legs alone the robe
                # shrank to a stalk seen from the front. Less towards the hem, which has to follow the shoes.
                k = q[5] * f * (0.45 + 0.55 * smoothstep(q[1] + 0.2, q[1] + 1.2, pv[:, 2]))
                for b in side["L_HIP"] + side["R_HIP"]:
                    i = nm.index(b)
                    t = k * w[:, i]
                    w[:, i] -= t
                    w[:, nm.index("ROOT_PEL")] += t
            if hem is not None:
                hip_bone = next((b for b in ("ROOT_PEL", "ROOT_PELVIS") if b in nm), None)
                for k in hips:
                    for b in side[k][2:]:
                        t = hem * w[:, nm.index(b)]
                        w[:, nm.index(b)] -= t
                        w[:, nm.index(side[k][1])] += t * (0.4 if hip_bone else 1)
                        if hip_bone:
                            w[:, nm.index(hip_bone)] += t * 0.6
                C.log("loose robe: %d hem vertices taken off the feet, hips are %s" % (int((hem > 0.5).sum()), hip_bone))
            C.log("loose robe: %d vertices shared by the legs (%s)" % (int((f > 0.5).sum()), " ".join("%s/%s" % t for t in zip(side["L_HIP"], side["R_HIP"]))))
        else:
            C.log("loose robe: no leg pairs: %s" % " ".join(nm))
    # Crotch and kilt: a vertex pulled by BOTH thighs tears when the legs spread. What the two share goes to the
    # pelvis, so the cloth between the legs hangs from the hips instead of stretching from knee to knee.
    if os.environ.get("DUMPV"):                                     # <file.npz>: positions, edges, weights as this step sees them
        pv = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", pv)
        np.savez(os.environ["DUMPV"], v=pv.reshape(-1, 3), e=e, w=w, names=ch.bone_names, arm=sum((m.astype(int) for m, _ in ARMS if len(m) == n), np.zeros(n, int)))
        if os.environ.get("DUMPONLY"):
            raise SystemExit("DUMPONLY")
    names = ch.bone_names
    w0, bare = w.copy(), None                                       # bare: the legs inside the CAPE=t tubes and their weights
    legs = next((t for t in (("L_HIP", "R_HIP"), ("LEFTU#1", "RIGHT#1")) if t[0] in names and t[1] in names), None)
    hip = next((b for b in ("ROOT_PELVIS", "ROOT_PEL", "ROOT") if b in names), None)      # the names are cut to 8 letters in most classes
    if legs and hip and not os.environ.get("NOCROTCH"):
        li, ri, pi = names.index(legs[0]), names.index(legs[1]), names.index(hip)
        both = np.minimum(w[:, li], w[:, ri])
        w[:, li] -= both
        w[:, ri] -= both
        w[:, pi] += 2 * both
    for env, back in (("CAPE", 1), ("APRON", -1)):
        # A cape behind the legs (CAPE) or a long cloth before them (APRON) took the bones of the leg next to it: thigh,
        # shin and foot in bands, so it bent into steps with the knee (Knights, yellow Dwarf). The original has bones of
        # its own for such cloth (LOIN, FLAP, COAT), moved by every animation: the cloth hangs from those, its sides lean
        # with the thighs. <y where the cloth begins>,<z of the belt>[,<the thighs' share at the sides>[,<lowest z>]].
        if not os.environ.get(env) or not legs:
            continue
        # c<z>: instead of a y, the pieces that come loose from the feet when the mesh is cut at that height are the cloth
        cut = os.environ[env].split(",")[0]
        # t<radius>: what lies outside a tube of that radius about each leg (hip - knee - ankle) is the cloth, and what lies
        # inside it keeps no weight of the cloth's bones (yellow Valkyrie: her calves hung on the skirt, its hem on her ankles)
        tube = float(cut[1:]) if cut[0] == "t" else None
        cut = float(cut[1:]) if cut[0] == "c" else None
        q = [float(t) for t in os.environ[env].lstrip("ct").split(",")]
        share, zlow = q[2] if len(q) > 2 else 0.4, q[3] if len(q) > 3 else -9
        arm = ch.armature
        head = lambda b: arm.matrix_world @ arm.pose.bones[b].head
        hy, mid = 0.5 * (head(legs[0]).y + head(legs[1]).y), 0.5 * (head(legs[0]).x + head(legs[1]).x)
        chain = sorted((b for b in names if b.startswith(("LOIN", "FLAP", "COAT")) and back * (head(b).y - hy) > 0.15 and abs(head(b).x - mid) < 0.2),
                       key=lambda b: -head(b).z)
        pv = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", pv)
        pv = pv.reshape(-1, 3)
        m = smoothstep(q[0] - 0.03, q[0] + 0.03, pv[:, 1]) if back > 0 else 1 - smoothstep(q[0] - 0.03, q[0] + 0.03, pv[:, 1])
        if cut is not None:
            ok = pv[:, 2] < cut
            for a_, _ in ARMS:
                if len(a_) == n:
                    ok &= ~a_
            lab = np.arange(n)
            k_ = ok[e].all(1)
            while True:                                             # smallest index of each connected piece
                new = lab.copy()
                np.minimum.at(new, e[k_, 0], lab[e[k_, 1]])
                np.minimum.at(new, e[k_, 1], lab[e[k_, 0]])
                new = new[new]
                if (new == lab).all():
                    break
                lab = new
            feet = np.unique(lab[ok & (pv[:, 2] < pv[:, 2].min() + 0.25)])
            m = (ok & ~np.isin(lab, feet)).astype(float)
        if tube is not None:
            near = np.full(n, 9.0)
            for k in legs:
                js, b = [arm.pose.bones[k]], arm.pose.bones[k]
                while b.children and len(js) < 3:
                    b = b.children[0]
                    js.append(b)
                pt = np.array([tuple(arm.matrix_world @ j.head) for j in js])
                C.log("leg tube %s: %s" % (k, " / ".join("%.2f %.2f %.2f" % tuple(t_) for t_ in pt)))
                o_ = np.argsort(pt[:, 2])
                cx, cy = (np.interp(pv[:, 2], pt[o_, 2], pt[o_, c_]) for c_ in (0, 1))
                if os.environ.get("TUBEAX"):                        # measured on the mesh: height:left x:right x:y:radius, ...
                    ax = np.array([[float(t) for t in r_.split(":")] for r_ in os.environ["TUBEAX"].split(",")])
                    cx = np.interp(pv[:, 2], ax[:, 0], ax[:, 1 if pt[0][0] < mid else 2])
                    cy = np.interp(pv[:, 2], ax[:, 0], ax[:, 3])
                near = np.minimum(near, np.hypot(pv[:, 0] - cx, pv[:, 1] - cy))
            wide = tube * (1 + 0.55 * smoothstep(1.2, 2.2, pv[:, 2]))                        # the thigh is thicker
            if os.environ.get("TUBEAX"):
                wide = np.interp(pv[:, 2], ax[:, 0], ax[:, 4]) + tube                          # tube = the margin then
            m = smoothstep(wide, wide + 0.05, near) * (pv[:, 2] > zlow) * (smoothstep(-0.12, -0.02, back * (pv[:, 1] - hy)))
            leg_ = (1 - m) * (near < wide + 0.05) * (1 - smoothstep(1.9, 2.3, pv[:, 2]))
            cl = [names.index(b) for b in names if b.startswith(("LOIN", "FLAP", "COAT"))] + [names.index(hip)]
            core = leg_ * (1 - smoothstep(1.6, 1.9, pv[:, 2]))        # the leg itself: as it was before the crotch rule (no pelvis in the knee)
            w += core[:, None] * (w0 - w)
            t_ = w[:, cl].sum(1) * leg_
            w[:, cl] *= (1 - leg_)[:, None]
            js = [names.index(b) for b in names if b.startswith(("L_HIP", "L_KNEE", "L_ANKLE", "R_HIP", "R_KNEE", "R_ANKLE"))]
            have = w[:, js].sum(1)
            w[:, js] *= (1 + t_ / np.maximum(have, 1e-3))[:, None]
            bare = core, w.copy()
        m = m * (1 - smoothstep(q[1] - 0.3, q[1], pv[:, 2])) * smoothstep(zlow, zlow + 0.05, pv[:, 2])
        for a_, _ in ARMS:
            if len(a_) == n:
                m = m * ~a_
        m[rigid > 0] = 0
        low = [b for b in names if b in legs or b in chain or b == hip or b.startswith("RIBBO") or any(b in [c.name for c in arm.pose.bones[k].children_recursive] for k in legs)]
        li = [names.index(b) for b in low]
        t = m * w[:, li].sum(1)
        w[:, li] *= (1 - m)[:, None]
        hang = chain or [hip]
        z = np.array([head(b).z for b in hang])
        side = np.sign(head(legs[0]).x - mid) * (pv[:, 0] - mid)              # + towards the left leg
        lean = share * smoothstep(0.1, 0.6, np.abs(side))
        for k, b in enumerate(legs):
            w[:, names.index(b)] += t * lean * ((side > 0) if k == 0 else (side <= 0))
        f = np.zeros((n, len(hang)))
        for k in range(len(hang)):
            up = np.ones(n) if k == 0 else np.clip((z[k - 1] - pv[:, 2]) / max(1e-3, z[k - 1] - z[k]), 0, 1)
            dn = np.ones(n) if k == len(hang) - 1 else np.clip((pv[:, 2] - z[k + 1]) / max(1e-3, z[k] - z[k + 1]), 0, 1)
            f[:, k] = np.minimum(up, dn)
        f /= f.sum(1, keepdims=True)
        for k, b in enumerate(hang):
            w[:, names.index(b)] += t * (1 - lean) * f[:, k]
        C.log("loose robe: %s, %d vertices hang from %s, sides lean %.2f" % (env.lower(), int((t > 0.5).sum()), "/".join(hang), share))
    if loose_skirt:
        # A loose skirt (far from the leg under it) skinned to the knees and ankles opens like a tent when the legs
        # spread (yellow Valkyrie, jump poses). Its lower-leg weight goes to the thigh and the pelvis, and part of
        # its thigh weight to the pelvis: it hangs from the hips and only leans with the thighs.
        arm = ch.armature
        thighs = [b for b in ("L_HIP", "R_HIP", "LEFTU#1", "RIGHT#1") if b in names]
        pel = next((names.index(b) for b in ("ROOT_PEL", "ROOT_PELVIS", "ROOT") if b in names), None)
        loose = smoothstep(0.02, 0.05, dist / float(np.ptp([v.co.z for v in me.vertices])))
        if skirt is not None and len(skirt) == n:               # work/loosecloth.npy: only these vertices are the skirt
            C.log("loose skirt: mask z %.2f to %.2f" % tuple(f(me.vertices[int(i)].co.z for i in np.nonzero(skirt)[0]) for f in (min, max)))
            loose = loose * skirt                               # (boots thicker than the original's leg are not cloth)
        if os.environ.get("SKIRTZ"):                            # <z of the hem>: nothing below it is skirt (boots thicker than the original's leg)
            pv = np.empty(n * 3, np.float32)
            me.vertices.foreach_get("co", pv)
            hz = float(os.environ["SKIRTZ"])
            loose = loose * smoothstep(hz - 0.03, hz + 0.12, pv[2::3])
        up = 0.6 if skirt is None else 0.95                     # known cloth lies close to the thigh: it goes with it, else the thigh cuts through
        moved = 0
        for th in thighs if pel is not None else []:
            ti = names.index(th)
            low = [names.index(b.name) for b in arm.pose.bones[th].children_recursive if b.name in names]
            lw = w[:, low].sum(1) * loose
            w[:, low] *= (1 - loose)[:, None]
            w[:, ti] += up * lw
            w[:, pel] += (1 - up) * lw
            tw = (0.4 if skirt is None else 0.05) * w[:, ti] * loose
            w[:, ti] -= tw
            w[:, pel] += tw
            moved += int((lw > 0.05).sum())
        C.log("loose skirt: %d vertices taken off the lower legs" % moved)
    if bare is not None:                                            # the skirt's rules above are not for the leg under it
        w += bare[0][:, None] * (bare[1] - w)
    if os.environ.get("JUMP", "0") != "0":
        # Weights that jump from one vertex to the next tear the surface into shreds when the bones part. JUMP=<rounds>:
        # only round such places (and four rings about them) the weights are evened out; rigid parts and arms keep theirs.
        fixed = rigid > 0
        for a_, _ in ARMS:
            if len(a_) == n:
                fixed = fixed | a_
        for _ in range(3):
            jump = np.abs(w[e[:, 0]] - w[e[:, 1]]).sum(1) > 0.35
            zone = np.zeros(n, np.float32)
            zone[np.unique(e[jump])] = 1
            for _ in range(4):
                z2 = zone.copy()
                np.maximum.at(z2, e[:, 0], zone[e[:, 1]] * 0.85)
                np.maximum.at(z2, e[:, 1], zone[e[:, 0]] * 0.85)
                zone = z2
            zone[fixed] = 0
            for _ in range(int(os.environ["JUMP"])):
                s = np.zeros_like(w)
                np.add.at(s, e[:, 0], w[e[:, 1]])
                np.add.at(s, e[:, 1], w[e[:, 0]])
                w += (0.5 * zone)[:, None] * (s / deg[:, None] - w)
            C.log("loose robe: jump step, %d vertices" % int((zone > 0).sum()))
    for mask, up, lo, at, dr in ELBOWS:
        # A round elbow: upper and lower arm share the crease over the arm's own thickness
        if len(mask) != n or up not in names or lo not in names:
            continue
        co = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", co)
        x = (co.reshape(-1, 3) - at) @ dr
        k = np.where(mask, smoothstep(-0.13, 0.13, x), 0)
        ui, lw = names.index(up), names.index(lo)
        both = (w[:, ui] + w[:, lw]) * mask
        w[:, ui] = np.where(mask, both * (1 - k), w[:, ui])
        w[:, lw] = np.where(mask, both * k, w[:, lw])
    if CHIN and "HEAD" in names:
        # The portrait's face reaches lower than the original's head part: its chin took the neck's weight and the
        # face sheared when the head turned (Archers, Sorceresses). All above the jaw line is the head bone's alone.
        co = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        cz, cy = CHIN
        jaw = co[:, 2] - cz - 0.5 * np.maximum(0, co[:, 1] - (cy + 0.1))    # height over the jaw line, which rises to the ear
        f = smoothstep(-0.06, 0.0, jaw) * (1 - smoothstep(0.2, 0.26, np.abs(co[:, 0]))) * (1 - smoothstep(0.25, 0.4, co[:, 1] - cy))
        hi = names.index("HEAD")
        C.log("chin: %d face vertices, head weight before: mean %.2f, least %.2f" % (
            int((f > 0.99).sum()), float(w[f > 0.99, hi].mean()), float(w[f > 0.99, hi].min())))
        w *= (1 - f)[:, None]
        w[:, hi] += f
    if os.environ.get("HELMET") and "HEAD" in names:
        # A helmet is one stiff piece: its rim took the chest's weight and the visor bent when the head turned (blue
        # Dwarf). HELMET=<z of its lower edge>,<half width>: all above belongs to the head bone alone.
        cz, cx = [float(q) for q in os.environ["HELMET"].split(",")]
        co = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        f = smoothstep(cz - 0.05, cz, co[:, 2]) * (1 - smoothstep(cx, cx + 0.04, np.abs(co[:, 0])))
        hi = names.index("HEAD")
        C.log("helmet: %d vertices, head weight before: mean %.2f, least %.2f" % (
            int((f > 0.99).sum()), float(w[f > 0.99, hi].mean()), float(w[f > 0.99, hi].min())))
        w *= (1 - f)[:, None]
        w[:, hi] += f
    if os.environ.get("THIGH") and "ROOT_PEL" in names and "L_HIP" in names:
        # Deep thighs of a portrait lie nearer to the pelvis part than to the thin original legs: their back stayed behind
        # at each step and the thigh swelled (yellow Archer). THIGH=<depth factor>,<z, all leg below>,<z, all pelvis above>,<back end>
        q = [float(t) for t in os.environ["THIGH"].split(",")]
        co = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        f = (1 - smoothstep(q[1], q[2], co[:, 2])) * (1 - smoothstep(q[3], q[3] + 0.08, co[:, 1])) * smoothstep(0.0, 0.1, np.abs(co[:, 0]))
        pi = names.index("ROOT_PEL")
        t = w[:, pi] * f
        w[:, pi] -= t
        lx = (ch.armature.matrix_world @ ch.armature.pose.bones["L_HIP"].head).x
        left = co[:, 0] * lx > 0
        w[:, names.index("L_HIP")] += t * left
        w[:, names.index("R_HIP")] += t * ~left
        C.log("thighs: %d vertices taken off the pelvis" % int((t > 0.05).sum()))
    if len(CAPE):
        # A cape fitted as part of the arms follows the hands (green Knight). work/cape.npy (cape_mask.py): these
        # vertices give their arm weight to the torso: the lower part to the hips' root, the upper part to the chest.
        co = np.empty(n * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        f = CAPEF[hd.name]
        ai = [i for i, b in enumerate(names) if any(b in chain for _, chain in ARMS)]
        t = w[:, ai].sum(1) * f
        w[:, ai] *= (1 - f)[:, None]
        up = smoothstep(2.6, 3.3, co[:, 2])
        w[:, names.index("UPPERTOR")] += t * up
        w[:, names.index("ROOT")] += t * (1 - up)
        for _ in range(10):                                 # soft edge to the cloth on the shoulders
            s = np.zeros_like(w)
            np.add.at(s, e[:, 0], w[e[:, 1]])
            np.add.at(s, e[:, 1], w[e[:, 0]])
            w += (0.5 * f)[:, None] * (s / deg[:, None] - w)
        C.log("cape: %d vertices taken off the arms" % int((t > 0.05).sum()))
    w[rigid > 0] = hard                                     # a rigid shell follows its one bone
    idx = np.argsort(-w, 1)[:, 4:]
    np.put_along_axis(w, idx, 0, 1)
    w[w < 0.02] = 0
    w /= w.sum(1, keepdims=True)
    return w


def soften(ch, ob, bones, repeat):
    """Round off the part of `ob` that lies on the given original parts (the box-shaped forearms of the rigid
    original come through the views into the generated shape)."""
    deps = bpy.context.evaluated_depsgraph_get()
    trees = [(p.vertex_groups[0].name in bones, BVHTree.FromObject(p, deps)) for p in ch.parts
             if p["gdl_node"] != "DUMMY"]
    vg = ob.vertex_groups.new(name="_soften")
    idx = []
    for v in ob.data.vertices:
        best, bd = False, 1e9
        for flag, t in trees:
            r = t.find_nearest(v.co)
            if r[0] is not None and r[3] < bd:
                best, bd = flag, r[3]
        if best:
            idx.append(v.index)
    vg.add(idx, 1.0, 'REPLACE')
    bpy.ops.object.select_all(action='DESELECT')
    ob.select_set(True)
    bpy.context.view_layer.objects.active = ob
    md = ob.modifiers.new("soft", 'LAPLACIANSMOOTH')
    md.iterations = repeat
    md.lambda_factor = 1.0
    md.lambda_border = 0.0
    md.use_volume_preserve = True
    md.vertex_group = vg.name
    bpy.ops.object.modifier_apply(modifier="soft")
    g = ob.vertex_groups.get("_soften")
    if g:
        ob.vertex_groups.remove(g)
    return len(idx)


def unpose(ch, hd, w):
    """Move the vertices from the armature's current pose back to the rest pose (inverse linear blend skinning)."""
    arm = ch.armature
    mats = []
    for name in ch.bone_names:
        pb = arm.pose.bones[name]
        mats.append(np.array(pb.matrix @ pb.bone.matrix_local.inverted()))
    mats = np.array(mats)                                   # [bones, 4, 4]
    me = hd.data
    co = np.empty(len(me.vertices) * 3, np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(-1, 3)
    blend = np.einsum("nb,bij->nij", w, mats)
    inv = np.linalg.inv(blend)
    p = np.concatenate([co, np.ones((len(co), 1), np.float32)], 1)
    rest = np.einsum("nij,nj->ni", inv, p)[:, :3]
    me.vertices.foreach_set("co", rest.astype(np.float32).reshape(-1))
    me.update()


def assign_groups(ch, ob, w):
    for g in list(ob.vertex_groups):
        ob.vertex_groups.remove(g)
    for b, name in enumerate(ch.bone_names):
        col = w[:, b]
        nz = np.nonzero(col)[0]
        if len(nz) == 0:
            continue
        vg = ob.vertex_groups.new(name=name)
        for i in nz:
            vg.add([int(i)], float(col[i]), 'REPLACE')
    mod = ob.modifiers.new("Armature", 'ARMATURE')
    mod.object = ch.armature
    ob.parent = ch.armature


def make_lod(src, name, tris):
    o = src.copy()
    o.data = src.data.copy()
    o.name = name
    for c in src.users_collection:
        c.objects.link(o)
    bpy.ops.object.select_all(action='DESELECT')
    o.select_set(True)
    bpy.context.view_layer.objects.active = o
    d = o.modifiers.new("dec", 'DECIMATE')
    d.ratio = tris / sum(len(p.vertices) - 2 for p in o.data.polygons)
    d.delimit = {'UV'}
    bpy.ops.object.modifier_move_to_index(modifier="dec", index=0)
    bpy.ops.object.modifier_apply(modifier="dec")
    return o


CAPE = []   # work/cape.npy: x, y, z, weight of the cape's vertices
CAPEF = {}  # object name -> that weight per vertex, taken before the arms are fitted


def cape_factor(objs):
    kd = mathutils.kdtree.KDTree(len(CAPE))
    for i, q in enumerate(CAPE):
        kd.insert(q[:3], i)
    kd.balance()
    for ob in objs:
        hit = [kd.find(v.co) for v in ob.data.vertices]
        CAPEF[ob.name] = np.array([CAPE[i][3] if d < 0.06 else 0 for _, i, d in hit], np.float32)


ARMPIT = [0.0]   # --armpit: body vertices more than this below the shoulder joint never follow the upper arm; soft blend round the armpit
HANDZ = [None]   # --hand-z: nothing below this height is taken for the hand (a skirt wider than the fists: Jackal)
ELBOW = [0.0]    # --elbow: our elbow's place on the line shoulder -> palm (0.54); 0 = the old fit of the whole arm as one line
ELBOWS = []      # (vertex mask of LOD0, upper bone, lower bone, elbow place, direction there) per fitted arm, set by fit_arm
ARMS = []        # (vertex mask of LOD0, bone names shoulder -> fingers) per fitted arm, set by fit_arm


def fit_arm(ch, objs, should, hand, palm=0.87, radius=0.6):
    """Move the arm of the generated meshes onto the original's arm: about the shoulder joint, turn the line
    shoulder -> palm onto the line shoulder -> original hand centre and stretch it ALONG the arm to the same
    length (thickness kept). Blended in over the first third of the arm, so the shoulder itself stays.
    The palm of the generated arm = `palm` of the way from the shoulder to the fingertips."""
    deps = bpy.context.evaluated_depsgraph_get()
    S = np.array(ch.armature.matrix_world @ ch.armature.pose.bones[should].head)
    part = [p for p in ch.parts if p["gdl_node"] != "DUMMY" and p.vertex_groups[0].name == hand][0]
    ev = part.evaluated_get(deps)
    pv = np.array([ev.matrix_world @ v.co for v in ev.data.vertices])
    H = (pv.min(0) + pv.max(0)) / 2
    L0 = np.linalg.norm(H - S)
    a0 = (H - S) / L0
    V = np.array([v.co[:] for v in objs[0].data.vertices]) - S
    t = V @ a0
    r = np.linalg.norm(V - np.outer(t, a0), axis=1)
    far = (t > 0.5 * L0) & (r < 1.5 * radius + 0.35 * t)          # wide cone: the arm may point elsewhere
    if HANDZ[0] is not None:
        far &= V[:, 2] + S[2] > HANDZ[0]
    order = np.argsort(t[far])[-max(8, int(far.sum() * 0.01)):]
    tip = V[far][order].mean(0)
    side = np.sign(S[0]) * V[:, 0]
    if np.sign(S[0]) * tip[0] < 0.3 * np.linalg.norm(tip):
        # the farthest points are not the hand but a wide skirt or a foot straight below (yellow Sorceress): a
        # generated arm always points well outwards, so only points beside the body count
        wide = far & (side > 0.3 * L0)
        far = wide if wide.sum() >= 8 else far & (side > 0.12 * L0)   # hands close to the hips (Tigress)
        order = np.argsort(t[far])[-max(8, int(far.sum() * 0.01)):]
        tip = V[far][order].mean(0)
        C.log("fit arm %s: farthest points were below the body, looked again beside it" % should)
    P = tip * palm
    L1 = np.linalg.norm(P)
    a1 = P / L1
    rot = np.array(Vector(a1).rotation_difference(Vector(a0)).to_matrix())
    C.log("fit arm %s: palm %.3f from the shoulder, original hand %.3f (stretch %.3f), turn %.1f degrees" % (
        should, L1, L0, L0 / L1, math.degrees(math.acos(max(-1.0, min(1.0, float(a1 @ a0)))))))
    C.log("fit arm %s: shoulder %s, original hand direction %s, generated %s" % (
        should, np.round(S, 2), np.round(a0, 2), np.round(a1, 2)))
    if ELBOW[0] > 0:
        # The game's arm is not straight in this pose (up to 39 degrees at the elbow) and its elbow is not in the middle,
        # so an arm fitted as one line folds beside the joint. Here: shoulder -> elbow and elbow -> palm apart.
        fore = ch.armature.pose.bones[should].children[0]
        for b in ch.armature.pose.bones[should].children:
            if hand in [c.name for c in b.children_recursive]:
                fore = b
        Eb = np.array(ch.armature.matrix_world @ fore.head) - S
        d1, d2 = Eb, (H - S) - Eb
        l1, l2 = np.linalg.norm(d1), np.linalg.norm(d2)
        d1, d2 = d1 / l1, d2 / l2
        rot1 = np.array(Vector(a1).rotation_difference(Vector(d1)).to_matrix())
        rot2 = np.array(Vector(a1).rotation_difference(Vector(d2)).to_matrix())
        e = ELBOW[0]
        # our arm's middle line (its shoulder sits lower than the game's joint): offset from the line shoulder -> palm
        V = np.array([v.co[:] for v in objs[0].data.vertices]) - S
        u = V @ a1 / L1
        q = V - np.outer(u * L1, a1)
        near = np.linalg.norm(q, axis=1) < 0.34
        us, cs = [], []
        for k in np.arange(0.36, 0.96, 0.04):
            b = near & (np.abs(u - k) < 0.025)
            if b.sum() > 8:
                us.append(k)
                cs.append((np.percentile(q[b], 4, axis=0) + np.percentile(q[b], 96, axis=0)) / 2)
        fit = [np.polyfit(us, np.array(cs)[:, j], 1) for j in range(3)] if len(us) > 4 else [np.zeros(2)] * 3
        mid = lambda x: np.stack([np.polyval(f, np.clip(x, 0.3, 1.0)) for f in fit], 1)
        C.log("fit arm %s: game elbow %s, upper %.2f lower %.2f; ours %.2f %.2f, middle line off by %.2f at the elbow, %.2f at the palm" % (
            should, np.round(Eb + S, 2), l1, l2, e * L1, (1 - e) * L1, np.linalg.norm(mid(np.array([e]))), np.linalg.norm(mid(np.array([1.0])))))
        line = os.environ.get("ARMLINE")
        if line:
            # ARMLINE=<where our shoulder is on the line, share of the arm>: the upper arm turns about OUR shoulder, not about the
            # game's joint, which lies further out and higher: flesh was dragged out to it (thick, stretched upper arms).
            cen = lambda x: x * L1 * a1 + np.array([np.polyval(f, max(x, 0.0)) for f in fit])
            m0 = cen(float(line))
            own, aim = cen(e) - m0, Eb - m0
            lo_, la_ = np.linalg.norm(own), np.linalg.norm(aim)
            rotu = np.array(Vector(own / lo_).rotation_difference(Vector(aim / la_)).to_matrix())
            C.log("fit arm %s: our shoulder %s, %.2f from the joint; upper arm %.2f -> %.2f, turn %.0f degrees" % (
                should, np.round(m0 + S, 2), np.linalg.norm(m0), lo_, la_, math.degrees(math.acos(min(1.0, float(own @ aim) / lo_ / la_)))))
    for ob in objs:
        V = np.array([v.co[:] for v in ob.data.vertices]) - S
        t = V @ a1
        perp = V - np.outer(t, a1)
        r = np.linalg.norm(perp, axis=1)
        w = np.clip(t / (0.33 * L1), 0, 1)
        w = w * w * (3 - 2 * w) * np.clip((1.5 * radius - r) / (0.5 * radius), 0, 1)
        if ob.name in CAPEF:                                    # the cape stays where it hangs
            w = w * np.clip(1 - 1.25 * CAPEF[ob.name], 0, 1)
        if ELBOW[0] > 0 and line:
            su = (V - m0) @ own / lo_ ** 2
            w = smoothstep(-0.05, 0.4, su) * np.clip((1.5 * radius - r) / (0.5 * radius), 0, 1) * (np.clip(1 - 1.25 * CAPEF[ob.name], 0, 1) if ob.name in CAPEF else 1)
        # Only the arm itself: vertices joined to the hand by mesh edges INSIDE the moved zone. Without this a
        # skirt or hair lock that hangs beside the fist is turned with the arm (yellow Valkyrie: skirt torn open).
        E = np.zeros(len(ob.data.edges) * 2, dtype=np.int64)
        ob.data.edges.foreach_get("vertices", E)
        E = E.reshape(-1, 2)
        # ... and not towards the body: below the armpit the zone ends 0.4 inside the arm's axis, so the walk
        # cannot go down the flank into a skirt (the shield side, outwards, stays open).
        inward = np.array([-np.sign(S[0]), 0.0, 0.0])
        inward = inward - (inward @ a1) * a1
        inward /= np.linalg.norm(inward)
        pin = perp @ inward
        f = np.clip((0.45 - pin) / 0.2, 0, 1)                   # at the shoulder: chest cloth beside it stays
        w = w * (f + (1 - f) * np.clip((t / L1 - 0.2) / 0.2, 0, 1))
        cyl = w > 0
        zone = cyl & ((pin < 0.4) | (t < 0.3 * L1))
        Ea = E[cyl[E[:, 0]] & cyl[E[:, 1]]]

        def walk(reach, ok):
            e = Ea[ok[Ea[:, 0]] & ok[Ea[:, 1]]]
            while True:
                n = int(reach.sum())
                reach[e[reach[e[:, 1]], 0]] = True
                reach[e[reach[e[:, 0]], 1]] = True
                if int(reach.sum()) == n:
                    return reach

        reach = walk(zone & (np.linalg.norm(V - tip, axis=1) < 0.5 * radius), zone)
        # second walk, from the forearm, below the armpit only: the inner side of a thick arm or bracer lies more
        # than 0.4 inside the axis and would be left behind as spikes (yellow Valkyrie, shield arm)
        thick = cyl & (pin < float(os.environ.get("THICKARM", "0.65"))) & (t >= 0.3 * L1)   # Warriors 0.45: the walk took a strip of flank and belt with it
        reach |= walk(reach & (t > 0.5 * L1), thick | (reach & (t >= 0.3 * L1)))
        if os.environ.get("GEOARM"):
            # GEOARM=<slack>: arms that hang close to the waist (Tigress, Jackal) took strips of the flank with them. Along
            # the surface the flank is far from the fist (up the arm and down again): arm = about as far as its place says.
            import heapq
            slack = float(os.environ["GEOARM"])
            nb = [[] for _ in range(len(V))]
            ln = np.linalg.norm(V[E[:, 0]] - V[E[:, 1]], axis=1)
            for (i, j), d_ in zip(E.tolist(), ln.tolist()):
                nb[i].append((j, d_))
                nb[j].append((i, d_))
            seed = np.nonzero(reach & (np.linalg.norm(V - tip, axis=1) < 0.3 * radius))[0]
            geo = np.full(len(V), 1e9)
            geo[seed] = 0
            heap = [(0.0, int(i)) for i in seed]
            while heap:
                d_, i = heapq.heappop(heap)
                if d_ > geo[i] or d_ > 2 * L1:
                    continue
                for j, e_ in nb[i]:
                    if d_ + e_ < geo[j]:
                        geo[j] = d_ + e_
                        heapq.heappush(heap, (geo[j], j))
            keep = np.clip((1.2 * np.maximum(L1 - t, 0) + slack - geo) / 0.12, 0, 1)
            C.log("fit arm %s: %s surface distance: %d vertices are not the arm" % (should, ob.name, int((reach & (keep < 0.5) & (w > 0.05)).sum())))
            reach &= keep > 0
            w = w * keep
        if os.environ.get("FLANK"):
            # FLANK=<half width>,<top z>: below the armpit everything nearer to the middle than this is the body, never the arm
            # (Tigress: strips of her bodice stood out under the arms)
            fx, fz = [float(q) for q in os.environ["FLANK"].split(",")]
            keep = np.maximum(np.clip((np.abs(V[:, 0] + S[0]) - fx) / 0.04, 0, 1), np.clip((V[:, 2] + S[2] - fz) / 0.12, 0, 1))
            C.log("fit arm %s: %s flank: %d vertices are the body; box %s .. %s" % (should, ob.name, int((reach & (keep < 0.5) & (w > 0.05)).sum()), V.min(0).round(2), V.max(0).round(2)))
            reach &= keep > 0
            w = w * keep
        n = int(reach.sum())
        C.log("fit arm %s: %s %d of %d zone vertices belong to the arm" % (should, ob.name, n, int(zone.sum())))
        w = w * reach
        if ob is objs[0]:                # for skin_weights: these vertices are this arm, all others are not
            chain = [should] + [b.name for b in ch.armature.pose.bones[should].children_recursive]
            ARMS.append((reach & (t > 0.3 * L1), chain))
        # an arm made much shorter keeps its proportions: thickness follows by the square root of the stretch
        # (the portrait Wizards' arms came out short and thick at stretch 0.75)
        thin = min(1.0, L0 / L1 / 0.92) ** 0.5
        new = (np.outer(t * L0 / L1, a1) + perp * thin) @ rot.T
        if ELBOW[0] > 0:
            u = t / L1
            pq = perp - mid(u)
            th1, th2 = min(1.0, l1 / (e * L1) / 0.92) ** 0.5, min(1.0, l2 / ((1 - e) * L1) / 0.92) ** 0.5
            over = np.maximum(u - 1, 0) * L1                    # the fingers beyond the palm keep their length
            n1 = np.outer(u / e * l1, d1) + (pq * th1) @ rot1.T
            if line:
                qu = V - m0 - np.outer(su, own)
                n1 = m0 + np.outer(su, aim) + (qu * min(1.0, la_ / lo_ / 0.92) ** 0.5) @ rotu.T
            n2 = Eb + np.outer((np.minimum(u, 1) - e) / (1 - e) * l2 + over, d2) + (pq * th2) @ rot2.T
            k = smoothstep(e - 0.1, e + 0.1, u)[:, None]
            new = n1 * (1 - k) + n2 * k
            if ob is objs[0]:
                bis = (d1 + d2) / np.linalg.norm(d1 + d2)
                ELBOWS.append((reach & (u > 0.25), should, fore.name, Eb + S, bis))
        out = V + w[:, None] * (new - V) + S
        ob.data.vertices.foreach_set("co", out.astype(np.float32).ravel())
        ob.data.update()


def lift_shoulders(ch, objs, pairs, palm, head, off=None, wide=0.0):
    """The generated figures' shoulders lie lower than the game's joints (up to 0.3), but fit_arm puts elbow and palm onto
    the game's: the upper arm then ran out level from a low shoulder in place of hanging from it (user, all Valkyries:
    "shoulders look bad and the arms"). Raise the chest from the waist up so the shoulders meet the joints; neck and head
    follow by the share `head`; `wide`: each shoulder that much further out. head < 0: only measure. off: the lift itself in place of the measured one."""
    V = np.array([v.co[:] for v in objs[0].data.vertices])
    low, z0 = [], []
    for pair in pairs:
        should, hand = pair.split(":")
        S = np.array(ch.armature.matrix_world @ ch.armature.pose.bones[should].head)
        sg = np.sign(S[0])
        D = V - S
        far = (sg * D[:, 0] > 0.55) & (np.abs(D[:, 1]) < 0.9) & (np.linalg.norm(D, axis=1) < 2.6)
        r = np.linalg.norm(D[far], axis=1)
        tip = D[far][np.argsort(r)[-max(8, int(far.sum() * 0.02)):]].mean(0)
        L1 = np.linalg.norm(tip)
        a1 = tip / L1
        u = D @ a1 / L1
        q = D - np.outer(u * L1, a1)
        near = np.linalg.norm(q, axis=1) < 0.45
        us, cs = [], []
        for k in np.arange(0.24, 0.6, 0.04):                    # the upper arm's middle line, drawn back to the joint
            b = near & (np.abs(u - k) < 0.025)
            if b.sum() > 8:
                us.append(k)
                cs.append((np.percentile(q[b], 4, axis=0) + np.percentile(q[b], 96, axis=0)) / 2)
        m = np.array([np.polyval(np.polyfit(us, np.array(cs)[:, j], 1), 0.12) for j in range(3)]) if len(us) > 4 else np.zeros(3)
        cut = (np.abs(D[:, 0]) < 0.05) & (np.abs(D[:, 1]) < 0.45) & (np.abs(D[:, 2]) < 0.6)
        C.log("shoulder %s: joint %s, our arm's middle line there %s, top of the shoulder %.2f over the joint" % (
            should, np.round(S, 2), np.round(m, 2), D[cut, 2].max() if cut.any() else 0))
        low.append(m[2])
        z0.append(S[2])
    d = -float(np.mean(low)) if off is None else off
    if head < 0 or d < 0.03:
        return
    zs = float(np.mean(z0)) - 0.12
    for ob in objs:
        co = np.empty(len(ob.data.vertices) * 3, np.float32)
        ob.data.vertices.foreach_get("co", co)
        co = co.reshape(-1, 3)
        z = co[:, 2] + d
        g = smoothstep(zs - 1.15, zs, z)
        up = smoothstep(zs + 0.2, zs + 0.6, z) * smoothstep(0.75, 0.45, np.abs(co[:, 0]))      # neck and head, not a raised pauldron
        co[:, 2] += d * g * (1 - (1 - head) * up)
        co[:, 0] += wide * np.sign(co[:, 0]) * smoothstep(0.12, 0.5, np.abs(co[:, 0])) * smoothstep(zs - 0.9, zs - 0.2, z) * (1 - up)
        ob.data.vertices.foreach_set("co", co.ravel())
        ob.data.update()
    C.log("shoulders raised by %.2f, the head by %.2f" % (d, d * head))


def run(args):
    game, cls, variant, work = args[:4]
    base = C.opt(args, "--base")
    it = int(C.opt(args, "--smooth", "10"))
    size = int(C.opt(args, "--size", "2048"))
    bpy.ops.wm.open_mainfile(filepath=os.path.join(work, "master.blend"))
    scene = bpy.context.scene
    master, lod0 = bpy.data.objects["master"], bpy.data.objects["LOD0"]
    normal, ao, orm = (os.path.join(work, n) for n in ("normal.png", "ao.png", "orm.png"))
    static = "--static" in args
    ch = None
    if not static:
        ch = K.build(game, cls, variant)
        # --hand-parts LEFTHAND:1: that node's object = the hand (its first part) + a weapon (Jester's wand, Hyena's
        # bone). Only the hand counts for the arm fit and the weights: with the wand in it the arm was fitted to the
        # middle of the wand (0.9 too long) and the HD fist hung far from the wand. bl_hd_wand.py adds the weapon
        # to the HD model afterwards.
        for spec in [b for b in C.opt(args, "--hand-parts", "").split(",") if b]:
            node, keep_n = spec.split(":")
            for p in ch.parts:
                if p["gdl_node"] == node:
                    import bmesh
                    bm = bmesh.new()
                    bm.from_mesh(p.data)
                    # by place, not by part number: the parts differ per colour (see bl_gripmeasure.sub_object)
                    org = ch.armature.matrix_world @ ch.armature.data.bones[node].head_local
                    mw = p.matrix_world
                    gone = [f for f in bm.faces if max((mw @ v.co - org).length for v in f.verts) >= 0.42]
                    bmesh.ops.delete(bm, geom=gone, context='FACES')
                    bm.to_mesh(p.data)
                    bm.free()
                    p.data.update()
                    C.log("hand parts %s: %d weapon faces left out, %d hand faces" % (node, len(gone), len(p.data.polygons)))
        R.apply_apose(ch)
        for p in ch.parts:
            p.hide_render = True
        skirt = None
        CAPE[:] = np.load(os.path.join(work, "cape.npy")).tolist() if os.path.exists(os.path.join(work, "cape.npy")) else []
        lc = os.path.join(work, "loosecloth.npy")               # places of the vertices of a rebuilt skirt (skirt_sorc.py)
        if os.path.exists(lc):
            from mathutils import kdtree
            pts = np.load(lc)
            kd = kdtree.KDTree(len(pts))
            for i, q in enumerate(pts):
                kd.insert(q, i)
            kd.balance()
            skirt = np.array([kd.find(lod0.matrix_world @ v.co)[2] < 1e-4 for v in lod0.data.vertices])
            C.log("loose skirt: %d of %d cloth vertices found" % (int(skirt.sum()), len(pts)))
        ARMPIT[0] = float(C.opt(args, "--armpit", "0"))
        sc = float(C.opt(args, "--scale", "1"))
        if sc != 1:                                             # a portrait whose height counted a topknot that is gone (green Dwarf)
            for ob in (lod0, master):
                co = np.empty(len(ob.data.vertices) * 3, np.float32)
                ob.data.vertices.foreach_get("co", co)
                ob.data.vertices.foreach_set("co", co * sc)
                ob.data.update()
            C.log("scaled by %.3f" % sc)
        ELBOW[0] = float(C.opt(args, "--elbow", "0"))
        HANDZ[0] = float(C.opt(args, "--hand-z", "0")) or None
        dy = float(C.opt(args, "--shift-y", "0"))
        if dy:
            # The Archers' portraits stand 0.36 in front of the original's skeleton (head, chest, hips and feet alike):
            # every bone turned about a point behind the body (stretched neck, elbows too high). out/fitover.py shows it.
            for ob in (lod0, master):
                co = np.empty(len(ob.data.vertices) * 3, np.float32)
                ob.data.vertices.foreach_get("co", co)
                co[1::3] += dy
                ob.data.vertices.foreach_set("co", co)
                ob.data.update()
            C.log("shifted %.2f back onto the skeleton" % dy)
        if os.environ.get("THIGH"):                             # slimmer from front to back, full between knee and hip
            k = float(os.environ["THIGH"].split(",")[0])
            for ob in (lod0, master):
                co = np.empty(len(ob.data.vertices) * 3, np.float32)
                ob.data.vertices.foreach_get("co", co)
                co = co.reshape(-1, 3)
                f = smoothstep(1.3, 1.65, co[:, 2]) * (1 - smoothstep(2.05, 2.6, co[:, 2])) * (1 - smoothstep(0.85, 1.0, np.abs(co[:, 0])))
                co[:, 1] += f * (k - 1) * (co[:, 1] - 0.02)
                ob.data.vertices.foreach_set("co", co.ravel())
                ob.data.update()
        if len(CAPE):
            cape_factor((lod0, master))
        pairs = [b for b in C.opt(args, "--fit-arms", "").split(",") if b]
        if pairs:
            lf = os.environ.get("LIFT", "-1").split(",")        # <head's share>[,<lift>]
            lift_shoulders(ch, [lod0, master], pairs, float(C.opt(args, "--palm", "0.87")), float(lf[0]), float(lf[1]) if len(lf) > 1 else None, float(lf[2]) if len(lf) > 2 else 0.0)
            if os.environ.get("MEASURE"):
                deps = bpy.context.evaluated_depsgraph_get()
                og = np.concatenate([np.array([p.evaluated_get(deps).matrix_world @ v.co for v in p.evaluated_get(deps).data.vertices]) for p in ch.parts])
                np.savez(os.environ["MEASURE"], v=np.array([v.co[:] for v in lod0.data.vertices]), o=og, n=[b.name for b in ch.armature.pose.bones],
                         j=np.array([(ch.armature.matrix_world @ b.head)[:] for b in ch.armature.pose.bones]), pa=[b.parent.name if b.parent else "" for b in ch.armature.pose.bones])
                return "measured"
        for pair in pairs:
            fit_arm(ch, [lod0, master], *pair.split(":"), palm=float(C.opt(args, "--palm", "0.87")))
        soft = [b for b in C.opt(args, "--soften", "").split(",") if b]
        if soft:
            rep = int(C.opt(args, "--soften-it", "12"))
            hid = master.hide_viewport
            n0 = soften(ch, lod0, soft, rep)
            n1 = soften(ch, master, soft, rep * 4) if "--nobake" not in args else 0
            C.log("softened %s: %d LOD0 vertices, %d master vertices" % (soft, n0, n1))
        rig = [b for b in C.opt(args, "--rigid", "").split(",") if b]
        if rig and "--nobake" not in args:
            raise SystemExit("--rigid needs --nobake: the shell reuses the textures of an earlier bake")
        if rig:
            split_rigid(ch, lod0, rig)
    lod0.data.materials.clear()
    lod0.data.materials.append(hd_material("HD_%s%s" % (cls, "_" + C.opt(args, "--tag") if C.opt(args, "--tag") else ""), base))
    if "--nobake" not in args:
        bake(scene, lod0, master, 'NORMAL', normal, size)
        C.log("normal map baked")
        master.hide_render = True                      # else the master, lying on LOD0, shadows every texel
        bake(scene, lod0, None, 'AO', ao, size // 2, samples=48)
        master.hide_render = False
        C.log("ambient occlusion baked")
    lod0.data.materials.clear()
    nd = os.path.join(work, "normal_detail.png")
    lod0.data.materials.append(hd_material("HD_%s%s" % (cls, "_" + C.opt(args, "--tag") if C.opt(args, "--tag") else ""), base, nd if os.path.exists(nd) else normal, orm))

    if "--static" in args:
        # a rigid object (weapon): no skeleton; it stays in its own object space
        tag = C.opt(args, "--static")
        lod0.name = "HD_%s_%s_LOD0" % (cls, tag)
        lods = [lod0]
        for k, key, dflt in ((1, "--lod1", "3000"), (2, "--lod2", "1000")):
            lods.append(make_lod(lod0, "HD_%s_%s_LOD%d" % (cls, tag, k), int(C.opt(args, key, dflt))))
        for o in lods:
            C.log("%s: %d verts, %d tris" % (o.name, len(o.data.vertices), len(o.data.polygons)))
        master.hide_render = True
        master.hide_viewport = True
        for o in lods[1:]:
            o.hide_render = True
        scene["gdl_cls"], scene["gdl_variant"], scene["gdl_object"] = cls, variant, tag
        bpy.ops.wm.save_as_mainfile(filepath=os.path.join(work, "hd.blend"))
        return "saved hd.blend (static)"
    for p in ch.parts:
        p.hide_render = False
    bone = C.opt(args, "--bone")
    if bone:
        w = np.zeros((len(lod0.data.vertices), len(ch.bone_names)), np.float32)
        w[:, ch.bone_names.index(bone)] = 1
    else:
        proxy = None
        if "--pelvis" in args:
            proxy = R.pelvis_proxy(ch)
            ch.parts.append(proxy)
        HEADDROP[0] = float(C.opt(args, "--head-drop", "0"))
        if C.opt(args, "--chin", ""):
            CHIN[:] = [float(q) for q in C.opt(args, "--chin", "").split(",")]
            CHIN[1] += float(C.opt(args, "--shift-y", "0"))
        TOLMIN[0] = float(C.opt(args, "--hair-tol", "0.05"))
        LOWMAX[0] = float(C.opt(args, "--hair-low", "0.02"))
        FLOOR[0] = float(C.opt(args, "--hair-floor", "6"))
        HAIRBLEND[0] = float(C.opt(args, "--hair-blend", "0"))
        BACKGAP[0] = float(C.opt(args, "--hair-back", "0.02"))
        w = skin_weights(ch, lod0, it, [b for b in C.opt(args, "--skip", "").split(",") if b],
                         base=base, sway=float(C.opt(args, "--sway", "1")), headr=float(C.opt(args, "--headr", "1")),
                         loose_skirt="--loose-skirt" in args, sway_low="--sway-low" in args,
                         skirt=skirt)
        if proxy is not None:
            ch.parts.remove(proxy)
            bpy.data.objects.remove(proxy)
    # Solid accessories (a quiver on the thigh): work/piece_<BONE>.npy = mask of LOD0 vertices (piece_mask.py). They
    # follow that one bone only; else the piece is skinned half to the hips, half to the leg and bends like rubber.
    import glob
    for pf in sorted(glob.glob(os.path.join(work, "piece_*.npy"))):
        pb_name = os.path.basename(pf)[6:-4]
        m = np.load(pf)
        if pb_name not in ch.bone_names or len(m) != len(w):
            C.log("piece %s: skipped (bone unknown or %d != %d vertices); bones: %s" % (pb_name, len(m), len(w), ch.bone_names))
            continue
        w[m] = 0
        w[m, ch.bone_names.index(pb_name)] = 1
        C.log("piece %s: %d vertices rigid" % (pb_name, int(m.sum())))
    if "--hard-wrist" in args:
        # The game turns the hand about the forearm's axis. Spread over the forearm by soft weights, that turn wrings
        # the forearm like a rag (green Wizard, Archers). The hand's weight becomes a narrow step at the wrist.
        for i, bn in enumerate(ch.bone_names):
            if bn.endswith("WRIST") or bn in ("LEFTHAND", "RIGHTHAN"):
                a = w[:, i].copy()
                b = smoothstep(0.35, 0.65, a)
                rest = np.maximum(1 - a, 1e-6)
                w *= ((1 - b) / rest)[:, None]
                w[:, i] = b
                C.log("hard wrist %s: %d vertices changed" % (bn, int((np.abs(a - b) > 0.02).sum())))
        w /= np.maximum(w.sum(1, keepdims=True), 1e-9)
    unpose(ch, lod0, w)
    for pb in ch.armature.pose.bones:
        pb.matrix_basis = Matrix.Identity(4)
    assign_groups(ch, lod0, w)
    hm = os.path.join(work, "hairmask.npy")
    if os.path.exists(hm):
        os.remove(hm)
    if HAIR:
        vg = lod0.vertex_groups.new(name="SWAY")           # not a bone: bl_gtm.py writes it as the sway bytes
        for i in np.nonzero(HAIR["sway"] > 0.004)[0]:
            vg.add([int(i)], float(HAIR["sway"][i]), 'REPLACE')
        scene["gdl_sway_amp"], scene["gdl_sway_c"] = float(HAIR["amp"]), [float(x) for x in HAIR["c"]]
        np.save(os.path.join(work, "hairmask.npy"), HAIR["mask"])
    np.save(os.path.join(work, "weights.npy"), w)
    tag = C.opt(args, "--tag")
    stem = "HD_%s_%s" % (cls, tag) if tag else "HD_%s" % cls
    lod0.name = stem + "_LOD0"
    lods = [lod0]
    n0 = sum(len(p.vertices) - 2 for p in lod0.data.polygons)
    for k, key in ((1, "--lod1"), (2, "--lod2")):
        t = int(C.opt(args, key, str(int(n0 * (0.45, 0.16)[k - 1])) if tag else ("22000" if k == 1 else "8000")))
        lods.append(make_lod(lod0, "%s_LOD%d" % (stem, k), t))
    for o in lods:
        C.log("%s: %d verts, %d tris" % (o.name, len(o.data.vertices), len(o.data.polygons)))
    col = bpy.data.collections.new("original")
    scene.collection.children.link(col)
    for p in ch.parts:
        for c in p.users_collection:
            c.objects.unlink(p)
        col.objects.link(p)
    col.hide_render = True
    master.hide_render = True
    master.hide_viewport = True
    for o in lods[1:]:
        o.hide_render = True
    scene["gdl_cls"], scene["gdl_variant"] = cls, variant
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(work, "hd.blend"))
    return "saved hd.blend"


if "bl_hd_finish.py" in " ".join(sys.argv):
    C.main(run)
