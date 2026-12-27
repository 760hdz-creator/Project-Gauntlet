"""Hair as its own rigid piece on the head bone, cut out of the generated body surface.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_hd_hair.py <body hd.blend> <out hd.blend>
        [--bone HEAD] [--zmin 3.7] [--value 0.2] [--sat 0.4]

Why: the generated body is one surface, so long hair that lies on the back is welded to the back. Its lower end
gets the chest's weights, and when the head bows the back's skin is pulled up as a web (Warrior COMBOVAL frame 66).
In the original the hair is part of the rigid HEAD part and lifts off the back.
Rule, per LOD: hair faces = dark, colourless texels of the base colour (value < --value, saturation < --sat) above
--zmin, largest connected patch only (eyebrows and shadows drop out). The patch is split from the body (the border
vertices are doubled), every hair vertex gets weight 1 on --bone, and the hole the hair leaves in the body is
closed with a cap in the hair's colour: under the hair in the bind pose, a dark inside when the hair lifts.
"""
import os
import sys

import bmesh
import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def base_image(o):
    for m in o.data.materials:
        nt = m.node_tree
        for n in nt.nodes:
            if n.type == 'BSDF_PRINCIPLED':
                l = n.inputs["Base Color"].links
                node = l[0].from_node if l else None
                while node is not None and node.type != 'TEX_IMAGE':
                    ins = [i for i in node.inputs if i.links]
                    node = ins[0].links[0].from_node if ins else None
                if node is not None and node.image:
                    return node.image
    return None


def run(args):
    src, out = args[:2]
    bone = C.opt(args, "--bone", "HEAD")
    zmin = float(C.opt(args, "--zmin", "3.7"))
    vmax = float(C.opt(args, "--value", "0.2"))
    smax = float(C.opt(args, "--sat", "0.4"))
    bpy.ops.wm.open_mainfile(filepath=src)
    for o in sorted((o for o in bpy.data.objects if o.type == 'MESH' and o.name.startswith("HD_") and "_LOD" in o.name),
                    key=lambda o: o.name):
        img = base_image(o)
        w, h = img.size
        px = np.empty(w * h * 4, np.float32)
        img.pixels.foreach_get(px)
        px = px.reshape(h, w, 4)[..., :3]
        bm = bmesh.new()
        bm.from_mesh(o.data)
        uvl = bm.loops.layers.uv.active
        dl = bm.verts.layers.deform.active
        gi = o.vertex_groups[bone].index
        hair = set()
        for f in bm.faces:
            c = f.calc_center_median()
            if c.z < zmin:
                continue
            uv = sum((l[uvl].uv for l in f.loops), f.loops[0][uvl].uv * 0) / len(f.loops)
            col = px[int(uv.y % 1.0 * h) % h, int(uv.x % 1.0 * w) % w]
            mx, mn = float(col.max()), float(col.min())
            if mx < vmax and (mx - mn) / max(mx, 1e-4) < smax:
                hair.add(f)
        # largest connected patch
        best, seen = [], set()
        for f in hair:
            if f in seen:
                continue
            comp, stack = [], [f]
            seen.add(f)
            while stack:
                a = stack.pop()
                comp.append(a)
                for e in a.edges:
                    for b in e.link_faces:
                        if b in hair and b not in seen:
                            seen.add(b)
                            stack.append(b)
            if len(comp) > len(best):
                best = comp
        # close pinholes: a face with most neighbours in the patch joins it
        patch = set(best)
        for _ in range(3):
            add = [f for f in bm.faces if f not in patch and f.calc_center_median().z >= zmin and
                   sum(1 for e in f.edges for b in e.link_faces if b in patch) >= len(f.edges) - 1]
            patch.update(add)
        dark_uv = max(best, key=lambda f: f.calc_area()).loops[0][uvl].uv.copy()
        border = {v for f in patch for v in f.verts if any(g not in patch for g in v.link_faces)}
        n_before = len(bm.verts)
        cut = [e for e in bm.edges if len(e.link_faces) == 2 and (e.link_faces[0] in patch) != (e.link_faces[1] in patch)]
        bmesh.ops.split_edges(bm, edges=cut)
        bm.verts.ensure_lookup_table()
        bm.faces.ensure_lookup_table()
        hair_verts = {v for f in patch for v in f.verts}
        for v in hair_verts:
            v[dl].clear()
            v[dl][gi] = 1.0
        # the body's side of the cut: boundary edges that are not on the hair patch
        edges = [e for e in bm.edges if e.is_boundary and not (e.verts[0] in hair_verts or e.verts[1] in hair_verts)]
        r = bmesh.ops.holes_fill(bm, edges=edges, sides=0)
        r2 = bmesh.ops.triangulate(bm, faces=r["faces"])
        mat = next(iter(patch)).material_index
        for f in r2["faces"]:
            f.material_index = mat
            f.smooth = True
            for l in f.loops:
                l[uvl].uv = dark_uv
        bmesh.ops.recalc_face_normals(bm, faces=r2["faces"])
        bm.to_mesh(o.data)
        C.log("%s: hair %d faces (%d found dark, largest patch %d), %d border vertices doubled, cap %d triangles, "
              "open edges left %d" % (o.name, len(patch), len(hair), len(best), len(bm.verts) - n_before,
                                      len(r2["faces"]), sum(1 for e in bm.edges if e.is_boundary)))
        bm.free()
        o.data.update()
    bpy.ops.wm.save_as_mainfile(filepath=out)
    return "saved " + out


if "bl_hd_hair.py" in " ".join(sys.argv):
    C.main(run)
