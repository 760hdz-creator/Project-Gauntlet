"""Put rigid part meshes (cloth, boots) onto a body made without them.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_assemble.py <body hd.blend> <out hd.blend>
        --parts <part hd.blend>,<part hd.blend> [--mirror L_ANKLE:R_ANKLE] [--shrink L_ANKLE,R_ANKLE] [--shrink-to 0.55]
        [--shrink-weights 0.55,0.9] [--drop-hidden] [--under hair] [--under-margin 0.035] [--budget 65000,30000,12000] [--over hair] [--over-margin 0.03]

A part file is bl_hd_finish.py --bone <BONE> --tag <tag>: LOD0..2 with weight 1 on one bone, in the bind pose.
--mirror: a part on the first bone is copied, mirrored left / right, onto the second bone.
--shrink: the body's own surface on these bones (the generated foot) is pulled inside the part that now covers it,
as the hand stumps are pulled into the grafted fists.
--drop-hidden: body faces whose vertices are ALL fully pulled inside a part (weight >= the second --shrink-weights
value) are deleted: they move rigidly with the part that covers them and can never be seen (saves the triangles of
the fist that was melted into the body).
--under: the body's surface may not come through parts whose tag holds this text (hair on a bald head: the
generated skull is larger than the generated hair in places). A body vertex is moved if hair lies just under it
(a ray towards the head's centre hits hair within 0.2 units) and none lies above it; it goes --under-margin below
the hair's surface.
Each part LOD is joined into the body LOD of the same number: one object per LOD, one material slot per piece
(body, tunic, boot), so bl_compare.py and bl_export.py work unchanged and a piece can still be picked by material.
"""
import os
import sys

import bpy
import numpy as np
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def lod_objects(objs):
    return sorted((o for o in objs if o.type == 'MESH' and o.name.startswith("HD_") and "_LOD" in o.name),
                  key=lambda o: o.name)


