"""Effects of the world items that need a real simulation: fire and smoke (Mantaflow), rendered with Cycles, 64 pictures each;
fx_tone.py puts them into one sheet of 8 x 8.   python -I tools/hdchar/blender_run.py tools/items/bl_fx.py <work dir> <name>... [--res 96] [--pic 256]

Colours are stored multiplied with the alpha (drawn with ONE / 1 - alpha): fire adds light, smoke covers.
"""
import math
import os
import random
import sys

import bpy
import numpy as np
from mathutils import Vector

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'hdchar'))
import bl_common as C

N = 64

# half: the picture shows +- half around the centre.  hot: strength of the flames.  col / dens: the smoke.
# src: emitters (frame on, frame off, place, radius, velocity, smoke, fuel)
FX = {}


def burst(rng, n, r0, r1, speed, up, on, off, smoke, fuel, flat=1.0):
    """Emitters around the middle that push outwards. up: lowest direction (sine of the angle over the ground)."""
    out = []
    for i in range(n):
        a = 2 * math.pi * (i + rng.random() * .5) / n
        e = rng.uniform(up, min(1, up + .75))
        d = Vector((math.cos(a) * math.sqrt(max(0, 1 - e * e)), math.sin(a) * math.sqrt(max(0, 1 - e * e)), e * flat))
        k = rng.uniform(.8, 1.25)
        out.append((on, off + rng.randint(0, 1), d * r0 * k, r1 * rng.uniform(.85, 1.2), d * speed * k, smoke, fuel))
    return out


def ring(rng, n, r0, r1, rad, f0, f1, vel, smoke, fuel, z=.1):
    """Emitters that run outwards over the ground from r0 to r1 in the pictures f0..f1."""
    out = []
    for i in range(n):
        a = 2 * math.pi * (i + rng.random() * .3) / n
        k = rng.uniform(.9, 1.1)
        path = []
        for j in range(9):
            t = j / 8; q = r0 + (r1 * k - r0) * (1 - (1 - t) ** 1.6); b = a
            path.append((f0 + (f1 - f0) * t, Vector((q * math.cos(b), q * math.sin(b), z))))
        d = Vector((math.cos(a), math.sin(a), .25))
        out.append((f0, f1, path, rad * rng.uniform(.8, 1.2), d * vel, smoke, fuel))
    return out


V = Vector
_r = random.Random(5)
FX['explosion'] = dict(half=4.0, size=(9, 9, 8), z=-1.7, frames=64, step=1, time=1.5, hot=4.5, dens=2.2, wisp=(.55, .36, .62, .25), col=(.16, .13, .11), pitch=38, buoy=.8, heat=1.2, vort=.2, diss=26, burn=.26,
                       src=[(1, 4, V((0, 0, .2)), .8, V((0, 0, 3)), 1.0, 1.8)] + burst(_r, 26, 1.1, .30, 8, .0, 1, 5, .6, 1.8) + burst(_r, 15, 1.0, .32, 9, .35, 1, 5, .6, 1.8) + burst(_r, 7, .7, .34, 9, .8, 1, 5, .6, 1.8))
_r = random.Random(3)
FX['fire'] = dict(half=6.6, size=(15, 15, 7), z=-.7, frames=64, step=1, time=1.3, hot=2.6, dens=.7, col=(.10, .07, .05), pitch=38, buoy=1.6, heat=3.2, vort=.35, diss=18, burn=.75,
                  src=[(1, 6, V((0, 0, .2)), .8, V((0, 0, 7)), .5, 1.6)] + ring(_r, 26, .7, 5.0, .30, 1, 40, 2.0, .4, 1.6) + ring(_r, 17, .5, 3.9, .26, 6, 40, 1.4, .3, 1.5))


