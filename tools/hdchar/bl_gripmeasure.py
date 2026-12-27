"""Does the HD hand hold the weapon? Numbers per model, rest pose (the hand vertices follow the hand bone rigidly,
so the rest pose stands for every pose).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_gripmeasure.py <game> <hd.blend> [--weapon-bone L|R|<node>] [--own 1]

The weapon (bank object WEAP_HOLD) is drawn with the hand bone's matrix (MEASURED fit, see bl_closeup.py). Its handle
(handle()): the piece of the weapon's surface inside the ORIGINAL hand part's box = what the game's own hand holds;
direction = the weapon's long axis (PCA of points on its whole surface; a bow: of the piece), centre = the piece's
median, radius = 1.2 x its median distance from the axis, at most 0.10.
Points on the axis over the hand's width are tested against the HD mesh:
  inside  = share of the axis points inside the mesh (1.0 = the fist closes round the handle, 0 = the handle floats)
  gap     = for the points outside: largest distance to the hand surface minus the handle radius (> 0 = air between)
  hidden  = share of the handle's surface (a band of 0.16 at the hand) under the HD skin: 1.0 = fingers all round,
            0.5 = the handle lies half in the fist, 0 = beside the hand
  cover   = for the points inside: smallest depth under the surface minus the radius (< 0 = the handle shows through
            the skin of the fist on one side)
"""
import os
import sys

import bpy
import numpy as np
from mathutils import Matrix, Vector
from mathutils.bvhtree import BVHTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_gdl as B  # noqa: E402
from bl_closeup import alias  # noqa: E402


HAND_R = 0.42


def sub_object(obj, lo, hi=None):
    """A hand object that holds a weapon (Jester's wand, Hyena's bone), split by place: lo = 0: the hand, lo > 0:
    the weapon. A strip belongs to the hand when all its points lie within HAND_R of the node's origin. Not by part
    number: the parts differ per colour (yellow Jester: hand, stick, head, hat; blue: cuff, hand, stick ...; green:
    hand and stick in ONE part)."""
    import copy
    import gdl_model as G
    o = G.Obj()
    o.index, o.name, o.radius, o.raw = obj.index, obj.name, obj.radius, obj.raw
    o.parts = []
    for part in obj.parts:
        strips = [s for s in part.strips
                  if s.pos and (max(sum(c * c for c in p) for p in s.pos) < HAND_R * HAND_R) == (lo == 0)]
        if strips:
            q = copy.copy(part)
            q.strips = strips
            o.parts.append(q)
    return o


