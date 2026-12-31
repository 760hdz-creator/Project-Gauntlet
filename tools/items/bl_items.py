"""World items: builds the models, bakes one picture per model and writes the files the game reads (runtime/src/hditems.h).

    python -I tools/hdchar/blender_run.py tools/items/bl_items.py <paintings folder> <output folder> [--only name,name] [--sheet sheet.png]

Paintings (made with an image generator, no game files): materials.png = 2 x 2 tiles: oak planks, iron, engraved gold,
gold coins; emblems.png = 3 x 3 medallions on magenta; surfaces.png = 4 x 4 surfaces, rot.png = 2 x 2 of spoiled food (bl_more.py). Everything else is modelled and shaded here.
Models are built in game units and game axes turned for Blender: game (x, y up, z) = Blender (-x, z, -y), as in
tools/hdchar/bl_gtm.py. Every model is one mesh with one picture; light and shade in the corners and the shine of the
metal are baked in, the game adds its own light.
"""
import math
import os
import random
import struct
import sys

import bpy
import numpy as np
from mathutils import Matrix, Vector, noise

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'hdchar'))
import bl_common as C  # noqa: E402

SRC = OUT = ''
MODELS = {}


def model(name, res=512):
    def deco(f):
        MODELS[name] = (f, res)
        return f
    return deco


# ---------------------------------------------------------------- materials

def _tile(name, box, pic='materials.png'):
    """A tile of a painting as an image of its own (box: left, top, right, bottom, 0..1)."""
    if name in bpy.data.images:
        return bpy.data.images[name]
    src = bpy.data.images.load(os.path.join(SRC, pic), check_existing=True)
    w, h = src.size
    a = np.empty(w * h * 4, np.float32)
    src.pixels.foreach_get(a)
    a = a.reshape(h, w, 4)[::-1]
    a = a[int(box[1] * h) + 4:int(box[3] * h) - 4, int(box[0] * w) + 4:int(box[2] * w) - 4][::-1]
    im = bpy.data.images.new(name, a.shape[1], a.shape[0])
    im.pixels.foreach_set(np.ascontiguousarray(a).ravel())
    im.pack()
    return im


TILES = {'wood': (0, 0, .5, .5), 'iron': (.5, 0, 1, .5), 'relief': (0, .5, .5, 1), 'coins': (.5, .5, 1, 1)}


def mat(name, color=(1, 1, 1), metal=0.0, rough=0.5, tile=None, scale=1.0, bump=0.0, emit=None, emit_s=0.0, noise_s=0.0, uv=False, tint=0.0, gray=0.0):
    """tile: painting laid on by box projection (object space, `scale` repeats a unit) or by the mesh's own UVs."""
    if name in bpy.data.materials:
        return bpy.data.materials[name]
    m, b = C.principled(name)
    t = m.node_tree
    n, l = t.nodes, t.links
    b.inputs['Metallic'].default_value = metal
    b.inputs['Roughness'].default_value = rough
    b.inputs['Base Color'].default_value = (*color, 1)
    if tile:
        im = n.new('ShaderNodeTexImage')
        im.image = _tile('tile_' + tile, TILES[tile][:4], *TILES[tile][4:]) if tile in TILES else tile
        co = n.new('ShaderNodeTexCoord')
        mp = n.new('ShaderNodeMapping')
        mp.inputs['Scale'].default_value = (scale, scale, scale)
        l.new(co.outputs['UV' if uv else 'Object'], mp.inputs[0])
        l.new(mp.outputs[0], im.inputs[0])
        if not uv:
            im.projection = 'BOX'
            im.projection_blend = 0.15
        mix = n.new('ShaderNodeMix')
        mix.data_type = 'RGBA'
        mix.blend_type = 'MULTIPLY'
        mix.inputs[0].default_value = 1
        hs = n.new('ShaderNodeHueSaturation')
        hs.inputs['Saturation'].default_value = 1 - gray
        l.new(im.outputs[0], hs.inputs['Color'])
        l.new(hs.outputs[0], mix.inputs[6])
        mix.inputs[7].default_value = (*color, 1)
        l.new(mix.outputs[2], b.inputs['Base Color'])
        if bump:
            bp = n.new('ShaderNodeBump')
            bp.inputs['Strength'].default_value = bump
            bp.inputs['Distance'].default_value = 0.05
            l.new(im.outputs[0], bp.inputs['Height'])
            l.new(bp.outputs[0], b.inputs['Normal'])
    elif noise_s:
        ns = n.new('ShaderNodeTexNoise')
        ns.inputs['Scale'].default_value = noise_s
        ns.inputs['Detail'].default_value = 6
        r = n.new('ShaderNodeValToRGB')
        r.color_ramp.elements[0].position, r.color_ramp.elements[1].position = 0.3, 0.7
        r.color_ramp.elements[0].color = (*[c * (1 - tint) for c in color], 1)
        r.color_ramp.elements[1].color = (*[min(1, c * (1 + tint)) for c in color], 1)
        co = n.new('ShaderNodeTexCoord')
        l.new(co.outputs['Object'], ns.inputs['Vector'])
        l.new(ns.outputs[0], r.inputs[0])
        l.new(r.outputs[0], b.inputs['Base Color'])
    if emit:
        b.inputs['Emission Color'].default_value = (*emit, 1)
        b.inputs['Emission Strength'].default_value = emit_s
    return m


def gold():
    return mat('gold', (.95, .50, .10), 1, .22, noise_s=4, tint=.35)


def silver():
    return mat('silver', (.56, .62, .72), 1, .24, noise_s=4, tint=.35)


def trim(m):
    """The engraved gold of the paintings for the fittings of a chest; silver: the same, cooled down."""
    return mat('trim_' + m.name, (2.3, 2.0, 1.5) if m.name == 'gold' else (2.0, 2.2, 2.6), .35, .3, 'relief', 1.1, .8, gray=0 if m.name == 'gold' else 1)


def iron():
    return mat('iron', (2.1, 2.1, 2.25), .5, .42, 'iron', .45, .4)


def cork():
    return mat('cork', (.50, .30, .14), 0, .9, noise_s=18, tint=.55)


def wax(c):
    return mat('wax%s' % (c,), c, 0, .35)


# ---------------------------------------------------------------- shapes (Blender axes, z up)

def add(me, name, m, smooth=40):
    ob = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(ob)
    if m:
        me.materials.append(m)
    ob['smooth'] = smooth
    return ob


def lathe(name, prof, m, seg=28, smooth=40, squash=None, caps=True):
    """prof: (radius, height) from bottom to top. squash(angle) = a factor on the radius (square and faceted bodies)."""
    v, f = [], []
    for r, z in prof:
        for i in range(seg):
            a = 2 * math.pi * i / seg
            k = squash(a) if squash else 1
            v.append((r * k * math.cos(a), r * k * math.sin(a), z))
    for j in range(len(prof) - 1):
        for i in range(seg):
            a, b = j * seg + i, j * seg + (i + 1) % seg
            f.append((a, b, b + seg, a + seg))
    for j, flip in ((0, True), (len(prof) - 1, False)):
        if caps and prof[j][0] > 1e-4:
            c = list(range(j * seg, j * seg + seg))
            f.append(c[::-1] if flip else c)
    me = bpy.data.meshes.new(name)
    me.from_pydata(v, [], f)
    return add(me, name, m, smooth)


def box(name, lo, hi, m, bevel=.03, smooth=30):
    bpy.ops.mesh.primitive_cube_add(size=1)
    ob = bpy.context.object
    ob.name = name
    ob.data.materials.append(m)
    ob.scale = [hi[i] - lo[i] for i in range(3)]
    ob.location = [(hi[i] + lo[i]) / 2 for i in range(3)]
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    if bevel:
        b = ob.modifiers.new('b', 'BEVEL')
        b.width, b.segments = bevel, 2
    ob['smooth'] = smooth
    return ob


def torus(name, r, r2, m, loc=(0, 0, 0), rot=(0, 0, 0), seg=28, seg2=8, scale=(1, 1, 1)):
    bpy.ops.mesh.primitive_torus_add(major_radius=r, minor_radius=r2, major_segments=seg, minor_segments=seg2, location=loc, rotation=rot)
    ob = bpy.context.object
    ob.name, ob.scale = name, scale
    ob.data.materials.append(m)
    ob['smooth'] = 180
    return ob