def material(p):
    m = bpy.data.materials.new('vol'); m.use_nodes = True
    t = m.node_tree; t.nodes.clear()
    o = t.nodes.new('ShaderNodeOutputMaterial'); v = t.nodes.new('ShaderNodeVolumePrincipled')
    v.inputs['Color'].default_value = (*p['col'], 1); v.inputs['Density'].default_value = p['dens']; v.inputs['Anisotropy'].default_value = .15
    v.inputs['Density Attribute'].default_value = 'density'
    if p.get('wisp'):      # swirls: moving noise cuts the even cloud into strands
        sc_, w0, w1, lo = p['wisp']
        co = t.nodes.new('ShaderNodeTexCoord'); ns = t.nodes.new('ShaderNodeTexNoise'); ns.noise_dimensions = '4D'
        ns.inputs['Scale'].default_value, ns.inputs['Detail'].default_value, ns.inputs['Distortion'].default_value = sc_, 5, 1.6
        for f, k in ((1, 0), (p['frames'], p['frames'] / 60)):
            ns.inputs['W'].default_value = k; ns.inputs['W'].keyframe_insert('default_value', frame=f)
        mr = t.nodes.new('ShaderNodeMapRange'); mr.interpolation_type = 'SMOOTHSTEP'
        for k, q in zip(('From Min', 'From Max', 'To Min', 'To Max'), (w0, w1, lo * p['dens'], p['dens'] * 1.7)):
            mr.inputs[k].default_value = q
        t.links.new(co.outputs['Object'], ns.inputs['Vector']); t.links.new(ns.outputs[0], mr.inputs['Value']); t.links.new(mr.outputs[0], v.inputs['Density'])
    if p['hot']:
        a = t.nodes.new('ShaderNodeAttribute'); a.attribute_name = 'flame'
        r = t.nodes.new('ShaderNodeValToRGB'); e = r.color_ramp.elements
        e[0].position, e[0].color = 0, (0, 0, 0, 1)
        e[1].position, e[1].color = 1, (1, .82, .42, 1)
        for q, c in ((.12, (.25, .012, .0, 1)), (.35, (.9, .11, .005, 1)), (.65, (1, .38, .04, 1))):
            k = e.new(q); k.color = c
        x = t.nodes.new('ShaderNodeMath'); x.operation = 'MULTIPLY'; x.inputs[1].default_value = p['hot']
        t.links.new(a.outputs['Fac'], r.inputs[0]); t.links.new(a.outputs['Fac'], x.inputs[0])
        t.links.new(r.outputs[0], v.inputs['Emission Color']); t.links.new(x.outputs[0], v.inputs['Emission Strength'])
    t.links.new(v.outputs[0], o.inputs['Volume'])
    return m


