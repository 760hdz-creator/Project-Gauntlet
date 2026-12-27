"""HD step 1: bring the generated shape into the game's A-pose space, make the LOD0 topology and its UV layout.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_prepare.py <shape.glb> <ref_original/frame.json> <work folder>
        [--lod0 50000] [--noalign] [--retopo | --fine]

Writes master.blend (aligned high-resolution master + LOD0 with UVs) and lod0_apose.obj (for hd_texture.py).
Space: Blender axes of bl_char.py (z up, faces -y), game units, A pose of frame.json.
"""
import json
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def graft_hands(scene, m, fist_path, game, cls, variant, voxel, fit):
    """Replace the hand stumps of the master by a generated fist on each wrist. The fist stands on its wrist
    (wrist down, curled fingers to the front, thumb to its +x): that is a right hand; the left one is its mirror."""
    import bmesh
    import numpy as np
    from mathutils.bvhtree import BVHTree
    import bl_char as K
    import bl_refviews as R
    before = set(bpy.data.objects)
    bpy.ops.import_scene.gltf(filepath=fist_path)
    fo = [o for o in bpy.data.objects if o not in before and o.type == 'MESH'][0]
    bpy.ops.object.select_all(action='DESELECT')
    fo.select_set(True)
    bpy.context.view_layer.objects.active = fo
    bpy.ops.object.parent_clear(type='CLEAR_KEEP_TRANSFORM')
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    bm = bmesh.new()
    bm.from_mesh(fo.data)
    zs = [v.co.z for v in bm.verts]
    cut = min(zs) + 0.15 * (max(zs) - min(zs))                # the stand under the wrist goes
    bmesh.ops.bisect_plane(bm, geom=bm.verts[:] + bm.edges[:] + bm.faces[:], plane_co=(0, 0, cut),
                           plane_no=(0, 0, 1), clear_inner=True)
    bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=0)
    bmesh.ops.triangulate(bm, faces=bm.faces[:])
    F = np.array([v.co[:] for v in bm.verts])
    T = np.array([[v.index for v in f.verts] for f in bm.faces])
    bm.free()
    for o in [o for o in bpy.data.objects if o not in before]:
        bpy.data.objects.remove(o)

    ch = K.build(game, cls, variant)
    rest = {}
    for p_ in ch.parts:
        if p_["gdl_node"] in ("L_WRIST", "R_WRIST"):
            co = np.array([(p_.matrix_world @ v.co)[:] for v in p_.data.vertices])
            rest[p_["gdl_node"]] = (co.min(0), co.max(0))
    R.apply_apose(ch)
    deps = bpy.context.evaluated_depsgraph_get()
    trees = [(p_["gdl_node"], BVHTree.FromObject(p_, deps)) for p_ in ch.parts if p_["gdl_node"] != "DUMMY"]
    new = []
    for node, (lo, hi) in rest.items():
        left = node.startswith("L")
        # right hand: x' = -y, y' = -x, z' = -z (a rotation); left hand: x' = y, y' = -x, z' = -z (its mirror)
        P = np.stack([F[:, 1] if left else -F[:, 1], -F[:, 0], -F[:, 2]], 1)
        size, fs = hi - lo, P.max(0) - P.min(0)
        sc = fit * (size.prod() / fs.prod()) ** (1 / 3)
        P = P * sc
        c = (P.min(0) + P.max(0)) / 2
        off = np.array([(lo[0] + hi[0]) / 2 - c[0], (lo[1] + hi[1]) / 2 - c[1], lo[2] - P[:, 2].min()])
        P = P + off
        pb = ch.armature.pose.bones[node]
        M = np.array(ch.armature.matrix_world @ pb.matrix @ pb.bone.matrix_local.inverted())
        P = P @ M[:3, :3].T + M[:3, 3]
        me = bpy.data.meshes.new("fist_" + node)
        me.from_pydata(P.tolist(), [], (T[:, ::-1] if left else T).tolist())
        ob = bpy.data.objects.new("fist_" + node, me)
        scene.collection.objects.link(ob)
        new.append(ob)
        C.log("%s: original hand box %s, fist scale %.3f" % (node, tuple(round(float(x), 3) for x in size), sc))
        # the stump of the generated shape shrinks into the fist
        centre = np.array(M[:3, :3] @ ((lo + hi) / 2) + M[:3, 3])
        rad = float(np.linalg.norm(size)) * 0.9
        n = 0
        for v in m.data.vertices:
            if (np.array(v.co) - centre).__abs__().max() > rad:
                continue
            best, bd = None, 1e9
            for nm, t in trees:
                r = t.find_nearest(v.co)
                if r[0] is not None and r[3] < bd:
                    best, bd = nm, r[3]
            if best == node:
                v.co = Vector(centre + (np.array(v.co) - centre) * 0.4)
                n += 1
        C.log("%s: %d stump vertices pulled in" % (node, n))
    for o in list(bpy.data.objects):
        if o is not m and o not in new:
            bpy.data.objects.remove(o)
    bpy.ops.object.select_all(action='DESELECT')
    for o in new:
        o.select_set(True)
    m.select_set(True)
    bpy.context.view_layer.objects.active = m
    bpy.ops.object.join()
    m.data.remesh_voxel_size = voxel
    m.data.use_remesh_fix_poles = False
    bpy.ops.object.voxel_remesh()
    for p_ in m.data.polygons:
        p_.use_smooth = True
    C.log("master with hands: %d verts, %d faces" % (len(m.data.vertices), len(m.data.polygons)))


