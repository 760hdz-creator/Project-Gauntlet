"""Hair shape for a rigid hair part, from the ORIGINAL hair polygons (clean edge, original outline), carried onto the
surface of a generated body that has the hair on it (the form and volume of the generated hair), with thickness.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_hairshape.py <game> <CLS> <VARIANT> <master.blend with hair>
        <out.glb> [--node HEAD] [--levels 3] [--thick 0.06] [--lift 0.004] [--weld 0.02] [--piece 10] [--far 0.12]

The result is in character space (A pose): use bl_hd_prepare.py --noalign on it.
The original polygons are subdivided (not original art any more, OURS), each vertex goes to the nearest point of the
generated surface, then the shell gets an inner side (--thick, towards the head).
"""
import os
import sys

import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_refviews as R  # noqa: E402


def run(args):
    import bmesh
    game, cls, variant, master, out = args[:5]
    scene = C.reset_scene()
    ch = K.build(game, cls, variant)
    R.apply_apose(ch)
    node = C.opt(args, "--node", "HEAD")
    head = next(p for p in ch.parts if p["gdl_node"] == node)
    hair = set(R.hair_polygons(head))
    dg = bpy.context.evaluated_depsgraph_get()
    me = bpy.data.meshes.new_from_object(head.evaluated_get(dg))
    me.transform(head.matrix_world)
    bm = bmesh.new()
    bm.from_mesh(me)
    bm.faces.ensure_lookup_table()
    bmesh.ops.delete(bm, geom=[f for f in bm.faces if f.index not in hair], context='FACES')
    bmesh.ops.remove_doubles(bm, verts=bm.verts[:], dist=float(C.opt(args, "--weld", "0.02")))
    # the largest connected piece alone: brows, beard and other dark polygons of the face are not the hood
    left = set(bm.faces)
    groups = []
    while left:
        stack = [left.pop()]
        g = set(stack)
        while stack:
            f = stack.pop()
            for e in f.edges:
                for o in e.link_faces:
                    if o in left:
                        left.discard(o)
                        g.add(o)
                        stack.append(o)
        groups.append(g)
    groups.sort(key=len, reverse=True)
    C.log("hair pieces (polygons):", [len(g) for g in groups])
    keep = int(C.opt(args, "--piece", "10"))        # pieces with fewer polygons go
    bmesh.ops.delete(bm, geom=[f for g in groups[1:] for f in g if len(g) < keep], context='FACES')
    bmesh.ops.delete(bm, geom=[v for v in bm.verts if not v.link_faces], context='VERTS')
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
    bm.to_mesh(me)
    C.log("original hair: %d polygons, %d boundary edges" % (len(bm.faces), sum(e.is_boundary for e in bm.edges)))
    bm.free()
    me.materials.clear()
    ob = bpy.data.objects.new("hair_shape", me)
    scene.collection.objects.link(ob)
    with bpy.data.libraries.load(master) as (src, dst):
        dst.objects = [n for n in src.objects if n == "master"]
    tgt = dst.objects[0]
    scene.collection.objects.link(tgt)
    bpy.ops.object.select_all(action='DESELECT')
    ob.select_set(True)
    bpy.context.view_layer.objects.active = ob
    sub = ob.modifiers.new("sub", 'SUBSURF')
    sub.levels = int(C.opt(args, "--levels", "3"))
    sub.boundary_smooth = 'PRESERVE_CORNERS'
    bpy.ops.object.modifier_apply(modifier="sub")
    sw = ob.modifiers.new("wrap", 'SHRINKWRAP')
    sw.target = tgt
    sw.wrap_method = 'NEAREST_SURFACEPOINT'
    sw.offset = float(C.opt(args, "--lift", "0.004"))
    sw.wrap_mode = 'ABOVE_SURFACE'
    before = [v.co.copy() for v in ob.data.vertices]
    bpy.ops.object.modifier_apply(modifier="wrap")
    far = float(C.opt(args, "--far", "0.12"))        # a vertex that would travel further stays where it was
    back = 0
    for v, b in zip(ob.data.vertices, before):
        if (v.co - b).length > far:
            v.co = b
            back += 1
    C.log("%d of %d vertices not wrapped (further than %.2f)" % (back, len(before), far))
    bm = bmesh.new()                       # the outline first: an even edge without tabs
    bm.from_mesh(ob.data)
    for _ in range(int(C.opt(args, "--edge-smooth", "12"))):
        edge = [v for v in bm.verts if v.is_boundary]
        new = {}
        for v in edge:
            nb = [e.other_vert(v) for e in v.link_edges if e.is_boundary]
            if len(nb) == 2:
                new[v] = v.co * 0.5 + (nb[0].co + nb[1].co) * 0.25
        for v, c in new.items():
            v.co = c
    bmesh.ops.smooth_vert(bm, verts=bm.verts[:], factor=0.5, use_axis_x=True, use_axis_y=True, use_axis_z=True)
    bm.to_mesh(ob.data)
    bm.free()
    sm = ob.modifiers.new("smooth", 'CORRECTIVE_SMOOTH')
    sm.iterations = 3
    sm.factor = 0.5
    sm.use_only_smooth = True
    bpy.ops.object.modifier_apply(modifier="smooth")
    so = ob.modifiers.new("solid", 'SOLIDIFY')
    so.thickness = float(C.opt(args, "--thick", "0.06"))
    so.offset = -1.0
    so.use_even_offset = False
    bpy.ops.object.modifier_apply(modifier="solid")
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.mesh.normals_make_consistent(inside=False)
    bpy.ops.mesh.quads_convert_to_tris()
    bpy.ops.object.mode_set(mode='OBJECT')
    bpy.data.objects.remove(tgt)
    for o in list(bpy.data.objects):
        if o is not ob:
            o.select_set(False)
    ob.select_set(True)
    lo, hi = C.bounds([ob])
    C.log("hair shape: %d verts, %d tris, bounds %s %s" % (len(ob.data.vertices), len(ob.data.polygons),
                                                         [round(x, 3) for x in lo], [round(x, 3) for x in hi]))
    os.makedirs(os.path.dirname(out), exist_ok=True)
    bpy.ops.export_scene.gltf(filepath=out, use_selection=True, export_format='GLB', export_materials='NONE')
    C.log("wrote", out)


if "bl_hd_hairshape.py" in " ".join(sys.argv):
    C.main(run)