def make(name, work, res, pic):
    p = FX[name]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    sc = bpy.context.scene
    sc.frame_start, sc.frame_end, sc.render.fps = 1, p['frames'], 30
    sx, sy, sz = p['size']
    bpy.ops.mesh.primitive_cube_add(size=1, location=(0, 0, sz / 2 - .3)); dom = bpy.context.object
    dom.scale = (sx, sy, sz); bpy.ops.object.transform_apply(location=False, rotation=False)
    fm = dom.modifiers.new('f', 'FLUID'); fm.fluid_type = 'DOMAIN'; d = fm.domain_settings
    d.domain_type = 'GAS'; d.resolution_max = res; d.use_adaptive_domain = False
    d.cache_type = 'ALL'; d.cache_directory = os.path.join(work, 'fx_' + name); d.cache_frame_start, d.cache_frame_end = 1, p['frames']
    d.alpha, d.beta, d.vorticity = p['buoy'], p['heat'], p['vort']
    d.use_dissolve_smoke, d.dissolve_speed, d.use_dissolve_smoke_log = True, p['diss'], True
    d.time_scale = p.get('time', 1.0)
    if p['burn']:
        d.burning_rate, d.flame_smoke, d.flame_vorticity, d.flame_max_temp = p['burn'], .9, .6, 2.2
    d.use_noise = True; d.noise_scale = 2; d.noise_strength = 1.2
    for s in ('left', 'right', 'front', 'back', 'top'):
        setattr(d, 'use_collision_border_' + s, False)
    d.use_collision_border_bottom = True
    dom.data.materials.append(material(p))
    for on, off, pos, r, vel, smoke, fuel in p['src']:
        bpy.ops.mesh.primitive_uv_sphere_add(radius=r, segments=16, ring_count=10, location=(0, 0, 0) if isinstance(pos, list) else pos + Vector((0, 0, r * .6)))
        ob = bpy.context.object; ob.hide_render = True
        m = ob.modifiers.new('f', 'FLUID'); m.fluid_type = 'FLOW'; f = m.flow_settings
        f.flow_type, f.flow_behavior = ('BOTH' if fuel else 'SMOKE'), 'INFLOW'
        f.density, f.temperature = smoke, 1.5 if fuel else .4
        if fuel:
            f.fuel_amount = fuel
        f.use_initial_velocity = True; f.velocity_coord = vel
        if isinstance(pos, list):
            for fr, q in pos:
                ob.location = q + Vector((0, 0, r * .6)); ob.keyframe_insert('location', frame=fr)
        for fr, on_ in ((0, False), (on, True), (off, False)):
            f.use_inflow = on_; f.keyframe_insert('use_inflow', frame=fr)
    bpy.context.view_layer.objects.active = dom
    for o in bpy.context.selected_objects:
        o.select_set(False)
    dom.select_set(True)
    bpy.ops.fluid.bake_all()
    # light and camera: from the front and above, as the game looks
    a = math.radians(p['pitch'])
    aim = Vector((0, 0, -p['z']))
    cam = bpy.data.objects.new('c', bpy.data.cameras.new('c')); sc.collection.objects.link(cam); sc.camera = cam
    cam.data.type, cam.data.ortho_scale = 'ORTHO', 2 * p['half']
    cam.location = aim + Vector((0, -math.cos(a), math.sin(a))) * 20; cam.rotation_euler = (math.pi / 2 - a, 0, 0)
    for loc, e, c in (((-7, -2, 7), 2.6, (1, .96, .9)), ((6, 4, 3), .8, (.8, .88, 1))):
        l = bpy.data.objects.new('l', bpy.data.lights.new('l', 'SUN')); l.data.energy, l.data.color = e, c
        l.rotation_euler = (-Vector(loc)).to_track_quat('-Z', 'Y').to_euler(); sc.collection.objects.link(l)
    w = bpy.data.worlds.new('w'); sc.world = w; w.use_nodes = True; w.node_tree.nodes['Background'].inputs[1].default_value = .22; w.node_tree.nodes['Background'].inputs[0].default_value = (1, 1, 1, 1)
    sc.render.engine = 'CYCLES'
    try:
        pr = bpy.context.preferences.addons['cycles'].preferences; pr.compute_device_type = 'OPTIX'; pr.get_devices()
        for q in pr.devices:
            q.use = q.type == 'OPTIX'
        sc.cycles.device = 'GPU'
    except Exception as e:
        print('no GPU', e)
    sc.cycles.samples, sc.cycles.use_denoising, sc.cycles.volume_bounces, sc.cycles.max_bounces = 48, True, 2, 4
    sc.render.film_transparent = True
    sc.render.resolution_x = sc.render.resolution_y = pic
    sc.render.image_settings.file_format = 'OPEN_EXR'; sc.render.image_settings.color_mode = 'RGBA'; sc.render.image_settings.color_depth = '16'
    raw = np.zeros((N, pic, pic, 4), np.float16)
    for i in range(N):
        sc.frame_set(1 + i * p['step'])
        f = os.path.join(work, 'fx_%s.exr' % name); sc.render.filepath = f; bpy.ops.render.render(write_still=True)
        im = bpy.data.images.load(f); im.colorspace_settings.name = 'Non-Color'; b = np.empty(pic * pic * 4, np.float32); im.pixels.foreach_get(b); bpy.data.images.remove(im)
        raw[i] = b.reshape(pic, pic, 4)[::-1]
    np.savez_compressed(os.path.join(work, 'fx_%s.npz' % name), raw=raw)      # fx_tone.py makes the sheet from it
    print(name, 'done')


def main(a):
    res, pic, names, i = 96, 256, [], 0
    work, a = a[0], a[1:]
    while i < len(a):
        if a[i] == '--res': res = int(a[i + 1]); i += 2
        elif a[i] == '--pic': pic = int(a[i + 1]); i += 2
        else: names.append(a[i]); i += 1
    for n in names:
        make(n, os.path.abspath(work), res, pic)


C.main(main)
