"""HD step 5: export and validate.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_export.py <hd.blend> <game> <out folder> [--anims] [--static]

Writes <name>_LOD0/1/2.glb (glTF 2.0 binary; skinned to the original node names, textures inside), with --anims
also <CLS>_animations.glb (LOD2 mesh + every original sequence as a glTF animation), and validation.json.
Every number in validation.json is measured here; nothing is assumed.
"""
import json
import os
import sys

import bpy
import numpy as np
from mathutils import Matrix

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402

BUDGET = {0: (35000, 65000), 1: (15000, 30000), 2: (5000, 12000)}


def export_glb(path, objs, anims=False):
    bpy.ops.object.select_all(action='DESELECT')
    for o in objs:
        o.hide_set(False)
        o.hide_viewport = False
        o.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]
    bpy.ops.export_scene.gltf(filepath=path, export_format='GLB', use_selection=True, export_yup=True,
                              export_apply=False, export_animations=anims, export_skins=True,
                              export_tangents=True, export_image_format='AUTO',
                              **({"export_animation_mode": 'ACTIONS', "export_force_sampling": True} if anims else {}))


def mesh_stats(o):
    me = o.data
    uv = np.empty(len(me.loops) * 2, np.float32)
    me.uv_layers.active.data.foreach_get("uv", uv)
    infl = [sum(1 for g in v.groups if g.weight > 0) for v in me.vertices]
    wsum = [sum(g.weight for g in v.groups) for v in me.vertices]
    return {"vertices": len(me.vertices), "triangles": sum(len(p.vertices) - 2 for p in me.polygons),
            "uv_min": float(uv.min()), "uv_max": float(uv.max()),
            "max_influences": int(max(infl)) if infl else 0, "unweighted_vertices": int(sum(1 for n in infl if n == 0)),
            "weight_sum_min": float(min(wsum)) if wsum else 0.0, "weight_sum_max": float(max(wsum)) if wsum else 0.0,
            "vertex_groups": [g.name for g in o.vertex_groups]}


