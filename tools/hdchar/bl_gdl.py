"""Blender side of the original model import: bank objects -> meshes, textures -> materials."""
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import gdl_model as G  # noqa: E402


def bank_materials(bank, prefix):
    """One original-look material per texture of the bank."""
    mats = {}
    for t in bank.textures:
        if t.rgba is None:
            m, b = C.principled("%s_tex%02d_missing" % (prefix, t.index))
            b.inputs["Base Color"].default_value = (1, 0, 1, 1)
        else:
            img = C.image_from_rgba("%s_tex%02d" % (prefix, t.index), t.w, t.h, t.rgba)
            has_alpha = any(t.rgba[k] < 250 for k in range(3, len(t.rgba), 4))
            m = C.original_material("%s_tex%02d" % (prefix, t.index), img, has_alpha)
        mats[t.index] = m
    return mats


def object_mesh(bank, obj, mats, name=None, weld=True):
    """A mesh of one bank object in its own (bone) space, game units. Vertices with the same position, normal
    and texture coordinate are welded; file normals become custom normals."""
    verts, vkey, faces, fmat, loop_uv, loop_n = [], {}, [], [], [], []
    slots, slot_of = [], {}
    for part in obj.parts:
        if part.tex not in slot_of:
            slot_of[part.tex] = len(slots)
            slots.append(part.tex)
        for s in part.strips:
            uv = G.uv_of(s)
            idx = []
            for k, p in enumerate(s.pos):
                key = (p, s.nrm[k]) if weld else len(verts)
                if key not in vkey:
                    vkey[key] = len(verts)
                    verts.append(p)
                idx.append(vkey[key])
            for a, b, c in G.triangles(s):
                if len({idx[a], idx[b], idx[c]}) < 3:
                    continue
                faces.append((idx[a], idx[b], idx[c]))
                fmat.append(slot_of[part.tex])
                for k in (a, b, c):
                    loop_uv.append((uv[k][0], 1.0 - uv[k][1]))
                    loop_n.append(s.nrm[k])
    me = bpy.data.meshes.new(name or obj.name)
    me.from_pydata(verts, [], faces)
    for t in slots:
        me.materials.append(mats.get(t))
    me.polygons.foreach_set("material_index", fmat)
    uvl = me.uv_layers.new(name="UVMap")
    for k, uvv in enumerate(loop_uv):
        uvl.data[k].uv = uvv
    me.validate(clean_customdata=False)
    me.update()
    if len(loop_n) == len(me.loops):
        ns = []
        for n in loop_n:
            v = Vector(n)
            ns.append(v.normalized() if v.length > 1e-6 else Vector((0, 0, 1)))
        try:
            me.normals_split_custom_set(ns)
        except Exception as e:  # noqa: BLE001
            C.log("custom normals not set for", me.name, e)
    return me