def handle(ch, wb, own=0):
    """The weapon's handle at the hand, in the hand bone's space (Blender axes): (centre, axis, radius, points, half length in the hand)
    or None. own = n > 0: the weapon is part of the hand node's own object, whose first n parts are the hand."""
    names = [n.name for n in ch.nodes]
    ho = K.node_object(ch, names.index(wb)) if wb in names else None
    if own:
        if ho is None:
            return None
        wo, ho = sub_object(ho, own), sub_object(ho, 0, own)
        if not wo.parts or not ho.parts:
            return None
    else:
        wo = ch.bank.by_name.get("WEAP_HOLD")
    if wo is None:
        return None
    wm = B.object_mesh(ch.bank, wo, {})
    wm.transform(K.CONV)
    V = np.array([tuple(v.co) for v in wm.vertices])
    wm.calc_loop_triangles()
    T = np.array([tuple(t.vertices) for t in wm.loop_triangles])
    if len(T) < 8:
        return None                              # Jester / Hyena: a flat quad, the wand is part of LEFTHAND
    a, b, c3 = V[T[:, 0]], V[T[:, 1]], V[T[:, 2]]
    area = np.linalg.norm(np.cross(b - a, c3 - a), axis=1)
    rng = np.random.default_rng(1)
    pick = rng.choice(len(T), 60000, p=area / area.sum())     # points on the surface: a handle is a box with
    r1, r2 = rng.random(60000), rng.random(60000)             # vertices only at its ends
    flip = r1 + r2 > 1
    r1[flip], r2[flip] = 1 - r1[flip], 1 - r2[flip]
    P = a[pick] + (b[pick] - a[pick]) * r1[:, None] + (c3[pick] - a[pick]) * r2[:, None]
    ax = np.linalg.svd(P - P.mean(0), full_matrices=False)[2][0]
    # The grip = the piece of the weapon inside the ORIGINAL hand part (the game's own fit of hand and weapon).
    near = np.zeros((0, 3))
    if ho is not None:
        hm = B.object_mesh(ch.bank, ho, {})
        hm.transform(K.CONV)
        H = np.array([tuple(v.co) for v in hm.vertices])
        lo, hi = H.min(0) - 0.02, H.max(0) + 0.02
        near = P[np.all((P > lo) & (P < hi), axis=1)]
    if len(near) < 150:                           # no hand part: the surface nearest the bone origin
        q0 = P[np.argmin(np.linalg.norm(P, axis=1))]
        near = P[np.linalg.norm(P - q0, axis=1) < 0.15]
    perp = near - np.outer(near @ ax, ax)
    if float(np.percentile(np.linalg.norm(perp - np.median(perp, axis=0), axis=1), 90)) > 0.13:
        ax = np.linalg.svd(near - near.mean(0), full_matrices=False)[2][0]     # a bent weapon (bow): its local axis
        perp = near - np.outer(near @ ax, ax)
    c = np.median(perp, axis=0)
    # median, not a high percentile: the Valkyrie's crossguard reaches into the hand box (0.12 made a balloon fist)
    rad = min(0.10, float(np.median(np.linalg.norm(perp - c, axis=1))) * 1.2)
    t = near @ ax
    half = float(np.percentile(t, 97) - np.percentile(t, 3)) / 2
    return c + ax * float(np.median(t)), ax, rad, near, half


def run(args):
    game, blend = args[:2]
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    wb = C.opt(args, "--weapon-bone", "R")
    wb = alias({"R": "R_WRIST", "L": "L_WRIST"}.get(wb, wb), arm.data.bones.keys())
    for pb in arm.pose.bones:
        pb.matrix_basis.identity()
    bpy.context.view_layer.update()
    lod = int(C.opt(args, "--lod", "0"))
    hd = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)[lod]
    dg = bpy.context.evaluated_depsgraph_get()
    me = hd.evaluated_get(dg).to_mesh()
    vs = [hd.matrix_world @ v.co for v in me.vertices]
    bvh = BVHTree.FromPolygons(vs, [tuple(p.vertices) for p in me.polygons])
    origin = arm.matrix_world @ arm.data.bones[wb].head_local
    hh = handle(ch, wb, int(C.opt(args, "--own", "0")))
    if hh is None:
        return "%s %s: no weapon handle at the hand" % (ch.cls, ch.variant)
    c, ax, rad, near, half = hh
    ins, gaps, covers = 0, [], []
    ts = np.linspace(-half * 0.8, half * 0.8, 9)
    for t in ts:
        p = origin + Vector(c + ax * t)
        loc, nrm, idx, dist = bvh.find_nearest(p)
        if (p - loc).dot(nrm) < 0:
            ins += 1
            covers.append(dist - rad)
        else:
            gaps.append(dist - rad)
    # hidden = share of the handle's own surface, over the fist's width, that lies under the HD skin
    tt = (near - c) @ ax
    band = near[np.abs(tt) < half * 0.8]
    hid = 0
    for q in band[:1500]:
        p = origin + Vector(q)
        loc, nrm, idx, dist = bvh.find_nearest(p)
        hid += (p - loc).dot(nrm) < 0
    hidden = hid / max(1, min(len(band), 1500))
    return "%s %s bone %s: hidden %.2f, handle radius %.3f, axis off the bone origin %.3f, inside %.2f, gap %s, cover %s" % (
        ch.cls, ch.variant, wb, hidden, rad, float(np.linalg.norm(c)), ins / len(ts),
        "%.3f" % max(gaps) if gaps else "-", "%.3f" % min(covers) if covers else "-")


if "bl_gripmeasure.py" in " ".join(sys.argv):
    C.main(run)