def run(args):
    blend, game, out = args[:3]
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    cls, variant = scene["gdl_cls"], scene["gdl_variant"]
    os.makedirs(out, exist_ok=True)
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    for o in lods:
        o.hide_render = False
    val = {"class": cls, "variant": variant, "blender": bpy.app.version_string, "lods": {}, "checks": {}}
    static = "--static" in args
    arm = None if static else next(o for o in scene.objects if o.type == 'ARMATURE')
    for o in lods:
        k = int(o.name[-1])
        path = os.path.join(out, o.name + ".glb")
        export_glb(path, [o] + ([arm] if arm else []))
        st = mesh_stats(o) if not static else {"vertices": len(o.data.vertices), "triangles": len(o.data.polygons)}
        st["glb_bytes"] = os.path.getsize(path)
        if not static:
            lo_b, hi_b = BUDGET[k]
            st["budget"] = [lo_b, hi_b]
            st["in_budget"] = lo_b <= st["triangles"] <= hi_b
        val["lods"][o.name] = st
        C.log("%s: %d tris, %.1f MB" % (o.name, st["triangles"], st["glb_bytes"] / 1e6))
    if not static:
        ch = K.load(game, cls, variant)
        names = [n.name for n in ch.nodes]
        bones = [b.name for b in arm.data.bones]
        val["checks"]["bone_names_match_game"] = names == bones
        val["checks"]["bone_count"] = len(bones)
        world = A.world_matrices(K.rest_pose(ch), ch.nodes)
        rest_world = [K.conv_matrix(m) for m in world]
        err = max((arm.data.bones[n].matrix_local.translation - m.translation).length for n, m in zip(names, rest_world))
        val["checks"]["bind_pose_max_error"] = err
        parents_ok = all((arm.data.bones[n.name].parent.name if arm.data.bones[n.name].parent else None) ==
                         (ch.nodes[n.parent].name if n.parent >= 0 else None) for n in ch.nodes)
        val["checks"]["hierarchy_matches_game"] = parents_ok
        orig = bpy.data.collections.get("original")
        if orig:
            scene_lo, scene_hi = C.bounds(list(orig.objects))
            hlo, hhi = C.bounds([lods[0]])
            val["checks"]["original_bounds"] = [list(scene_lo), list(scene_hi)]
            val["checks"]["hd_bounds"] = [list(hlo), list(hhi)]
            val["checks"]["height_ratio_hd_to_original"] = (hhi.z - hlo.z) / (scene_hi.z - scene_lo.z)
        # every sequence, 5 frames each: skin LOD0 with numpy and look for explosions
        me = lods[0].data
        co = np.empty(len(me.vertices) * 3, np.float32)
        me.vertices.foreach_get("co", co)
        co = np.concatenate([co.reshape(-1, 3), np.ones((len(me.vertices), 1), np.float32)], 1)
        w = np.zeros((len(me.vertices), len(names)), np.float32)
        gi = {g.index: names.index(g.name) for g in lods[0].vertex_groups}
        for v in me.vertices:
            for g in v.groups:
                w[v.index, gi[g.group]] = g.weight
        rest_inv = np.array([np.array(m.inverted()) for m in rest_world])
        rest_h = float(co[:, 2].max() - co[:, 2].min())
        worst, tested, bad = 0.0, 0, []
        edges = np.array([e.vertices[:] for e in me.edges])
        rest_len = np.linalg.norm(co[edges[:, 0], :3] - co[edges[:, 1], :3], axis=1) + 1e-6
        worst_stretch = 0.0
        for seq in ch.anim_tree.sequences:
            n = max(1, seq.num_frames)
            for f in sorted({0, (n - 1) // 4, (n - 1) // 2, 3 * (n - 1) // 4, n - 1}):
                pw = [K.conv_matrix(m) for m in A.world_matrices(A.sample(seq, ch.nodes, float(f)), ch.nodes)]
                sk = np.array([np.array(p) for p in pw]) @ rest_inv
                p = np.einsum("nb,bij,nj->ni", w, sk, co)[:, :3]
                tested += 1
                if not np.isfinite(p).all():
                    bad.append("%s:%d not finite" % (seq.name, f))
                    continue
                joints = np.array([np.array(m.translation) for m in pw])
                d = np.abs(p[:, None, :] - joints[None, :, :]).max(2).min(1).max()     # farthest vertex from any joint
                worst = max(worst, float(d))
                st = np.linalg.norm(p[edges[:, 0]] - p[edges[:, 1]], axis=1) / rest_len
                q = float(np.percentile(st, 99.9))
                if q > worst_stretch:
                    worst_stretch = q
                    long = edges[st > q * 0.8]
                    dom = np.bincount(w[long.ravel()].argmax(1), minlength=len(names))
                    val["checks"]["worst_stretch_at"] = {
                        "sequence": seq.name, "frame": int(f), "edges_over_3x": int((st > 3).sum()),
                        "edges_total": int(len(st)),
                        "bones": {names[i]: int(dom[i]) for i in np.argsort(-dom)[:5] if dom[i]}}
        val["checks"]["animation_frames_tested"] = tested
        val["checks"]["sequences_tested"] = len(ch.anim_tree.sequences)
        val["checks"]["non_finite_frames"] = bad
        val["checks"]["max_vertex_distance_from_nearest_joint"] = worst
        val["checks"]["rest_height"] = rest_h
        val["checks"]["edge_stretch_p99_9_worst"] = worst_stretch
        C.log("animation test: %d frames of %d sequences, farthest vertex from a joint %.2f, worst edge stretch (99.9%%) %.2fx"
              % (tested, len(ch.anim_tree.sequences), worst, worst_stretch))
        if "--anims" in args:
            ch.armature = arm
            ch.bone_names = names
            ch.rest_world = rest_world
            ch.rest_local = [((rest_world[n.parent] if n.parent >= 0 else Matrix.Identity(4)).inverted() @ m)
                             for n, m in zip(ch.nodes, rest_world)]
            count = 0
            for seq in ch.anim_tree.sequences:
                if seq.num_frames > 0:
                    K.make_action(ch, seq)
                    count += 1
            p = os.path.join(out, "%s_animations.glb" % cls)
            mats = lods[-1].data.materials[:]
            export_glb(p, [lods[-1], arm], anims=True)
            val["checks"]["animations_exported"] = count
            val["checks"]["animations_glb_bytes"] = os.path.getsize(p)
            C.log("animations: %d actions, %.1f MB" % (count, os.path.getsize(p) / 1e6))
    # re-import check of LOD0
    path = os.path.join(out, lods[0].name + ".glb")
    bpy.ops.wm.read_factory_settings(use_empty=True)
    bpy.ops.import_scene.gltf(filepath=path)
    # skinned meshes only: the importer can add a helper mesh (bone shape) that is not in the file
    ms = [o for o in bpy.data.objects if o.type == 'MESH' and len(o.vertex_groups)]
    arms = [o for o in bpy.data.objects if o.type == 'ARMATURE']
    val["checks"]["reimport"] = {"meshes": len(ms), "triangles": sum(len(p.vertices) - 2 for o in ms for p in o.data.polygons),
                                 "armatures": len(arms), "bones": len(arms[0].data.bones) if arms else 0,
                                 "images": len([i for i in bpy.data.images if i.size[0] > 0]),
                                 "materials": len([m for m in bpy.data.materials if m.users])}
    with open(os.path.join(out, "validation.json"), "w") as f:
        json.dump(val, f, indent=1)
    return json.dumps(val["checks"], indent=1)[:1500]


C.main(run)
