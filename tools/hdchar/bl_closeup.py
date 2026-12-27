"""Close-up comparison of HD passes against the original and against each other: hips, hands, feet, in poses.
The full-body sheets of bl_compare.py hide damage at this size (Warrior pass f) and hide that a stretch is
harmless (pass e). A pass is judged here.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_closeup.py <game> <out folder>
        --blends e=<hd.blend>,g=<hd.blend> [--poses SEQ:frame,...] [--res 420x420] [--regions hips,hipsback,rhand,lhand,lfoot] [--weapon [--weapon-bone L|R|<node>]] [--keep NODE,NODE]

One sheet per region: row 1 = original, then one row per blend; one column per pose.
"""
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import bl_compare as P  # noqa: E402
import gdl_anim as A  # noqa: E402

POSES = "READY:0,RUN1:5,ATTCHOPR:0,FALLFRNT:8,ATTPWRB:12,VICTORY:15"
# region: node whose original part is the centre, azimuth, elevation, size (units), offset z
REGIONS = {"hips": ("TUNIC_FU", 20, 6, 1.25, 0.0), "hipsback": ("TUNIC_FU", 160, 6, 1.25, 0.0),
           "hipsside": ("TUNIC_FU", 90, 6, 1.25, 0.0),
           # the legs in a walk: front and side
           "legs": ("TUNIC_FU", 20, 6, 3.6, -1.2), "legsside": ("TUNIC_FU", 90, 6, 3.6, -1.2),
           "rhand": ("R_WRIST", -35, 10, 0.62, 0.0), "rhandin": ("R_WRIST", 60, 10, 0.62, 0.0),
           "rhandtop": ("R_WRIST", -35, 60, 0.62, 0.0), "lhand": ("L_WRIST", 35, 10, 0.62, 0.0),
           "head": ("HEAD", 25, 5, 1.0, 0.0), "headl": ("HEAD", 80, 5, 1.0, 0.0), "headr": ("HEAD", -80, 5, 1.0, 0.0),
           "headl45": ("HEAD", 45, 5, 1.0, 0.0), "headr45": ("HEAD", -45, 5, 1.0, 0.0), "hairback": ("HEAD", 155, 10, 1.25, -0.35),
           "hairside": ("HEAD", 90, 5, 1.25, -0.3),
           # upper body with the weapon: front, and from above like the game camera (front and back)
           "body": ("CHEST_SE", 20, 8, 3.6, 0.0), "bodycam": ("CHEST_SE", 40, 48, 3.6, 0.0),
           "bodycamback": ("CHEST_SE", 150, 48, 3.6, 0.0),
           "chestcam": ("CHEST_SE", 55, 45, 2.2, 0.2), "chestcamside": ("CHEST_SE", 100, 45, 2.2, 0.2),
           "lfoot": ("L_ANKLE", 50, 18, 0.75, 0.0), "rfoot": ("R_ANKLE", -50, 18, 0.75, 0.0),
           # grip check: the hand from the outside, the back and above (wider: the whole fist with the handle)
           "rgrip": ("R_WRIST", -60, 12, 0.9, 0.0), "rgripback": ("R_WRIST", -150, 12, 0.9, 0.0),
           "rgriptop": ("R_WRIST", -35, 65, 0.9, 0.0), "rgripin": ("R_WRIST", 60, 12, 0.9, 0.0),
           "lgrip": ("L_WRIST", 60, 12, 0.9, 0.0), "lgripback": ("L_WRIST", 150, 12, 0.9, 0.0),
           "lgriptop": ("L_WRIST", 35, 65, 0.9, 0.0), "lgripin": ("L_WRIST", -60, 12, 0.9, 0.0),
           # shield arm (left forearm): front, outside, back, above
           "larm": ("L_ELBO", 25, 10, 2.0, 0.0), "larmside": ("L_ELBO", 90, 10, 2.0, 0.0),
           "larmback": ("L_ELBO", 155, 10, 2.0, 0.0), "larmtop": ("L_ELBO", 60, 55, 2.0, 0.0)}
# the Warrior's node names -> the same node in the other skeletons (first name the skeleton has)
ALIAS = {"R_WRIST": ("R_WRIST", "RIGHTHAN"), "L_WRIST": ("L_WRIST", "LEFTHAND"), "CHEST_SE": ("CHEST_SE", "UPPERTOR"),
         "TUNIC_FU": ("TUNIC_FU", "ROOT_PEL", "ROOT"), "ROOT_PELVIS": ("ROOT_PELVIS", "ROOT_PEL", "ROOT"),
         "L_ANKLE": ("L_ANKLE", "LEFTHEEL", "LEFTFOOT"), "R_ANKLE": ("R_ANKLE", "RIGHTHEE", "RIGHTFOO"),
         "L_ELBO": ("L_ELBO", "LEFTL#0"), "R_ELBO": ("R_ELBO", "RIGHT#2"), "HEAD": ("HEAD",)}


def alias(name, have):
    for n in ALIAS.get(name, (name,)):
        if n in have:
            return n
    return name