def run(args):
    shape, frame, work = args[:3]
    lod0 = int(C.opt(args, "--lod0", "50000"))
    scene = C.reset_scene()
    fr = json.load(open(frame))
    bpy.ops.import_scene.gltf(filepath=shape)
    objs = [o for o in bpy.data.objects if o.type == 'MESH']
    bpy.ops.object.select_all(action='DESELECT')
    for o in objs:
        o.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]
    if len(objs) > 1:
        bpy.ops.object.join()
    m = bpy.context.view_layer.objects.active
    m.name = "master"
    bpy.ops.object.parent_clear(type='CLEAR_KEEP_TRANSFORM')
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    for o in list(bpy.data.objects):
        if o is not m:
            bpy.data.objects.remove(o)
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.mesh.remove_doubles(threshold=1e-6)
    bpy.ops.mesh.normals_make_consistent(inside=False)
    bpy.ops.object.mode_set(mode='OBJECT')
    lo, hi = C.bounds([m])
    tlo, thi = Vector(fr["lo"]), Vector(fr["hi"])
    s = (thi.z - tlo.z) / (hi.z - lo.z)
    sx = (thi.x - tlo.x) / (hi.x - lo.x)
    C.log("scale by height %.4f, by width %.4f (difference %.1f %%)" % (s, sx, (sx / s - 1) * 100))
    c = (lo + hi) / 2
    tc = (tlo + thi) / 2
    if "--noalign" not in args:          # --noalign: the shape is in character space already (bl_hd_hairshape.py)
        m.data.transform(Matrix.Translation(Vector((tc.x, tc.y, tlo.z))) @ Matrix.Scale(s, 4) @
                         Matrix.Translation(Vector((-c.x, -c.y, -lo.z))))
    m.data.update()
    for p in m.data.polygons:
        p.use_smooth = True
    m.data.materials.clear()
    C.log("master: %d verts, %d tris" % (len(m.data.vertices), len(m.data.polygons)))

    hands = C.opt(args, "--hands")
    if hands:
        game, cls, variant = C.opt(args, "--char").split(",")
        graft_hands(scene, m, hands, game, cls, variant, float(C.opt(args, "--voxel", "0.009")),
                    float(C.opt(args, "--handfit", "1.15")))

    l0 = m.copy()
    l0.data = m.data.copy()
    l0.name = "LOD0"
    scene.collection.objects.link(l0)
    bpy.ops.object.select_all(action='DESELECT')
    l0.select_set(True)
    bpy.context.view_layer.objects.active = l0
    quads = False
    if "--retopo" in args:
        # automatic retopology: an all-quad mesh whose edges follow the form (QuadriFlow), not a decimated soup
        src = l0.data.copy()
        tries = [(0.02, 0), (0.02, 1), (0.03, 0), (0.03, 1), (0.015, 0)] if hands else [(None, 0), (None, 1)]
        tries = [(v_, s_, False) for v_, s_ in tries] + [(0.02, 0, True), (0.035, 0, True), (0.05, 0, True), (0.07, 0, True)]   # coarser = fewer holes in curly hair
        for vox, seed, clean in tries:
            l0.data = src.copy()
            if vox:
                # after the graft the master is a voxel mesh; a coarser voxel copy is a clean closed input
                l0.data.remesh_voxel_size = vox
                bpy.ops.object.voxel_remesh()
            else:
                d = l0.modifiers.new("dec", 'DECIMATE')
                d.ratio = 120000 / len(l0.data.polygons)
                bpy.ops.object.modifier_apply(modifier="dec")
            if clean:
                # QuadriFlow cancels on a non-manifold mesh. Curly hair gives pinched vertices and floating bits even
                # after a voxel remesh: keep the largest island, cut the non-manifold vertices out, close the holes.
                import bmesh
                for _ in range(3):
                    bm = bmesh.new()
                    bm.from_mesh(l0.data)
                    bm.verts.ensure_lookup_table()
                    left, isl = set(bm.verts), []
                    while left:
                        st = [left.pop()]
                        one = set(st)
                        while st:
                            for e in st.pop().link_edges:
                                for w in e.verts:
                                    if w not in one:
                                        one.add(w)
                                        st.append(w)
                        left -= one
                        isl.append(one)
                    big = max(isl, key=len)
                    bad = [w for w in bm.verts if w not in big or not w.is_manifold]
                    nbad = len(bad)
                    bmesh.ops.delete(bm, geom=bad, context='VERTS')
                    bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=0)
                    bmesh.ops.triangulate(bm, faces=bm.faces[:])
                    bmesh.ops.recalc_face_normals(bm, faces=bm.faces[:])
                    nme = sum(1 for e in bm.edges if not e.is_manifold)
                    bm.to_mesh(l0.data)
                    bm.free()
                    l0.data.update()
                    if nbad == 0:
                        break
                C.log("cleaned for QuadriFlow: last pass removed %d vertices, %d non-manifold edges left" % (nbad, nme))
            before = len(l0.data.polygons)
            try:
                r = bpy.ops.object.quadriflow_remesh(mode='FACES', target_faces=lod0 // 2, use_mesh_symmetry=False,
                                                     use_preserve_sharp=False, use_preserve_boundary=False, seed=seed)
                nq = sum(1 for p in l0.data.polygons if len(p.vertices) == 4)
                quads = 'FINISHED' in r and len(l0.data.polygons) != before and nq > 0.9 * len(l0.data.polygons)
            except Exception as ex:
                r = str(ex)
            C.log("QuadriFlow voxel %s seed %d, input %d faces: %s, %d faces" % (vox, seed, before, r, len(l0.data.polygons)))
            if quads:
                break
        if not quads:
            l0.data = src
        C.log("retopology:", "quads %d" % len(l0.data.polygons) if quads else "FAILED, decimating instead")
        if quads:
            sw = l0.modifiers.new("wrap", 'SHRINKWRAP')      # back onto the master's surface
            sw.target = m
            sw.wrap_method = 'NEAREST_SURFACEPOINT'
            bpy.ops.object.modifier_apply(modifier="wrap")
            for p in l0.data.polygons:
                p.use_smooth = True
    if not quads:
        d = l0.modifiers.new("dec", 'DECIMATE')
        d.ratio = lod0 / max(1, sum(len(p.vertices) - 2 for p in l0.data.polygons))
        bpy.ops.object.modifier_apply(modifier="dec")
    bpy.ops.object.mode_set(mode='EDIT')
    bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.mesh.remove_doubles(threshold=1e-5)
    bpy.ops.mesh.delete_loose()
    bpy.ops.mesh.select_all(action='SELECT')
    if not quads:
        bpy.ops.mesh.quads_convert_to_tris()
    bpy.ops.mesh.normals_make_consistent(inside=False)
    if "--fine" not in args:
        bpy.ops.uv.smart_project(angle_limit=1.15, island_margin=0.003, area_weight=0.0, correct_aspect=True)
    bpy.ops.object.mode_set(mode='OBJECT')
    if "--fine" in args:
        # thin ears, ribbons and hems: QuadriFlow tears them, a plain decimation keeps them. Its triangles need a real
        # atlas (smart_project cuts them into thousands of small islands, most of the texture is lost).
        import subprocess
        import numpy as np
        me = l0.data
        tri = np.array([p.vertices[:] for p in me.polygons])
        os.makedirs(work, exist_ok=True)
        a, b = os.path.join(work, "atlas_in.npz"), os.path.join(work, "atlas_uv.npy")
        np.savez(a, v=np.array([v.co[:] for v in me.vertices]), f=tri)
        venv = os.path.expandvars(r"%USERPROFILE%\Projects\3d-gen\.venv\Scripts\python.exe")
        r = subprocess.run([venv, os.path.join(os.path.dirname(os.path.abspath(__file__)), "uv_atlas.py"), a, b],
                           capture_output=True, text=True, env={k: v for k, v in os.environ.items() if not k.startswith("PYTHON")})
        C.log("atlas:", (r.stdout + r.stderr[-400:]).strip())
        uv = np.load(b)
        lay = me.uv_layers.active or me.uv_layers.new(name="UVMap")
        lay.data.foreach_set("uv", uv.reshape(-1).astype(np.float32))      # polygon loops are in the order of tri
        os.remove(a)
        os.remove(b)
    C.log("LOD0: %d verts, %d faces, %d tris" % (len(l0.data.vertices), len(l0.data.polygons), sum(len(p.vertices) - 2 for p in l0.data.polygons)))
    os.makedirs(work, exist_ok=True)
    bpy.ops.object.select_all(action='DESELECT')
    l0.select_set(True)
    bpy.ops.wm.obj_export(filepath=os.path.join(work, "lod0_apose.obj"), export_selected_objects=True,
                          forward_axis='Y', up_axis='Z', export_materials=False, export_normals=True,
                          export_uv=True, export_triangulated_mesh=True)
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(work, "master.blend"))
    return "saved master.blend + lod0_apose.obj"


if "bl_hd_prepare.py" in " ".join(sys.argv):
    C.main(run)
