"""Shared Blender helpers of the HD character pipeline (Blender 5.x, headless). Import from a script started by
blender_run.py:

    import os, sys
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import bl_common as C
    C.main(run)          # run(args) -> text for the result file
"""
import math
import os
import sys
import time
import traceback

import bpy
from mathutils import Matrix, Vector

LOG = []


def log(*a):
    s = " ".join(str(x) for x in a)
    LOG.append(s)
    print(s)


def script_args():
    a = sys.argv[sys.argv.index("--") + 1:] if "--" in sys.argv else []
    done = None
    if "--done" in a:
        i = a.index("--done")
        done = a[i + 1]
        a = a[:i] + a[i + 2:]
    return a, done


def main(run):
    args, done = script_args()
    t0 = time.time()
    try:
        r = run(args)
        text = "OK %.1f s\n" % (time.time() - t0) + "\n".join(LOG) + ("\n" + r if r else "")
        code = 0
    except Exception:
        text = "FAIL\n" + "\n".join(LOG) + "\n" + traceback.format_exc()
        code = 1
    if done:
        with open(done + ".tmp", "w", encoding="utf-8") as f:
            f.write(text)
        os.replace(done + ".tmp", done)
    else:
        print(text)
    sys.stdout.flush()
    os._exit(code)


def opt(args, name, default=None):
    if name in args:
        return args[args.index(name) + 1]
    return default


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)
    s = bpy.context.scene
    s.unit_settings.system = 'NONE'
    return s


# ----------------------------------------------------------------------------------------------- materials

def image_from_rgba(name, w, h, rgba, colorspace='sRGB'):
    img = bpy.data.images.new(name, w, h, alpha=True)
    img.colorspace_settings.name = colorspace
    rows = [rgba[y * w * 4:(y + 1) * w * 4] for y in range(h)]
    flat = b"".join(reversed(rows))
    img.pixels.foreach_set([v / 255.0 for v in flat])
    img.pack()
    return img


def principled(name):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    nt = m.node_tree
    for n in list(nt.nodes):
        nt.nodes.remove(n)
    out = nt.nodes.new("ShaderNodeOutputMaterial")
    out.location = (400, 0)
    b = nt.nodes.new("ShaderNodeBsdfPrincipled")
    nt.links.new(b.outputs["BSDF"], out.inputs["Surface"])
    return m, b


def original_material(name, img, alpha=False):
    """The original look: nearest texel, no highlights."""
    m, b = principled(name)
    nt = m.node_tree
    t = nt.nodes.new("ShaderNodeTexImage")
    t.location = (-400, 0)
    t.image = img
    t.interpolation = 'Closest'
    nt.links.new(t.outputs["Color"], b.inputs["Base Color"])
    b.inputs["Roughness"].default_value = 0.9
    b.inputs["Specular IOR Level"].default_value = 0.1
    if alpha:
        nt.links.new(t.outputs["Alpha"], b.inputs["Alpha"])
        try:
            m.surface_render_method = 'DITHERED'
        except Exception:
            pass
    return m


# -------------------------------------------------------------------------------------------------- render

def look_at(obj, target):
    d = Vector(target) - obj.location
    obj.rotation_euler = d.to_track_quat('-Z', 'Y').to_euler()


def bounds(objs):
    lo = Vector((1e9, 1e9, 1e9))
    hi = -lo
    deps = bpy.context.evaluated_depsgraph_get()
    for o in objs:
        if o.type != 'MESH':
            continue
        e = o.evaluated_get(deps)
        me = e.to_mesh()
        for v in me.vertices:
            p = e.matrix_world @ v.co
            lo = Vector(map(min, lo, p))
            hi = Vector(map(max, hi, p))
        e.to_mesh_clear()
    return lo, hi


def studio(scene, engine='BLENDER_EEVEE', res=(1024, 1024), samples=32, bg=(0.18, 0.19, 0.21)):
    """The one lighting + render setup used for every comparison picture."""
    try:
        scene.render.engine = engine
    except TypeError:
        scene.render.engine = 'BLENDER_EEVEE_NEXT'
    scene.render.resolution_x, scene.render.resolution_y = res
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.render.image_settings.file_format = 'PNG'
    try:
        scene.eevee.taa_render_samples = samples
    except Exception:
        pass
    try:
        scene.view_settings.view_transform = 'Standard'
    except Exception:
        pass
    w = bpy.data.worlds.new("studio")
    w.use_nodes = True
    bgn = w.node_tree.nodes["Background"]
    bgn.inputs[0].default_value = (*bg, 1)
    bgn.inputs[1].default_value = 1.0
    scene.world = w
    col = bpy.data.collections.new("studio")
    scene.collection.children.link(col)

    def sun(name, rot, energy, color=(1, 1, 1)):
        d = bpy.data.lights.new(name, 'SUN')
        d.energy, d.color, d.angle = energy, color, math.radians(8)
        o = bpy.data.objects.new(name, d)
        o.rotation_euler = [math.radians(v) for v in rot]
        col.objects.link(o)
        return o
    sun("key", (50, 0, 35), 3.2, (1.0, 0.97, 0.92))
    sun("fill", (65, 0, -70), 1.1, (0.85, 0.9, 1.0))
    sun("rim", (-55, 0, 160), 2.0, (0.95, 0.95, 1.0))
    sun("back", (55, 0, 200), 2.2, (1.0, 0.98, 0.95))        # so back views are lit like front views
    sun("back_fill", (65, 0, 110), 0.8, (0.85, 0.9, 1.0))
    cd = bpy.data.cameras.new("cam")
    cam = bpy.data.objects.new("cam", cd)
    col.objects.link(cam)
    scene.camera = cam
    return cam


def aim(cam, lo, hi, azimuth, elevation=8.0, fill=0.86, lens=70.0, center=None, size=None):
    """Put the camera on a circle around the box lo..hi. azimuth 0 = looking at the front (-Y side)."""
    c = Vector(center) if center is not None else (lo + hi) / 2
    r = size if size is not None else (hi - lo).length / 2
    cam.data.lens = lens
    fov = 2 * math.atan(cam.data.sensor_width / 2 / lens)
    dist = r / math.sin(fov / 2 * fill)
    a, e = math.radians(azimuth), math.radians(elevation)
    cam.location = c + Vector((math.sin(a) * math.cos(e), -math.cos(a) * math.cos(e), math.sin(e))) * dist
    cam.data.clip_start, cam.data.clip_end = dist / 100, dist * 10
    look_at(cam, c)


def render(scene, path):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    scene.render.filepath = path
    bpy.ops.render.render(write_still=True)


def wire_overlay(objs, thickness=0.004):
    """Wireframe modifier copies for a wireframe picture; returns the new objects."""
    out = []
    m, b = principled("wire")
    b.inputs["Base Color"].default_value = (0.02, 0.02, 0.02, 1)
    for o in objs:
        if o.type != 'MESH':
            continue
        c = o.copy()
        c.data = o.data.copy()
        for col in o.users_collection:
            col.objects.link(c)
        c.data.materials.clear()
        c.data.materials.append(m)
        w = c.modifiers.new("wire", 'WIREFRAME')
        w.thickness = thickness
        w.use_even_offset = False
        out.append(c)
    return out