def ball(name, r, m, loc=(0, 0, 0), scale=(1, 1, 1), seg=14):
    bpy.ops.mesh.primitive_uv_sphere_add(radius=r, segments=seg, ring_count=max(6, seg // 2), location=loc)
    ob = bpy.context.object
    ob.name, ob.scale = name, scale
    ob.data.materials.append(m)
    ob['smooth'] = 180
    return ob


def tube(name, pts, r, m, seg=8):
    cu = bpy.data.curves.new(name, 'CURVE')
    cu.dimensions = '3D'
    cu.bevel_depth, cu.bevel_resolution, cu.use_fill_caps = r, max(1, seg // 4), True
    s = cu.splines.new('POLY')
    s.points.add(len(pts) - 1)
    for p, q in zip(s.points, pts):
        p.co = (*q, 1)
    ob = bpy.data.objects.new(name, cu)
    bpy.context.scene.collection.objects.link(ob)
    cu.materials.append(m)
    ob['smooth'] = 180
    return ob


def plate(name, outline, thick, m, bevel=.02, holes=()):
    """A flat shape (x, z) of a thickness, standing upright."""
    cu = bpy.data.curves.new(name, 'CURVE')
    cu.dimensions, cu.fill_mode = '2D', 'BOTH'
    cu.extrude, cu.bevel_depth, cu.bevel_resolution = thick / 2 - bevel, bevel, 1
    for o in (outline, *holes):
        s = cu.splines.new('POLY')
        s.points.add(len(o) - 1)
        for p, q in zip(s.points, o):
            p.co = (q[0], q[1], 0, 1)
        s.use_cyclic_u = True
    ob = bpy.data.objects.new(name, cu)
    bpy.context.scene.collection.objects.link(ob)
    cu.materials.append(m)
    ob.rotation_euler = (math.pi / 2, 0, 0)
    ob['smooth'] = 35
    return ob


def move(ob, loc=(0, 0, 0), rot=(0, 0, 0)):
    ob.matrix_world = Matrix.Translation(loc) @ Matrix.Rotation(rot[2], 4, 'Z') @ Matrix.Rotation(rot[1], 4, 'Y') @ Matrix.Rotation(rot[0], 4, 'X') @ ob.matrix_basis
    return ob


# ---------------------------------------------------------------- potions: the bottom of the glass at z = 0, about 2.2 high

def liquid(name, dark, bright, s):
    """Glass with a glowing liquid: bright in the middle, dark at the rim, a surface line near the shoulder."""
    if name in bpy.data.materials:
        return bpy.data.materials[name]
    m, b = C.principled(name)
    n, l = m.node_tree.nodes, m.node_tree.links
    co = n.new('ShaderNodeTexCoord')
    ns = n.new('ShaderNodeTexNoise')
    ns.inputs['Scale'].default_value, ns.inputs['Detail'].default_value, ns.inputs['Distortion'].default_value = 2.6, 5, 1.6
    r = n.new('ShaderNodeValToRGB')
    e = r.color_ramp.elements
    e[0].position, e[1].position = .36, .68
    e[0].color, e[1].color = (*dark, 1), (*bright, 1)
    l.new(co.outputs['Object'], ns.inputs['Vector'])
    l.new(ns.outputs[0], r.inputs[0])
    l.new(r.outputs[0], b.inputs['Base Color'])
    l.new(r.outputs[0], b.inputs['Emission Color'])
    b.inputs['Emission Strength'].default_value = s
    b.inputs['Roughness'].default_value = .08
    b.inputs['Coat Weight'].default_value = 1
    return m


def stopper(z, r=.2):
    lathe('cork', [(r * .8, z - .12), (r * .95, z), (r, z + .22), (r * .86, z + .30)], cork(), 16)


def neck_ring(z, r, m):
    torus('ring', r, .055, m, (0, 0, z))


def claws(m, r0, r1, z1, n=4, turn=0.0):
    for i in range(n):
        a = 2 * math.pi * (i + .5) / n + turn
        c, s = math.cos(a), math.sin(a)
        tube('claw', [(c * r0 * .72, s * r0 * .72, .03), (c * r0, s * r0, .06), (c * r1 * 1.03, s * r1 * 1.03, z1 * .55), (c * r1 * .98, s * r1 * .98, z1)], .05, m)
        ball('knob', .075, m, (c * r0, s * r0, .06), seg=8)


@model('potion_fire')
def _():
    sq = lambda a: 1 / max(abs(math.cos(a)), abs(math.sin(a))) ** .72 * .93
    lathe('glass', [(.40, .07), (.50, .10), (.55, .30), (.66, .95), (.68, 1.20), (.60, 1.36), (.34, 1.50), (.22, 1.56), (.20, 1.74), (.27, 1.79), (.24, 1.84)], liquid('fire', (.16, .0, .0), (1, .20, .01), .5), 32, 50, sq)
    neck_ring(1.60, .23, gold()); stopper(1.84)
    torus('band', .60, .04, gold(), (0, 0, .62), (0, 0, math.pi / 4), 4)
    claws(gold(), .52, .62, .55, 4, 0)
    for i in range(4):
        a = i * math.pi / 2
        move(plate('flame', [(.02, .40), (.12, .16), (.10, .05), (.19, .10), (.22, -.10), (.11, -.27), (-.11, -.27), (-.22, -.08), (-.17, .14), (-.08, .03), (-.07, .20)], .10, gold(), .012), (.665 * math.sin(a), -.665 * math.cos(a), .92), (.12, 0, a))


@model('potion_lightning')
def _():
    p = [(.66 * math.sin(t), .70 - .62 * math.cos(t)) for t in np.linspace(.25, 2.75, 15)]
    lathe('glass', [(.12, .09)] + p + [(.19, 1.42), (.18, 1.66), (.26, 1.72), (.23, 1.78)], liquid('bolt', (.0, .01, .14), (.05, .38, 1), .5), 32, 60)
    neck_ring(1.44, .22, silver()); stopper(1.78)
    torus('eq', .665, .035, silver(), (0, 0, .70))
    for i in range(3):
        a = i * 2 * math.pi / 3 + .5
        torus('rib', .665, .028, silver(), (0, 0, .70), (math.pi / 2, 0, a), 28, 6)
        c, s = math.cos(a), math.sin(a)
        tube('foot', [(c * .26, s * .26, .14), (c * .46, s * .46, .02), (c * .60, s * .60, .06)], .05, silver())


@model('potion_light')
def _():
    hexa = lambda a: 1 / math.cos((a % (math.pi / 3)) - math.pi / 6) * .97
    lathe('glass', [(.44, .07), (.52, .12), (.56, .5), (.56, 1.15), (.42, 1.42), (.21, 1.55), (.19, 1.78), (.26, 1.84), (.23, 1.89)], liquid('sun', (.30, .10, .0), (1, .62, .06), .45), 36, 28, hexa)
    neck_ring(1.60, .22, gold()); stopper(1.89)
    for z, r in ((.14, .56), (1.14, .60)):
        torus('band', r, .05, gold(), (0, 0, z), (0, 0, 0), 6, 6)
    for i in range(6):
        a = i * math.pi / 3
        c, s = math.cos(a), math.sin(a)
        tube('edge', [(c * .585, s * .585, .14), (c * .60, s * .60, .6), (c * .60, s * .60, 1.14)], .032, gold(), 4)
        ball('stud', .07, gold(), (c * .61, s * .61, 1.14), seg=8)


@model('potion_acid')
def _():
    lathe('glass', [(.70, .07), (.86, .12), (.88, .22), (.80, .42), (.52, .82), (.31, 1.12), (.25, 1.30), (.24, 1.52), (.33, 1.58), (.30, 1.64)], liquid('acid', (.0, .06, .0), (.18, .85, .02), .45), 32, 50)
    neck_ring(1.32, .28, iron()); stopper(1.64, .25)
    torus('base', .84, .06, iron(), (0, 0, .10))
    for i in range(5):
        a = i * 2 * math.pi / 5
        c, s = math.cos(a), math.sin(a)
        tube('drip', [(c * .30, s * .30, 1.30), (c * .43, s * .43, 1.0), (c * .60, s * .60, .76), (c * .72, s * .72, .60 - .1 * (i % 2))], .045, iron())
        ball('drop', .085, iron(), (c * .735, s * .735, .56 - .1 * (i % 2)), (1, 1, 1.3), 8)


# ---------------------------------------------------------------- treasure on the floor

def coin_mesh(m, seg, r, face):
    """A thick coin with a painted face (cut from the tile of coins: 0 = skull, 1 = crown) on both sides."""
    key = 'coin_%s_%d_%d' % (m.name, seg, face)
    if key in bpy.data.meshes:
        return bpy.data.meshes[key]
    cx, cy, cr = ((.225, .206, .098), (.81, .31, .108))[face]
    t = .055
    ring = [(math.cos(2 * math.pi * i / seg), math.sin(2 * math.pi * i / seg)) for i in range(seg)]
    v = [(x * r, y * r, 0) for x, y in ring] + [(x * r, y * r, t) for x, y in ring] + [(x * r * .9, y * r * .9, t + .008) for x, y in ring]
    f = [(i, (i + 1) % seg, seg + (i + 1) % seg, seg + i) for i in range(seg)] + [(seg + i, seg + (i + 1) % seg, 2 * seg + (i + 1) % seg, 2 * seg + i) for i in range(seg)] + [tuple(range(2 * seg, 3 * seg))]
    me = bpy.data.meshes.new(key)
    me.from_pydata(v, [], f)
    lay = me.uv_layers.new(name='src')
    for lp in me.loops:
        x, y, _ = me.vertices[lp.vertex_index].co
        lay.data[lp.index].uv = (cx + x / r * cr, 1 - cy + y / r * cr)
    me.materials.append(mat('coinface_' + m.name, (2.9, 2.6, 1.7) if m.name == 'gold' else (2.7, 2.9, 3.3), .3, .3, 'coins', 1, .5, uv=True, gray=0 if m.name == 'gold' else 1))
    me.materials.append(m)
    me.polygons.foreach_set('material_index', [1] * seg + [0] * (seg + 1))
    return me


def coins(rng, m, n, h, rx, ry, flat=.35, r=.25):
    """Coins lying on a heap of height h(x, y)."""
    for i in range(n):
        me = coin_mesh(m, 9, r, i % 2)
        while True:
            x, y = rng.uniform(-1, 1), rng.uniform(-1, 1)
            if x * x + y * y < 1:
                break
        x, y = x * rx, y * ry
        z = h(x, y)
        e = .08
        nx, ny = (h(x - e, y) - h(x + e, y)) / (2 * e), (h(x, y - e) - h(x, y + e)) / (2 * e)
        nr = Vector((nx * .8 + rng.uniform(-flat, flat), ny * .8 + rng.uniform(-flat, flat), 1)).normalized()
        ob = bpy.data.objects.new('coin', me)
        bpy.context.scene.collection.objects.link(ob)
        ob['smooth'] = 30
        ob.matrix_world = Matrix.Translation((x, y, z + .01)) @ nr.to_track_quat('Z', 'Y').to_matrix().to_4x4() @ Matrix.Rotation(rng.uniform(0, 6), 4, 'Z')


def heap(name, h, rx, ry, m, seg=36, rings=9):
    v, f = [(0, 0, h(0, 0))], []
    for j in range(1, rings + 1):
        for i in range(seg):
            a = 2 * math.pi * i / seg
            k = j / rings * (1 + .07 * noise.noise((math.cos(a) * 2, math.sin(a) * 2, 5)))
            x, y = rx * k * math.cos(a), ry * k * math.sin(a)
            v.append((x, y, h(x, y) if j < rings else -.03))
    for i in range(seg):
        f.append((0, 1 + i, 1 + (i + 1) % seg))
        for j in range(rings - 1):
            a, b = 1 + j * seg + i, 1 + j * seg + (i + 1) % seg
            f.append((a, a + seg, b + seg, b))
    me = bpy.data.meshes.new(name)
    me.from_pydata(v, [], f)
    return add(me, name, m, 60)


def hill(rx, ry, top, seed):
    def h(x, y):
        d = math.sqrt((x / rx) ** 2 + (y / ry) ** 2)
        k = max(0.0, 1 - d)
        return top * (k * k * (3 - 2 * k)) * (.9 + .25 * noise.noise((x * 1.6, y * 1.6, seed))) + .03 * noise.noise((x * 6, y * 6, seed))
    return h


GEMS = {'red': ((.75, .01, .03), (1, .02, .03)), 'blue': ((.02, .10, .8), (.02, .15, 1)), 'green': ((.02, .55, .10), (.02, .9, .15)), 'violet': ((.36, .03, .7), (.5, .05, 1))}


def gem(rng, c, loc, r=.17, rot=None):
    a, e = GEMS[c]
    ob = lathe('gem', [(.0001, -r * .95), (r, 0), (r * .92, r * .18), (r * .55, r * .5), (.0001, r * .5)], mat('gem_' + c, a, .1, .08, emit=e, emit_s=.10), 8, 5)
    return move(ob, loc, rot or (rng.uniform(-1, 1), rng.uniform(-1, 1), rng.uniform(0, 6)))


def sack(loc, s, turn, full):
    m = mat('burlap', (.42, .25, .12), 0, .95, noise_s=30, tint=.5)
    fold = lambda a: 1 + .05 * math.sin(a * 7 + turn)
    pr = [(.30, .0), (.46, .06), (.52, .28), (.48, .55), (.30, .82), (.15, .94)] + ([(.13, 1.0), (.24, 1.16), (.27, 1.22)] if not full else [(.13, 1.0), (.20, 1.13), (.18, 1.20)])
    ob = lathe('sack', [(r * s, z * s) for r, z in pr], m, 20, 70, fold)
    move(ob, loc, (0, .06, turn))
    t = torus('rope', .155 * s, .035 * s, mat('rope', (.75, .55, .25), 0, .8, noise_s=40, tint=.4), (0, 0, .97 * s), seg=14, seg2=6)
    bpy.context.view_layer.update()
    move(t, loc, (0, .06, turn))


def goblet(loc, rot, m):
    ob = lathe('goblet', [(.20, 0), (.19, .04), (.05, .09), (.045, .24), (.08, .28), (.20, .38), (.24, .56), (.25, .64), (.22, .64), (.18, .42), (.0001, .34)], m, 18, 50)
    return move(ob, loc, rot)


def crown(loc, rot, m, rng):
    n = 40
    v, f = [], []
    for i in range(n):
        a = 2 * math.pi * i / n
        t = .22 + .20 * abs(math.cos(a * 4)) ** 3
        for r, z in ((.34, 0), (.36, t), (.32, t), (.30, 0)):
            v.append((r * math.cos(a), r * math.sin(a), z))
    for i in range(n):
        j = (i + 1) % n
        for k in range(4):
            f.append((i * 4 + k, j * 4 + k, j * 4 + (k + 1) % 4, i * 4 + (k + 1) % 4))
    me = bpy.data.meshes.new('crown')
    me.from_pydata(v, [], f)
    obs = [add(me, 'crown', m, 35), torus('crim', .345, .035, m, seg=24, seg2=6)]
    for i in range(8):
        a = i * math.pi / 4
        obs.append(ball('cg', .045, mat('gem_red', *GEMS['red'][:1], .1, .08, emit=GEMS['red'][1], emit_s=.10), (.36 * math.cos(a), .36 * math.sin(a), .12), seg=8))
    bpy.context.view_layer.update()
    for o in obs:
        move(o, loc, rot)


def gold_heap(rng, rx, ry, top, n, m=None, seed=1, tex='coins'):
    h = hill(rx, ry, top, seed)
    c = (2.6, 2.3, 1.6) if m is None else (2.2, 2.4, 2.8)
    heap('heap', h, rx * .9, ry * .9, mat('heap' + ('g' if m is None else 's'), c, .2, .4, tex, .55, .8, gray=0 if m is None else 1))
    coins(rng, m or gold(), n, h, rx * .97, ry * .97)
    return h


@model('gold')
def _():
    r = random.Random(4)
    h = gold_heap(r, 1.8, 1.42, .75, 80)
    sack((-.45, .25, h(-.45, .25) - .18), .85, .4, True)
    sack((.42, .38, h(.42, .38) - .22), .70, 2.0, False)
    goblet((.75, -.35, h(.75, -.35) + .08), (1.2, .3, .6), gold())
    for c, x, y in (('red', .1, -.55), ('blue', -.75, -.45)):
        gem(r, c, (x, y, h(x, y) + .08))


@model('silver')
def _():
    r = random.Random(7)
    gold_heap(r, 1.45, 1.28, .55, 72, silver(), 3)


@model('gold_gems')
def _():
    r = random.Random(9)
    h = gold_heap(r, 2.0, 2.0, 1.0, 95, seed=6)
    crown((-.15, .1, h(-.15, .1) + .02), (.18, -.12, 0), gold(), r)
    goblet((.75, .2, h(.75, .2)), (-.35, .3, 0), gold())
    for i in range(12):
        a = r.uniform(0, 6.28)
        d = r.uniform(.5, 1.5)
        gem(r, list(GEMS)[i % 4], (d * math.cos(a), d * math.sin(a), h(d * math.cos(a), d * math.sin(a)) + .07))


@model('gold_silver')
def _():
    r = random.Random(12)
    h = gold_heap(r, 1.6, 1.7, .62, 46, seed=8)
    coins(r, silver(), 36, h, 1.5, 1.6)
    sack((.1, .15, h(.1, .15) - .16), .85, 1.0, True)


@model('gems')
def _():
    r = random.Random(15)
    h = gold_heap(r, 2.4, 2.0, .85, 46, seed=11)
    for i in range(46):
        a, d = r.uniform(0, 6.28), math.sqrt(r.uniform(0, 1))
        x, y = 1.75 * d * math.cos(a), 1.45 * d * math.sin(a)
        gem(r, list(GEMS)[i % 4], (x, y, h(x, y) + .08), r.uniform(.13, .24))
    sack((-.5, .45, h(-.5, .45) - .15), 1.15, .4, True)
    sack((.75, .5, h(.75, .5) - .15), .95, 2.2, False)


# ---------------------------------------------------------------- barrels

def staves(z0, z1, r0, r1, m, n=14, band=0, inside=False):
    """Barrel body: n boards with a rounded edge each; the painting runs along them."""
    v, f, uv = [], [], []
    zs = np.linspace(0, 1, 9)
    prof = [(-.5, -.055), (-.44, 0), (0, .012), (.44, 0), (.5, -.055)]
    rng = random.Random(3)
    for i in range(n):
        base, u0, off = len(v), rng.uniform(0, .8), rng.uniform(-.015, .015)
        for t in zs:
            r = r0 + (r1 - r0) * math.sin(math.pi * t) ** .9
            z = z0 + (z1 - z0) * t
            for s, d in prof:
                a = 2 * math.pi * (i + s) / n
                rr = (r + d + off) / math.cos(math.pi / n * (2 * abs(s) if abs(s) < .5 else 1) * 0)
                v.append((rr * math.cos(a), rr * math.sin(a), z))
        for j in range(len(zs) - 1):
            for k in range(4):
                a = base + j * 5 + k
                f.append((a, a + 1, a + 6, a + 5))
                uv.append([(u0 + (q % 5) * .035, .08 + (q // 5) / 8 * .84) for q in (a - base, a + 1 - base, a + 6 - base, a + 5 - base)])
    me = bpy.data.meshes.new('staves')
    me.from_pydata(v, [], f)
    lay = me.uv_layers.new(name='src')
    for p, q in zip(me.polygons, uv):
        for li, c in zip(p.loop_indices, q):
            lay.data[li].uv = c
    return add(me, 'staves', m, 35)


def barrel_r(t, r0=1.0, r1=1.22):
    return r0 + (r1 - r0) * math.sin(math.pi * t) ** .9


def hoop(z, r, m, w=.11, H=2.73):
    dr = (barrel_r(min(1, (z + w) / H)) - barrel_r(max(0, (z - w) / H))) / 2
    lathe('hoop', [(r - dr - .02, z - w), (r - dr + .035, z - w + .02), (r + dr + .035, z + w - .02), (r + dr - .02, z + w)], m, 32, 30)
    for i in range(8):
        a = i * math.pi / 4 + z
        ball('rivet', .045, m, ((r + .035) * math.cos(a), (r + .035) * math.sin(a), z), seg=6)


def barrel(wood, metal, H=2.73):
    staves(.02, H - .02, 1.0, 1.21, wood)
    for t in (.09, .30, .70, .91):
        hoop(t * H, barrel_r(t), metal)
    barrel_top(wood, H)
    lathe('floor', [(.0001, .06), (.97, .06)], wood_flat(wood), 24, 30, caps=False)


def barrel_top(wood, H=2.73):
    """One lid and a ring that stands clear of the boards. Nothing here is near another surface: the game's depth is coarse
    where the camera is, and a closed ring .01 over the ends of the boards made the tops of the barrels flicker."""
    lathe('lid', [(.95, H - .075), (.0001, H - .075)], wood_flat(wood), 24, 30, caps=False)
    lathe('rim', [(1.075, H - .14), (1.065, H + .02), (1.05, H + .035), (.915, H + .035), (.90, H + .02), (.90, H - .12)], wood, 28, 30, caps=False)


def wood_m(name, c):
    return mat(name, c, 0, .6, 'wood', 1, .6, uv=True)


def wood_flat(m):
    c = {'w_brown': (4.1, 3.6, .9), 'w_red': (4.7, .36, .18), 'w_green': (1.0, 4.1, .36)}[m.name]
    return mat(m.name + '_flat', c, 0, .6, 'wood', .42, .6)


@model('barrel')
def _():
    barrel(wood_m('w_brown', (4.6, 4.0, .95)), iron())
    torus('bung', .10, .04, iron(), (.35, .1, 2.665))


def skull(loc, s, rot, m, dark):
    obs = [ball('sk', .30 * s, m, (0, 0, .08 * s), (1, .75, 1), 14), ball('jaw', .19 * s, m, (0, -.05 * s, -.20 * s), (1, .75, .8), 10)]
    for x in (-.11, .11):
        obs.append(ball('eye', .085 * s, dark, (x * s, -.205 * s, .04 * s), (1, .5, 1.1), 8))
    obs.append(ball('nose', .04 * s, dark, (0, -.225 * s, -.09 * s), (1, .5, 1.4), 6))
    for x in (-.07, 0, .07):
        obs.append(box('tooth', (x * s - .006, -.205 * s, -.30 * s), (x * s + .006, -.17 * s, -.20 * s), dark, 0))
    bpy.context.view_layer.update()
    for o in obs:
        move(o, loc, rot)


@model('barrel_explosive')
def _():
    barrel(wood_m('w_red', (5.2, .40, .20)), iron())
    dark = mat('soot', (.02, .015, .015), 0, .6)
    fire = mat('ember', (1, .22, .01), 0, .4, emit=(1, .12, .0), emit_s=.9)
    for a in (0, math.pi):      # the fire medallion as its warning
        old = set(bpy.context.scene.objects)
        medallion(0, .52, 0)
        bpy.context.view_layer.update()
        for o in set(bpy.context.scene.objects) - old:
            move(o, (1.24 * math.sin(a), -1.24 * math.cos(a), 1.36), (0, 0, a))
    tube('fuse', [(0, 0, 2.5), (.05, .02, 2.68), (.18, .02, 2.74), (.34, -.08, 2.72)], .055, mat('rope', (.75, .55, .25), 0, .8, noise_s=40, tint=.4))
    ball('spark', .11, fire, (.37, -.09, 2.72), seg=8)
    ball('plug', .16, dark, (0, 0, 2.65), (1, 1, .4))


@model('barrel_poison')
def _():
    barrel(wood_m('w_green', (1.1, 4.6, .4)), iron())
    slime = mat('slime', (.14, .75, .03), 0, .12, emit=(.10, .7, .01), emit_s=.35)
    bone, dark = mat('bone', (.85, .78, .58), 0, .6, noise_s=9, tint=.2), mat('soot', (.02, .015, .015), 0, .6)
    for a in (0, math.pi):
        skull((1.19 * math.sin(a), -1.19 * math.cos(a), 1.42), 1.15, (0, 0, a), bone, dark)
    rng = random.Random(5)
    lathe('pool', [(.905, 2.69), (.80, 2.71), (.0001, 2.715)], slime, 24, 60, caps=False)
    for i in range(9):
        a = i * 2 * math.pi / 9 + rng.uniform(-.2, .2)
        d = rng.uniform(.25, .8)
        c, s = math.cos(a), math.sin(a)
        tube('drip', [(c * .84, s * .84, 2.71), (c * .98, s * .98, 2.81), (c * 1.10, s * 1.10, 2.72), (c * 1.13, s * 1.13, 2.66 - d)], .06, slime)
        ball('drop', .085, slime, (c * 1.135, s * 1.135, 2.64 - d), (1, 1, 1.4), 8)


# ---------------------------------------------------------------- chests. Game: bottom y -1.43..0, z 0..2.25 with the
# hinge at the origin; so in Blender z -1.43..0, y -2.25..0, the front at y = -2.25.

CX, CY, CB = 1.50, -2.25, -1.43


def chest_wood():
    return mat('c_wood', (3.0, 2.5, .8), 0, .55, 'wood', .36, .7)


def studs(pts, m, r=.045):
    for p in pts:
        ball('stud', r, m, p, seg=6)


def chest_bottom(trim_, fill=None):
    w, t = chest_wood(), .11
    box('front', (-CX, CY, CB), (CX, CY + t, -.02), w); box('back', (-CX, -t, CB), (CX, 0, -.02), w)
    box('l', (-CX, CY + .02, CB), (-CX + t, -.02, -.02), w); box('r', (CX - t, CY + .02, CB), (CX, -.02, -.02), w)
    box('floor', (-CX + .05, CY + .05, CB), (CX - .05, -.05, CB + .1), w)
    e = .035
    for x in (-CX, CX - .17):
        for y in (CY - e, -.17 + e):
            box('post', (x - (e if x < 0 else 0), y, CB - .01), (x + .17 + (0 if x < 0 else e), y + .17, .0), trim_, .02)
    for z in (CB, -.17):
        box('rf', (-CX, CY - e, z), (CX, CY + .02, z + .16), trim_, .02); box('rb', (-CX, -.02, z), (CX, e, z + .16), trim_, .02)
        for s in (-1, 1):
            box('rs', (s * CX - e, CY, z), (s * CX + e, 0, z + .16), trim_, .02)
    for x in (-.72, .72):
        box('strap', (x - .11, CY - e * .8, CB), (x + .11, CY + .02, -.03), trim_, .02)
    studs([(x, CY - e - .005, z) for x in (-1.41, -1.05, -.72, -.36, .36, .72, 1.05, 1.41) for z in (CB + .08, -.09)] + [(x, CY - e - .005, z) for x in (-1.41, -.72, .72, 1.41) for z in (-1.05, -.55)], trim_)
    studs([(s * (CX + e), y, z) for s in (-1, 1) for y in (-2.1, -1.6, -1.12, -.6, -.12) for z in (CB + .08, -.09)], trim_)
    move(plate('lock', [(-.30, .02), (.30, .02), (.30, -.28), (.17, -.50), (0, -.62), (-.17, -.50), (-.30, -.28)], .10, trim(trim_), .025), (0, CY - .06, 0))
    dark = mat('soot', (.02, .015, .015), 0, .6)
    ball('key1', .065, dark, (0, CY - .115, -.24), (1, .3, 1), 10)
    box('key2', (-.028, CY - .125, -.42), (.028, CY - .10, -.24), dark, 0)
    for s in (-1, 1):
        torus('grip', .22, .04, iron(), (s * (CX + .09), CY / 2, -.75), (0, math.pi / 2, 0), 18, 6)
        for y in (-.24, .24):
            ball('gripk', .07, trim_, (s * (CX + .05), CY / 2 + y, -.68), seg=8)
    if fill:
        chest_fill(fill)


def chest_fill(fill):
    before = set(bpy.context.scene.objects)
    r = random.Random(21)
    h = lambda x, y: -.40 + .46 * max(0, 1 - (x / 1.5) ** 2 * .8 - ((y - CY / 2) / 1.15) ** 2 * .8) + .06 * noise.noise((x * 2, y * 2, 2))
    g = [(x, y) for y in np.linspace(CY + .1, -.1, 13) for x in np.linspace(-CX + .1, CX - .1, 17)]
    me = bpy.data.meshes.new('fill')
    me.from_pydata([(x, y, h(x, y)) for x, y in g], [], [(j * 17 + i, j * 17 + i + 1, j * 17 + i + 18, j * 17 + i + 17) for j in range(12) for i in range(16)])
    bed = {'silver': ('heaps', (2.2, 2.4, 2.8), 1), 'junk': ('heapj', (.75, .62, .45), .6)}.get(fill, ('heapg', (2.6, 2.3, 1.6), 0))
    add(me, 'fill', mat(bed[0], bed[1], .2, .4, 'coins', .55, .8, gray=bed[2]), 60)
    kinds = {'gold': ((gold(), 46),), 'silver': ((silver(), 46),), 'mix': ((gold(), 24), (silver(), 24)), 'goldgems': ((gold(), 40),), 'gems': ((gold(), 14),), 'junk': ((iron(), 8),)}[fill]
    for m, n in kinds:
        coins(r, m, n, lambda x, y: h(x, y + CY / 2), 1.3, .92)
    for o in set(bpy.context.scene.objects) - before:
        if o.name.startswith('coin'):
            o.matrix_world = Matrix.Translation((0, CY / 2, 0)) @ o.matrix_world
    if fill == 'junk':
        bone, dark = mat('bone', (.85, .78, .58), 0, .6, noise_s=9, tint=.2), mat('soot', (.02, .015, .015), 0, .6)
        skull((.55, -1.3, h(.55, -1.3) - .08), .8, (.3, .2, .4), bone, dark)
        torus('hoop', .36, .05, iron(), (-.55, -1.2, h(-.55, -1.2) + .10), (.5, .3, 0), 16, 6)
        tube('bone', [(-.9, -.6, -.06), (-.2, -.75, .16)], .06, bone)
        for e in ((-.9, -.6, -.06), (-.2, -.75, .16)):
            ball('knuckle', .10, bone, e, seg=8)
    else:
        if fill != 'gems':
            goblet((-.85, -1.35, h(-.85, -1.35) + .03), (.2, 1.35, .5), silver() if fill == 'silver' else gold())
        n = {'goldgems': 16, 'gems': 58}.get(fill, 0)
        for i in range(n):
            x, y = r.uniform(-1.2, 1.2), r.uniform(-1.95, -.3)
            gem(r, list(GEMS)[i % 4], (x, y, h(x, y) + .06), r.uniform(.14, .20))


def chest_lid(trim_):
    """A low vault: z 0..0.55 over the bottom."""
    w = chest_wood()
    H = .55
    def arc(rx, h, n=11, y0=CY / 2):
        return [(y0 - rx * math.cos(math.pi * i / (n - 1)), h * math.sin(math.pi * i / (n - 1)) ** .75) for i in range(n)]
    def vault(name, x0, x1, grow, m, thick=.1):
        o, i_ = arc(-CY / 2 + grow, H - .04 + grow), arc(-CY / 2 + grow - thick, H - .04 + grow - thick)
        n = len(o)
        v = [(x, y, z) for x in (x0, x1) for y, z in o + i_]
        f = []
        for k in range(n - 1):
            f += [(k, k + 1, 2 * n + k + 1, 2 * n + k), (n + k + 1, n + k, 3 * n + k, 3 * n + k + 1), (k + 1, k, n + k, n + k + 1), (2 * n + k, 2 * n + k + 1, 3 * n + k + 1, 3 * n + k)]
        f += [(0, 2 * n, 3 * n, n), (n - 1, 2 * n - 1, 4 * n - 1, 3 * n - 1)]
        me = bpy.data.meshes.new(name)
        me.from_pydata(v, [], f)
        ob = add(me, name, m, 35)
        bpy.context.view_layer.objects.active = ob
        import bmesh
        bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bm.to_mesh(me); bm.free()
        return ob
    vault('vault', -CX, CX, 0, w)
    for x0, x1 in ((-CX - .035, -CX + .16), (CX - .16, CX + .035), (-.83, -.61), (.61, .83)):
        vault('strap', x0, x1, .035, trim_, .06)
    a = arc(-CY / 2 - .03, H - .08)
    n = len(a)
    import bmesh
    for s in (-1, 1):      # the ends: thin closed boards
        me = bpy.data.meshes.new('end')
        me.from_pydata([(s * (CX - d), y, z) for d in (.03, .09) for y, z in a], [], [list(range(n)), list(range(n, 2 * n))[::-1]] + [(k, (k + 1) % n, n + (k + 1) % n, n + k) for k in range(n)])
        bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bm.to_mesh(me); bm.free()
        add(me, 'end', w, 30)
    e = .04
    box('rf', (-CX, CY - e, -.01), (CX, CY + .04, .13), trim_, .02); box('rb', (-CX, -.04, -.01), (CX, e, .13), trim_, .02)
    for s in (-1, 1):
        box('rs', (s * CX - e, CY, -.01), (s * CX + e, 0, .13), trim_, .02)
    studs([(x, CY - e - .005, .06) for x in (-1.41, -1.05, -.72, -.36, .36, .72, 1.05, 1.41)], trim_)
    for x in (-CX + .06, -.72, .72, CX - .06):
        studs([(x, y, z) for y, z in arc(-CY / 2 + .045, H + .005)[1:-1:2]], trim_, .04)
    move(plate('hasp', [(-.24, .06), (-.30, .22), (-.16, .36), (0, .42), (.16, .36), (.30, .22), (.24, .06), (.13, -.12), (-.13, -.12)], .09, trim_, .025), (0, CY - .07, .03))
    skull((0, CY - .11, .20), .42, (0, 0, 0), trim_, mat('soot', (.02, .015, .015), 0, .6))


for _n, _t, _fills in (('gold', gold, ('junk', 'silver', 'mix', 'gold', 'goldgems', 'gems')), ('silver', silver, ('gold',))):
    model('chest_%s' % _n, 1024)(lambda t=_t: chest_bottom(t()))
    model('chest_%s_lid' % _n)(lambda t=_t: chest_lid(t()))
    for _f in _fills:
        model('chest_%s_%s' % (_n, _f), 1024)(lambda t=_t, f=_f: chest_bottom(t(), f))


def gold_barrel(H, seed):
    """A barrel (or a low tub) that runs over with gold, coins around its foot."""
    rng = random.Random(seed)
    w = wood_m('w_brown', (4.6, 4.0, .95))
    staves(.02, H, .86, 1.04, w, 12)
    R = lambda t: barrel_r(t, .86, 1.05)
    for t in ((.12, .88) if H < 1.5 else (.10, .34, .66, .90)):
        dr = .0
        lathe('hoop', [(R(t) - .02, t * H - .10), (R(t) + .04, t * H - .08), (R(t) + .04 + dr, t * H + .08), (R(t) - .02, t * H + .10)], iron(), 28, 30)
        for i in range(8):
            a = i * math.pi / 4 + t
            ball('rivet', .045, iron(), ((R(t) + .035) * math.cos(a), (R(t) + .035) * math.sin(a), t * H), seg=6)
    n0 = set(bpy.context.scene.objects)
    h = gold_heap(rng, .86, .86, .62, 34, seed=seed)
    for i in range(7):
        a, d = rng.uniform(0, 6.28), rng.uniform(.1, .6)
        gem(rng, list(GEMS)[i % 4], (d * math.cos(a), d * math.sin(a), h(d * math.cos(a), d * math.sin(a)) + .07))
    bpy.context.view_layer.update()
    for o in set(bpy.context.scene.objects) - n0:
        move(o, (0, 0, H - .14))
    f = hill(1.65, 1.65, .30, seed + 1)
    heap('foot', f, 1.55, 1.55, mat('heapg', (2.6, 2.3, 1.6), .2, .4, 'coins', .55, .8))
    m = len(bpy.context.scene.objects)
    coins(rng, gold(), 70, f, 1.58, 1.58)
    for o in list(bpy.context.scene.objects):
        if o.name.startswith('coin') and o.matrix_world.translation.z < .5 and o.matrix_world.translation.xy.length < .95:
            bpy.data.objects.remove(o)


model('gold_tub')(lambda: gold_barrel(1.05, 31))
model('gold_barrel')(lambda: gold_barrel(2.2, 37))


# ---------------------------------------------------------------- keys. The game's: bow at the top left, bit at the bottom right.

def key(m, garnet=True, L=2.4):
    """Along z: the bit at the bottom, the bow at the top, the middle at 0."""
    top, bot = L / 2, -L / 2
    n = 40
    lobe = lambda r, w: [((r + w * abs(math.cos(1.5 * a))) * math.sin(a), top - .42 + (r + w * abs(math.cos(1.5 * a))) * math.cos(a)) for a in np.linspace(0, 2 * math.pi, n, False)]
    plate('bow', lobe(.33, .15), .16, m, .035, holes=[[(x * 1.0, z) for x, z in lobe(.21, .10)][::-1]])
    if garnet:
        ob = lathe('jewel', [(.0001, -.1), (.13, 0), (.09, .08), (.0001, .1)], mat('gem_red', (.75, .01, .03), .1, .08, emit=(1, .02, .03), emit_s=.10), 8, 5)
        move(ob, (0, 0, top - .42), (math.pi / 2, 0, 0))
        for a in (0, 2.0944, 4.18879):
            tube('spoke', [(.12 * math.sin(a), 0, top - .42 + .12 * math.cos(a)), (.24 * math.sin(a), 0, top - .42 + .24 * math.cos(a))], .035, m)
    lathe('shaft', [(.075, bot + .02), (.095, bot + .06), (.075, bot + .12), (.075, top - 1.12), (.14, top - 1.08), (.10, top - 1.02), (.16, top - .96), (.10, top - .88), (.09, top - .72)], m, 12, 50)
    plate('bit', [(.05, bot + .75), (.50, bot + .80), (.50, bot + .60), (.36, bot + .58), (.36, bot + .48), (.55, bot + .47), (.55, bot + .30), (.34, bot + .29), (.34, bot + .20), (.48, bot + .18), (.48, bot + .06), (.05, bot + .10)], .12, m, .02)


@model('key')
def _():
    key(gold())
    bpy.context.view_layer.update()
    for o in list(bpy.context.scene.objects):
        move(o, (0, 0, 0), (0, -.62, 0))


def ring_key(ang, dy, tilt):
    """A key hung on the ring: its bow at the origin's height, the bit down."""
    key(gold(), False, 2.25)
    bpy.context.view_layer.update()
    for o in list(bpy.context.scene.objects):
        move(o, (0, 0, -.72))
    bpy.context.view_layer.update()
    for o in list(bpy.context.scene.objects):
        move(o, (0, dy, 0), (tilt, ang, 0))


model('ring_key1')(lambda: ring_key(.20, -.18, .06))
model('ring_key2')(lambda: ring_key(.50, 0, 0))
model('ring_key3')(lambda: ring_key(.85, .20, -.06))


@model('key_ring')
def _():
    torus('ring', .52, .055, mat('iron_ring', (1.5, 1.5, 1.6), .7, .35, 'iron', .8, .3), (0, 0, 0), (0, math.pi / 2, 0), 32, 8)
    ball('clasp', .10, gold(), (0, 0, .52), seg=10)
    torus('clasp2', .10, .03, gold(), (0, 0, .52), (math.pi / 2, 0, 0), 14, 6)


# ---------------------------------------------------------------- medallions: the flat icons, now thick discs with relief on both sides

EMB = ['fire', 'lightning', 'light', 'acid', 'death', 'breath_fire', 'breath_lightning', 'breath_acid', 'heart']


def medallion(i, R, cz):
    src = bpy.data.images.load(os.path.join(SRC, 'emblems.png'), check_existing=True)
    w, h = src.size
    a = np.empty(w * h * 4, np.float32); src.pixels.foreach_get(a); a = a.reshape(h, w, 4)[::-1]
    c = a[h * (i // 3) // 3:h * (i // 3 + 1) // 3, w * (i % 3) // 3:w * (i % 3 + 1) // 3]
    disc = ~((c[..., 0] > .6) & (c[..., 1] < .35) & (c[..., 2] > .6))
    ys, xs = np.where(disc)
    y0, y1, x0, x1 = np.percentile(ys, .3), np.percentile(ys, 99.7), np.percentile(xs, .3), np.percentile(xs, 99.7)
    cy, cx, r = (y0 + y1) / 2, (x0 + x1) / 2, min(y1 - y0, x1 - x0) / 2 * .985
    im = bpy.data.images.new('emb%d' % i, c.shape[1], c.shape[0]); im.pixels.foreach_set(np.ascontiguousarray(c[::-1]).ravel()); im.pack()
    lum = c[..., :3] @ np.array([.3, .55, .15], np.float32)
    k = 5
    pad = np.pad(lum, k, mode='edge'); cs = np.cumsum(np.cumsum(pad, 0), 1)
    sm = (cs[2 * k:, 2 * k:] - cs[:-2 * k, 2 * k:] - cs[2 * k:, :-2 * k] + cs[:-2 * k, :-2 * k])[:c.shape[0], :c.shape[1]] / (4 * k * k)
    m = mat('emb%d' % i, (1.1, 1.1, 1.1), .15, .28, im, 1, .5, uv=True)
    seg, rings = (48, 18) if R > .8 else (24, 9)
    T = .17 * R
    for side in (-1, 1):
        v, f, uv = [], [], []
        for j in range(rings + 1):
            q = j / rings
            for s in range(seg):
                an = 2 * math.pi * s / seg
                x, z = q * math.cos(an), q * math.sin(an)
                px, py = cx + x * r * .985, cy - z * r * .985
                d = float(sm[min(max(int(py), 0), sm.shape[0] - 1), min(max(int(px), 0), sm.shape[1] - 1)])
                dep = T * (.55 + .55 * d + (.18 if q > .86 else 0)) if q < .97 else T * .5
                v.append((side * -x * R * -1 if side < 0 else -x * R, side * dep, cz + z * R)); uv.append((px / c.shape[1], 1 - py / c.shape[0]))
        for j in range(rings):
            for s in range(seg):
                a1, b1 = j * seg + s, j * seg + (s + 1) % seg
                f.append((a1, a1 + seg, b1 + seg, b1) if side < 0 else (a1, a1 + seg, b1 + seg, b1))
        me = bpy.data.meshes.new('face'); me.from_pydata(v, [], f)
        lay = me.uv_layers.new(name='src')
        for lp in me.loops:
            lay.data[lp.index].uv = uv[lp.vertex_index]
        ob = add(me, 'face', m, 60)
        import bmesh
        bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5); bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
        if sum(fc.normal.y for fc in bm.faces) * side < 0:
            bmesh.ops.reverse_faces(bm, faces=bm.faces)
        bm.to_mesh(me); bm.free()
    ob = lathe('edge', [(R * .97, -T * .55), (R * 1.02, -T * .3), (R * 1.02, T * .3), (R * .97, T * .55)], gold(), 48, 50)
    move(ob, (0, 0, cz), (math.pi / 2, 0, 0))


for _i, _e in enumerate(EMB):
    model('medal_' + _e)(lambda i=_i: medallion(i, 1.35 if i < 4 else 1.25 if i < 8 else .95, .36 if i < 4 else 0))


exec(compile(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'bl_more.py'), encoding='utf-8').read(), 'bl_more.py', 'exec'))
exec(compile(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'bl_traps.py'), encoding='utf-8').read(), 'bl_traps.py', 'exec'))


# ---------------------------------------------------------------- bake and write

def join_all():
    sc = bpy.context.scene
    dg = bpy.context.evaluated_depsgraph_get()
    bpy.context.view_layer.update()
    obs = []
    for o in list(sc.collection.all_objects):
        if o.type not in ('MESH', 'CURVE', 'FONT'):
            continue
        me = bpy.data.meshes.new_from_object(o.evaluated_get(dg), depsgraph=dg)
        n = bpy.data.objects.new(o.name + '_j', me)
        n.matrix_world = o.matrix_world.copy()
        if o.matrix_world.determinant() < 0:
            me.flip_normals()
        at = me.attributes.get('piece') or me.attributes.new('piece', 'INT', 'POINT')
        at.data.foreach_set('value', [int(o.get('bone', 0))] * len(me.vertices))
        ang = math.radians(float(o.get('smooth', 40)))
        me.polygons.foreach_set('use_smooth', [True] * len(me.polygons))
        if 'src' not in me.uv_layers:
            while me.uv_layers:
                me.uv_layers.remove(me.uv_layers[0])
            me.uv_layers.new(name='src')
        obs.append((n, ang))
    for o in list(sc.collection.all_objects):
        bpy.data.objects.remove(o)
    for n, _ in obs:
        sc.collection.objects.link(n)
    for n, ang in obs:
        bpy.ops.object.select_all(action='DESELECT')
        n.select_set(True); bpy.context.view_layer.objects.active = n
        bpy.ops.object.shade_smooth_by_angle(angle=min(ang, math.pi))
    bpy.ops.object.select_all(action='SELECT')
    bpy.context.view_layer.objects.active = obs[0][0]
    bpy.ops.object.join()
    ob = bpy.context.object
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)
    return ob


def world():
    """A soft sky with a warm lamp side: what gold and glass mirror."""
    w = bpy.data.worlds.new('w'); bpy.context.scene.world = w
    w.use_nodes = True
    n, l = w.node_tree.nodes, w.node_tree.links
    co, sep, r = n.new('ShaderNodeTexCoord'), n.new('ShaderNodeSeparateXYZ'), n.new('ShaderNodeValToRGB')
    mp = n.new('ShaderNodeMapRange')
    mp.inputs[1].default_value = -1
    l.new(co.outputs['Generated'], sep.inputs[0]); l.new(sep.outputs[2], mp.inputs[0]); l.new(mp.outputs[0], r.inputs[0])
    e = r.color_ramp.elements
    e[0].color, e[1].color = (.05, .035, .03, 1), (1.0, 1.0, 1.1, 1)
    e[0].position, e[1].position = .15, .95
    x = r.color_ramp.elements.new(.52); x.color = (.16, .13, .12, 1)
    x = r.color_ramp.elements.new(.62); x.color = (1.5, 1.35, 1.15, 1)
    x = r.color_ramp.elements.new(.76); x.color = (.42, .40, .42, 1)
    bg = n['Background'] if 'Background' in n else n.new('ShaderNodeBackground')
    l.new(r.outputs[0], bg.inputs[0]); bg.inputs[1].default_value = 1.0


def build(name):
    f, res = MODELS[name]
    bpy.ops.wm.read_factory_settings(use_empty=True)
    f()
    ob = join_all()
    me = ob.data
    me.uv_layers.new(name='bake'); me.uv_layers.active = me.uv_layers['bake']
    bpy.ops.object.mode_set(mode='EDIT'); bpy.ops.mesh.select_all(action='SELECT')
    bpy.ops.uv.smart_project(angle_limit=math.radians(60), island_margin=.004, area_weight=.4)
    bpy.ops.object.mode_set(mode='OBJECT')
    # the paintings use the first map, the bake the second
    for m in me.materials:
        n, l = m.node_tree.nodes, m.node_tree.links
        for t in [x for x in n if x.type == 'TEX_COORD']:
            for lk in list(t.outputs['UV'].links):
                u = n.new('ShaderNodeUVMap'); u.uv_map = 'src'; l.new(u.outputs[0], lk.to_socket)
    img = bpy.data.images.new('bake', res, res)
    for m in me.materials:
        t = m.node_tree.nodes.new('ShaderNodeTexImage'); t.image = img; m.node_tree.nodes.active = t
    world()
    sc = bpy.context.scene
    sc.render.engine = 'CYCLES'
    try:
        p = bpy.context.preferences.addons['cycles'].preferences; p.compute_device_type = 'OPTIX'; p.get_devices()
        for d in p.devices: d.use = True
        sc.cycles.device = 'GPU'
    except Exception as x:  # noqa: BLE001
        C.log('no GPU: %s' % x)
    sc.cycles.samples = 48
    sc.cycles.use_denoising = False
    sc.view_settings.view_transform = 'Standard'
    if name in MOTION and name != 'phoenix':      # what breaks: the pieces lie apart for the light, so that their inner sides get some too
        n = len(me.vertices); pc = np.empty(n, np.int32); me.attributes['piece'].data.foreach_get('value', pc)
        co = np.empty(n * 3, np.float32); me.vertices.foreach_get('co', co)
        far = co.reshape(-1, 3).copy(); far[:, 0] += (pc % 8) * 6; far[:, 1] += (pc // 8) * 6
        me.vertices.foreach_set('co', far.ravel()); me.update()
        bpy.ops.object.bake(type='COMBINED', margin=6, use_clear=True)
        me.vertices.foreach_set('co', co); me.update()
    else:
        bpy.ops.object.bake(type='COMBINED', margin=6, use_clear=True)
    px = np.empty(res * res * 4, np.float32); img.pixels.foreach_get(px)
    if not name.startswith(('barrel', 'chest', 'jar', 'break', 'wreck', 'gem_', 'crystal', 'hammer', 'halo')):   # the game lights these with a dim lamp only
        c = px.reshape(-1, 4); l = c[:, :3] @ np.array((.3, .59, .11), np.float32)
        c[:, :3] = np.maximum(l[:, None] + (c[:, :3] - l[:, None]) * (1.35 if name in TRAPS else 1.25), 0) * (.95 if name in TRAPS else 1.45)
        c[:, :3] = np.where(c[:, :3] > .7, .7 + .3 * np.tanh((c[:, :3] - .7) / .3), c[:, :3]); img.pixels.foreach_set(px)
    img.file_format = 'PNG'; img.filepath_raw = '%s/%s_0.png' % (OUT, name); img.save()
    write(ob, name)
    return ob


def arrays(ob):
    me = ob.data
    me.calc_loop_triangles()
    nl = len(me.loops)
    vi = np.empty(nl, np.int32); me.loops.foreach_get('vertex_index', vi)
    co = np.empty(len(me.vertices) * 3, np.float32); me.vertices.foreach_get('co', co); co = co.reshape(-1, 3)[vi]
    nr = np.empty(nl * 3, np.float32); me.corner_normals.foreach_get('vector', nr); nr = nr.reshape(-1, 3)
    uv = np.empty(nl * 2, np.float32); me.uv_layers['bake'].data.foreach_get('uv', uv); uv = uv.reshape(-1, 2)
    g = lambda q: np.stack([-q[:, 0], q[:, 2], -q[:, 1]], 1)
    pc = np.empty(len(me.vertices), np.int32); me.attributes['piece'].data.foreach_get('value', pc)
    rec = np.concatenate([g(co), g(nr), uv[:, :1], 1 - uv[:, 1:], pc[vi][:, None]], 1).astype(np.float32)
    un, inv = np.unique(np.round(rec, 4), axis=0, return_inverse=True)
    tri = np.empty(len(me.loop_triangles) * 3, np.int32); me.loop_triangles.foreach_get('loops', tri)
    return un.astype(np.float32), inv.ravel()[tri].astype(np.uint32)


def write(ob, name):
    """Two levels of detail: the model, and about a third of its triangles for things far away.
    Things that move: a bone for every piece, one level, and <name>.gta with a matrix per picture and piece."""
    lods, mo = [arrays(ob)], MOTION.get(name)
    nb = len(mo[0]) if mo else 1
    if not mo:
        lighter(ob, lods)
    with open('%s/%s.gtm' % (OUT, name), 'wb') as f:
        f.write(b'GTM2' + struct.pack('<3I', nb, len(lods), 1) + struct.pack('<16s24s3fi', b'root', b'', 0, 0, 0, -1) * nb)
        for un, idx in lods:
            f.write(struct.pack('<3I', len(un), len(idx), 1) + struct.pack('<5I', 0, len(un), 0, len(idx), 0))
            bw = np.zeros((len(un), 8), np.uint8); bw[:, 0] = un[:, 8].astype(np.uint8); bw[:, 4] = 255
            f.write(np.concatenate([np.ascontiguousarray(un[:, :8]).view(np.uint8).reshape(len(un), 32), bw], 1).tobytes())
            f.write(idx.tobytes())
    if mo:
        T = np.array([[-1, 0, 0, 0], [0, 0, 1, 0], [0, -1, 0, 0], [0, 0, 0, 1]], np.float32)      # Blender axes to the game's
        with open('%s/%s.gta' % (OUT, name), 'wb') as f:
            f.write(b'GTA1' + struct.pack('<2I', len(mo), nb))
            for row in mo:
                f.write(b''.join((T @ np.array(m, np.float32) @ T.T)[:3].astype('<f4').tobytes() for m in row))
    un = lods[0][0]
    lo, hi = un[:, :3].min(0), un[:, :3].max(0)
    C.log('%-22s %5d vertices %5d / %4d triangles  x %.2f..%.2f y %.2f..%.2f z %.2f..%.2f%s' % (name, len(un), len(lods[0][1]) // 3, len(lods[-1][1]) // 3, lo[0], hi[0], lo[1], hi[1], lo[2], hi[2], '  %d pieces, %d pictures' % (nb, len(mo)) if mo else ''))


def lighter(ob, lods):
    bpy.ops.object.mode_set(mode='EDIT'); bpy.ops.mesh.select_all(action='SELECT'); bpy.ops.mesh.remove_doubles(threshold=.0005); bpy.ops.object.mode_set(mode='OBJECT')
    d = ob.modifiers.new('d', 'DECIMATE'); d.ratio = .33
    bpy.ops.object.modifier_apply(modifier='d')
    lods.append(arrays(ob))


def sheet(names, path):
    """What was written, from the files themselves: picture only, no light."""
    bpy.ops.wm.read_factory_settings(use_empty=True)
    col = 6
    rows = (len(names) + col - 1) // col
    sc = bpy.context.scene
    for k, n in enumerate(names):
        b = open('%s/%s.gtm' % (OUT, n), 'rb').read()
        nv, ni = struct.unpack_from('<2I', b, 16 + 56 * struct.unpack_from('<I', b, 4)[0])
        o = 16 + 56 * struct.unpack_from('<I', b, 4)[0] + 12 + 20
        a = np.frombuffer(b, np.uint8, nv * 40, o).reshape(nv, 40)[:, :32].copy().view(np.float32)
        ix = np.frombuffer(b, np.uint32, ni, o + nv * 40).reshape(-1, 3)
        p = np.stack([-a[:, 0], -a[:, 2], a[:, 1]], 1)
        s = .72 / (p.max(0) - p.min(0)).max(); p = (p - (p.max(0) + p.min(0)) / 2) * s
        me = bpy.data.meshes.new(n); me.from_pydata(p.tolist(), [], ix.tolist())
        lay = me.uv_layers.new(name='u')
        lay.data.foreach_set('uv', np.stack([a[ix.ravel(), 6], 1 - a[ix.ravel(), 7]], 1).ravel())
        m = bpy.data.materials.new(n); m.use_nodes = True; t = m.node_tree; t.nodes.clear()
        im = t.nodes.new('ShaderNodeTexImage'); im.image = bpy.data.images.load('%s/%s_0.png' % (OUT, n)); em = t.nodes.new('ShaderNodeEmission'); ou = t.nodes.new('ShaderNodeOutputMaterial')
        t.links.new(im.outputs[0], em.inputs[0]); t.links.new(em.outputs[0], ou.inputs[0]); me.materials.append(m)
        ob = bpy.data.objects.new(n, me); sc.collection.objects.link(ob)
        ob.rotation_euler = (math.radians(28), 0, math.radians(0 if 'medal' in n or 'key' in n else 28)); ob.location = (k % col, 0, -(k // col))
    cam = bpy.data.cameras.new('c'); cam.type = 'ORTHO'; cam.ortho_scale = max(col, rows); co = bpy.data.objects.new('c', cam)
    co.location = (col / 2 - .5, -20, -(rows - 1) / 2); co.rotation_euler = (math.pi / 2, 0, 0); sc.collection.objects.link(co); sc.camera = co
    sc.render.engine = 'BLENDER_EEVEE'; sc.view_settings.view_transform = 'Standard'
    w = bpy.data.worlds.new('w'); sc.world = w; w.use_nodes = True; w.node_tree.nodes['Background'].inputs[0].default_value = (.03, .03, .035, 1)
    sc.render.resolution_x, sc.render.resolution_y = 1800, 300 * rows
    sc.render.filepath = path; bpy.ops.render.render(write_still=True)


def run(args):
    global SRC, OUT
    SRC, OUT = os.path.abspath(args[0]), os.path.abspath(args[1])
    os.makedirs(OUT, exist_ok=True)
    only, sh = C.opt(args, '--only'), C.opt(args, '--sheet')
    names = [n for n in MODELS if not only or any(n.startswith(o) for o in only.split(','))]
    for n in names:
        build(n)
    if sh:
        sheet(names, os.path.abspath(sh))
    return '%d models' % len(names)


C.main(run)
