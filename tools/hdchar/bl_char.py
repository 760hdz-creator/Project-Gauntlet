"""Build an original Gauntlet: Dark Legacy character in Blender: armature from the node table, one mesh per
rigid part (weight 1 to its bone), original animations as actions.

Axes. Game: x right-of-screen, y up, z forward (the character faces +z, its left side is -x): left-handed.
Blender: z up, the character faces -y, its left side is +x. Conversion (x, y, z) -> (-x, -z, y); it mirrors,
so triangle winding is flipped.
"""
import os
import sys

import bpy
from mathutils import Matrix, Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_gdl as B  # noqa: E402
import gdl_anim as A  # noqa: E402
import gdl_model as G  # noqa: E402

CONV = Matrix(((-1, 0, 0, 0), (0, 0, -1, 0), (0, 1, 0, 0), (0, 0, 0, 1)))
CONV_INV = CONV.inverted()
BONE_LEN = 0.15
ANIM_OF = {"FAL": "VAL", "MED": "SOR", "HYE": "JES", "TIG": "ARC", "MIN": "WAR", "JAC": "WIZ"}


def conv_point(p):
    return Vector((-p[0], -p[2], p[1]))


def conv_matrix(rows):
    """Game 4x4 (row vectors, translation in row 3) -> Blender 4x4 (column vectors)."""
    m = Matrix(rows).transposed()
    return CONV @ m @ CONV_INV


class Character:
    pass


def load(game, cls, variant):
    ch = Character()
    ch.cls, ch.variant = cls, variant
    ch.folder = os.path.join(game, "PLAYERS", cls, variant)
    ch.bank = G.load_bank(ch.folder)
    trees = A.load_file(G.find(ch.folder, "ANIM.PS2"))
    ch.tree = trees[0]
    ch.extra_trees = trees[1:]
    anim_dir = os.path.join(game, "PLAYERS", cls, "ANIM")
    ch.anim_tree = A.load_file(G.find(anim_dir, "ANIM.PS2"))[0] if os.path.isdir(anim_dir) else None
    # The game animates a player with the class bank's node table; the costume's table names the meshes.
    ch.nodes = ch.anim_tree.nodes if ch.anim_tree else ch.tree.nodes
    if ch.anim_tree is None and cls in ANIM_OF:
        # a secret character has no animations of its own: the base class's (tracks are matched by node name);
        # the node table stays the character's own
        ch.anim_tree = A.load_file(G.find(os.path.join(game, "PLAYERS", ANIM_OF[cls], "ANIM"), "ANIM.PS2"))[0]
    ch.prefix = ch.tree.name
    return ch


def rest_pose(ch):
    return [A.Local(tuple(n.bind_translation), (0.0, 0.0, 0.0), (1.0, 1.0, 1.0), "RYP", False) for n in ch.nodes]


def build_armature(ch, name):
    scene = bpy.context.scene
    arm = bpy.data.armatures.new(name)
    ob = bpy.data.objects.new(name, arm)
    scene.collection.objects.link(ob)
    bpy.context.view_layer.objects.active = ob
    bpy.ops.object.mode_set(mode='EDIT')
    world = A.world_matrices(rest_pose(ch), ch.nodes)
    ch.rest_world = [conv_matrix(m) for m in world]
    ch.rest_local = []
    ebs = []
    for n, m in zip(ch.nodes, ch.rest_world):
        eb = arm.edit_bones.new(n.name)
        head = m.translation
        eb.head = head
        eb.tail = head + Vector((0, BONE_LEN, 0))     # along +Y with roll 0: bone axes = world axes
        eb.roll = 0.0
        if n.parent >= 0:
            eb.parent = ebs[n.parent]
        ebs.append(eb)
    names = [eb.name for eb in ebs]
    bpy.ops.object.mode_set(mode='OBJECT')
    ch.bone_names = names
    for n, m in zip(ch.nodes, ch.rest_world):
        pm = ch.rest_world[n.parent] if n.parent >= 0 else Matrix.Identity(4)
        ch.rest_local.append(pm.inverted() @ m)
    ch.armature = ob
    arm.display_type = 'STICK'
    return ob