def run(args):
    game, out = args[:2]
    blends = [b.split("=", 1) for b in C.opt(args, "--blends").split(",")]
    poses = [p.split(":") for p in C.opt(args, "--poses", POSES).split(",")]
    res = tuple(int(v) for v in C.opt(args, "--res", "420x420").split("x"))
    regions = C.opt(args, "--regions", "hips,hipsback,hipsside,rhand,lhand,lfoot").split(",")
    os.makedirs(out, exist_ok=True)
    tiles = {r: [] for r in regions}
    for bi, (label, blend) in enumerate(blends):
        bpy.ops.wm.open_mainfile(filepath=blend)
        scene = bpy.context.scene
        ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
        arm = next(o for o in scene.objects if o.type == 'ARMATURE')
        ch.armature = arm
        ch.bone_names = [n.name for n in ch.nodes]
        world = A.world_matrices(K.rest_pose(ch), ch.nodes)
        ch.rest_world = [K.conv_matrix(m) for m in world]
        ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else Matrix.Identity(4)).inverted() @ m)
                         for n, m in zip(ch.nodes, ch.rest_world)]
        orig = bpy.data.collections["original"]
        lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
        hd = lods[0]
        for o in list(scene.objects):
            if o.type in ('LIGHT', 'CAMERA'):
                bpy.data.objects.remove(o)
        weapon = None
        if "--weapon" in args:
            # the axe: its own coordinates put the handle through the right hand box, so it is drawn with the
            # R_WRIST matrix (MEASURED fit of the geometry; the game's attach code is not traced)
            import bl_gdl as B
            wo = ch.bank.by_name.get("WEAP_HOLD")
            # --weapon-bone L / R / <node>: the hand that holds it (default R)
            wb = C.opt(args, "--weapon-bone", "R")
            wb = alias({"R": "R_WRIST", "L": "L_WRIST"}.get(wb, wb), arm.data.bones.keys())
            if wo is not None:
                me = B.object_mesh(ch.bank, wo, B.bank_materials(ch.bank, "weap"))
                me.transform(K.CONV)
                me.flip_normals()
                me.transform(Matrix.Translation(arm.data.bones[wb].head_local))
                weapon = bpy.data.objects.new("WEAP_HOLD", me)
                scene.collection.objects.link(weapon)
                weapon.vertex_groups.new(name=wb).add(list(range(len(me.vertices))), 1.0, 'REPLACE')
                weapon.modifiers.new("Armature", 'ARMATURE').object = arm
                weapon.parent = arm
        cam = C.studio(scene, res=res)
        scene.render.engine = 'BLENDER_EEVEE'
        rows = (["orig"] if bi == 0 else []) + ["hd"]
        for row in rows:
            # --keep NODE,NODE: original parts the game goes on drawing next to the HD mesh (bl_gtm.py --keep):
            # the Jester's / Hyena's LEFTHAND with the wand, the Wizard's CFXPGLOW
            keep = [x for x in C.opt(args, "--keep", "").split(",") if x]
            orig.hide_render = row != "orig" and not keep
            for p in orig.objects:
                p.hide_render = row != "orig" and p.get("gdl_node") not in keep
            for o in lods:
                o.hide_render = True
            hd.hide_render = row == "orig"
            for name, fr in poses:
                seq = ch.anim_tree.find_sequence(name)
                if seq is None:
                    C.log("no sequence", name)
                    continue
                f = min(float(fr), max(0, seq.num_frames - 1))
                K.apply_pose(ch, A.sample(seq, ch.nodes, f))
                for r in regions:
                    node, az, el, size, dz = REGIONS[r]
                    node = alias(node, arm.data.bones.keys())
                    part = [p for p in orig.objects if p.get("gdl_node") == node]
                    if part:
                        lo, hi = C.bounds(part)
                    else:                                  # a node without a part of its own
                        lo = hi = arm.matrix_world @ arm.pose.bones[node].head
                    # the camera turns with the pelvis so "front of the hips" stays the front in every pose
                    pel = alias("ROOT_PELVIS", arm.data.bones.keys())
                    pm = arm.pose.bones[pel].matrix
                    fwd = pm.to_3x3() @ arm.data.bones[pel].matrix_local.to_3x3().inverted() @ Vector((0, -1, 0))
                    import math
                    yaw = math.degrees(math.atan2(fwd.x, -fwd.y))
                    C.aim(cam, lo, hi, az + yaw, el, center=(lo + hi) / 2 + Vector((0, 0, dz)), size=size)
                    p = os.path.join(out, "_%s_%s_%s_%s.png" % (r, label if row == "hd" else "orig", name, fr))
                    C.render(scene, p)
                    tiles[r].append(p)
        C.log("rendered", label)
    cols = len([1 for name, fr in poses])
    for r in regions:
        P.sheet(tiles[r], os.path.join(out, r + ".png"), cols)
    return "rows: original, " + ", ".join(b[0] for b in blends) + "; columns: " + ", ".join(":".join(p) for p in poses)


if "bl_closeup.py" in " ".join(sys.argv):
    C.main(run)