def run(args):
    body, out = args[:2]
    parts = [p for p in C.opt(args, "--parts", "").split(",") if p]
    bpy.ops.wm.open_mainfile(filepath=body)
    scene = bpy.context.scene
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    body_lods = lod_objects(scene.objects)
    hidden = {o.name[-1]: o.hide_render for o in body_lods}
    new = []
    for path in parts:
        with bpy.data.libraries.load(path) as (src, dst):
            dst.objects = [n for n in src.objects if n.startswith("HD_") and "_LOD" in n]
        for o in dst.objects:
            scene.collection.objects.link(o)
            for md in o.modifiers:
                if md.type == 'ARMATURE':
                    md.object = arm
            o.parent = arm
            new.append(o)
            C.log("part %s: %d tris, bone %s" % (o.name, sum(len(p.vertices) - 2 for p in o.data.polygons),
                                                o.vertex_groups[0].name))
    for o in list(bpy.data.objects):
        if o.type == 'ARMATURE' and o is not arm:
            bpy.data.objects.remove(o)
    mir = C.opt(args, "--mirror")
    if mir:
        a, b = mir.split(":")
        ha, hb = arm.data.bones[a].head_local, arm.data.bones[b].head_local
        for o in [o for o in new if o.vertex_groups[0].name == a]:
            c = o.copy()
            c.data = o.data.copy()
            c.name = o.name.replace("_LOD", "_R_LOD")
            scene.collection.objects.link(c)
            for v in c.data.vertices:
                d = v.co - ha
                v.co = hb + Vector((-d.x, d.y, d.z))
            c.data.flip_normals()
            c.vertex_groups[0].name = b
            c.data.update()
            new.append(c)
        orig = bpy.data.collections.get("original")
        if orig:
            for p in orig.objects:
                if p.get("gdl_node") == b:
                    lo, hi = C.bounds([p])
                    ml, mh = C.bounds([o for o in new if o.vertex_groups[0].name == b and o.name.endswith("LOD0")])
                    C.log("mirror %s: original part %s .. %s, mirrored mesh %s .. %s" % (
                        b, tuple(round(x, 2) for x in lo), tuple(round(x, 2) for x in hi),
                        tuple(round(x, 2) for x in ml), tuple(round(x, 2) for x in mh)))
    shrink = [b for b in C.opt(args, "--shrink", "").split(",") if b]
    k = float(C.opt(args, "--shrink-to", "0.55"))
    w0, w1 = (float(x) for x in C.opt(args, "--shrink-weights", "0.55,0.9").split(","))   # no pull .. full pull
    for bone in shrink:
        cover = [o for o in new if o.vertex_groups[0].name == bone and o.name.endswith("LOD0")]
        if not cover:
            continue
        lo, hi = C.bounds(cover)
        centre = (lo + hi) / 2
        for o in body_lods:
            g = o.vertex_groups.get(bone)
            if g is None:
                continue
            n = 0
            for v in o.data.vertices:
                w = 0.0
                for e in v.groups:
                    if e.group == g.index:
                        w = e.weight
                t = min(1.0, max(0.0, (w - w0) / max(1e-3, w1 - w0)))
                if t > 0:
                    t = t * t * (3 - 2 * t)
                    v.co = v.co.lerp(centre + (v.co - centre) * k, t)
                    n += 1
            o.data.update()
            C.log("%s: %d body vertices on %s pulled inside the part" % (o.name, n, bone))
    if "--drop-hidden" in args and shrink:
        import bmesh
        for o in body_lods:
            gi = [o.vertex_groups[b].index for b in shrink if o.vertex_groups.get(b) is not None]
            bm = bmesh.new()
            bm.from_mesh(o.data)
            dl = bm.verts.layers.deform.active
            full = {v for v in bm.verts if any(v[dl].get(g, 0.0) >= w1 for g in gi)}
            kill = [f for f in bm.faces if all(v in full for v in f.verts)]
            bmesh.ops.delete(bm, geom=kill, context='FACES')
            bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')
            bm.to_mesh(o.data)
            bm.free()
            C.log("%s: %d hidden body faces deleted" % (o.name, len(kill)))
    under = C.opt(args, "--under")
    if under:
        from mathutils.bvhtree import BVHTree
        margin = float(C.opt(args, "--under-margin", "0.035"))
        for cover in [p for p in new if under in p.name and p.name.endswith("LOD0")]:
            bone = cover.vertex_groups[0].name
            me = cover.data
            bvh = BVHTree.FromPolygons([v.co.copy() for v in me.vertices], [tuple(p.vertices) for p in me.polygons])
            for o in body_lods:
                g = o.vertex_groups[bone].index
                hv = [v.co for v in o.data.vertices if any(e.group == g and e.weight > 0.9 for e in v.groups)]
                centre = sum(hv, Vector()) / len(hv)
                n = 0
                for v in o.data.vertices:
                    if not any(e.group == g and e.weight > 0.5 for e in v.groups):
                        continue          # only the part's own bone: moving the back towards the head tears it
                    d = centre - v.co
                    dist = d.length
                    if dist < 1e-4 or dist > 1.6:
                        continue
                    d /= dist
                    hit = bvh.ray_cast(v.co + d * 1e-4, d, min(0.2, dist))
                    if hit[0] is None:
                        continue
                    if bvh.ray_cast(v.co - d * 1e-4, -d, 0.5)[0] is not None:
                        continue                                  # hair above it: it is under the hair already
                    # below the LAST hair surface on the way in (the shell has an outer and an inner side)
                    last = hit[0]
                    while True:
                        h2 = bvh.ray_cast(last + d * 1e-3, d, 0.08)
                        if h2[0] is None:
                            break
                        last = h2[0]
                    v.co = last + d * margin
                    n += 1
                o.data.update()
                C.log("%s: %d body vertices moved under %s" % (o.name, n, cover.name))
    over = C.opt(args, "--over")
    if over:
        # the reverse of --under for the rest of the body: the PART is moved, not the body. A rigid part that lies
        # on skin it does not move with (hair on the back) is lifted to --over-margin above the body's surface.
        from mathutils.bvhtree import BVHTree
        omargin = float(C.opt(args, "--over-margin", "0.03"))
        b0 = body_lods[0].data
        bbvh = BVHTree.FromPolygons([v.co.copy() for v in b0.vertices], [tuple(p.vertices) for p in b0.polygons])
        for cover in [p for p in new if over in p.name]:
            n = 0
            # not above skin of the part's own bone (the skull under hair: --under does that, and lifting the
            # inner side of a shell there pushes it through the outer side)
            og = body_lods[0].vertex_groups.get(cover.vertex_groups[0].name)
            own = [og is not None and any(e.group == og.index and e.weight > 0.5 for e in bv.groups)
                   for bv in b0.vertices]
            for v in cover.data.vertices:
                loc, nor, idx, dist = bbvh.find_nearest(v.co)
                if loc is None or any(own[i] for i in b0.polygons[idx].vertices):
                    continue
                signed = (v.co - loc).dot(nor)
                if -0.15 < signed < omargin:
                    v.co = loc + nor * omargin
                    n += 1
            cover.data.update()
            C.log("%s: %d vertices lifted above the body" % (cover.name, n))
    budget = C.opt(args, "--budget")
    if budget:
        # triangle limits per LOD (LOD0,LOD1,LOD2): the body alone is reduced, the parts keep their triangles
        tri = lambda ob: sum(len(p.vertices) - 2 for p in ob.data.polygons)
        for o, lim in zip(body_lods, (int(x) for x in budget.split(","))):
            extra = sum(tri(p) for p in new if p.name[-1] == o.name[-1])
            if tri(o) + extra > lim:
                md = o.modifiers.new("budget", 'DECIMATE')
                md.ratio = (lim - extra) / tri(o) * 0.995
                bpy.context.view_layer.objects.active = o
                o.hide_set(False)
                o.hide_viewport = False
                bpy.ops.object.modifier_move_to_index(modifier="budget", index=0)
                bpy.ops.object.modifier_apply(modifier="budget")
                C.log("%s: body reduced to %d triangles for the limit %d" % (o.name, tri(o), lim))
    for o in body_lods:
        num = o.name[-1]
        o.hide_set(False)
        o.hide_viewport = False
        bpy.ops.object.select_all(action='DESELECT')
        mine = [p for p in new if p.name[-1] == num]
        new = [p for p in new if p not in mine]            # a joined object is gone
        for p in mine:
            p.hide_set(False)
            p.hide_viewport = False
            p.select_set(True)
        o.select_set(True)
        bpy.context.view_layer.objects.active = o
        bpy.ops.object.join()
        o.hide_render = hidden[num]
        C.log("%s: %d verts, %d tris, materials %s" % (o.name, len(o.data.vertices),
              sum(len(p.vertices) - 2 for p in o.data.polygons), [m.name for m in o.data.materials]))
    bpy.ops.wm.save_as_mainfile(filepath=out)
    return "saved " + out


C.main(run)