def node_object(ch, node_index):
    """The bank object a node draws (the costume table's name rule), or None."""
    # The costume's table can have extra leading nodes (Wizard BLU / RED / GRE: two GEOMETRY nodes, so every part was
    # two bones off = scattered parts). Match by name (n-th node of that name), not by index.
    if not hasattr(ch, "_costume"):
        seen, by = {}, {}
        for i, t in enumerate(ch.tree.nodes):
            seen[t.name] = seen.get(t.name, 0) + 1
            by[(t.name, seen[t.name])] = i
        seen, ch._costume = {}, []
        for c in ch.nodes:
            seen[c.name] = seen.get(c.name, 0) + 1
            ch._costume.append(by.get((c.name, seen[c.name])))
        same = sum(1 for i, j in enumerate(ch._costume) if j == i)
        if same < len(ch.nodes) * 0.5:                # names differ (the root is UNNAMED / L1ROOT): try a fixed shift
            for sh in range(0, 4):
                if len(ch.tree.nodes) - sh >= 2 and sum(
                        1 for i, c in enumerate(ch.nodes) if i + sh < len(ch.tree.nodes) and ch.tree.nodes[i + sh].name == c.name) > len(ch.nodes) * 0.8:
                    ch._costume = [i + sh if i + sh < len(ch.tree.nodes) else None for i in range(len(ch.nodes))]
                    break
        else:
            ch._costume = [j if j is not None else (i if i < len(ch.tree.nodes) else None) for i, j in enumerate(ch._costume)]
    j = ch._costume[node_index] if node_index < len(ch._costume) else None
    n = ch.tree.nodes[j] if j is not None else ch.nodes[node_index]
    name = n.object_name(ch.prefix)
    return ch.bank.by_name.get(name) if name else None


def flip(me):
    me.flip_normals()


def build_meshes(ch, mats=None, prefix="orig"):
    scene = bpy.context.scene
    ch.mats = mats or B.bank_materials(ch.bank, "%s_%s_%s" % (prefix, ch.cls, ch.variant))
    ch.parts = []
    for k, n in enumerate(ch.nodes):
        o = node_object(ch, k)
        if o is None or not any(p.strips for p in o.parts):
            continue
        me = B.object_mesh(ch.bank, o, ch.mats, name="%s_%s" % (prefix, o.name))
        ns = [Vector(l.normal) for l in me.loops] if len(me.loops) and hasattr(me.loops[0], "normal") else None   # MED / HYE have an empty part
        me.transform(CONV)
        me.flip_normals()
        me.transform(Matrix.Translation(ch.rest_world[k].translation))
        me.update()
        ob = bpy.data.objects.new(me.name, me)
        scene.collection.objects.link(ob)
        vg = ob.vertex_groups.new(name=ch.bone_names[k])
        vg.add(list(range(len(me.vertices))), 1.0, 'REPLACE')
        mod = ob.modifiers.new("Armature", 'ARMATURE')
        mod.object = ch.armature
        ob.parent = ch.armature
        ob["gdl_object"] = o.name
        ob["gdl_node"] = n.name
        ch.parts.append(ob)
    return ch.parts


def pose_matrices(ch, pose):
    """matrix_basis per bone for a list of gdl_anim.Local."""
    out = []
    for k, loc in enumerate(pose):
        lb = conv_matrix(A.local_matrix(loc))
        out.append(ch.rest_local[k].inverted() @ lb)
    return out


def apply_pose(ch, pose):
    for name, m in zip(ch.bone_names, pose_matrices(ch, pose)):
        ch.armature.pose.bones[name].matrix_basis = m
    bpy.context.view_layer.update()


def make_action(ch, seq, step=1.0):
    """Bake a sequence into an action (one key per game frame). Returns the action."""
    arm = ch.armature
    if arm.animation_data is None:
        arm.animation_data_create()
    act = bpy.data.actions.new("%s_%s" % (ch.cls, seq.name))
    act.use_fake_user = True
    arm.animation_data.action = act
    for pb in arm.pose.bones:
        pb.rotation_mode = 'QUATERNION'
    n = max(1, seq.num_frames)
    f = 0.0
    while f <= n - 1 + 1e-6:
        mats = pose_matrices(ch, A.sample(seq, ch.nodes, f))
        for name, m in zip(ch.bone_names, mats):
            pb = arm.pose.bones[name]
            loc, rot, scl = m.decompose()
            pb.location, pb.rotation_quaternion, pb.scale = loc, rot, scl
            pb.keyframe_insert("location", frame=f + 1)
            pb.keyframe_insert("rotation_quaternion", frame=f + 1)
            pb.keyframe_insert("scale", frame=f + 1)
        f += step
    act["gdl_frames"] = seq.num_frames
    act["gdl_rate"] = seq.rate
    act["gdl_loop"] = seq.loop
    return act


def build(game, cls, variant, prefix="orig"):
    ch = load(game, cls, variant)
    build_armature(ch, "%s_%s_%s_rig" % (prefix, cls, variant))
    build_meshes(ch, prefix=prefix)
    return ch
