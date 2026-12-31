"""World items, second part: food, junk, the special power-ups, crystals, the desert's chests and jars, and everything
that breaks. Loaded by bl_items.py, which holds the helpers and the baking. surfaces.png: 4 x 4 painted surfaces; rot.png:
2 x 2 of spoiled food.
"""
import bmesh

SURF = ('chicken', 'meat', 'bone', 'pine', 'melon', 'rind', 'apple', 'leather', 'feather', 'parch', 'frieze', 'hiero', 'clay', 'crystal', 'scrap', 'phoenix')
for _i, _s in enumerate(SURF):
    TILES['s_' + _s] = (_i % 4 / 4, _i // 4 / 4, _i % 4 / 4 + .25, _i // 4 / 4 + .25, 'surfaces.png')

for _i, _s in enumerate(('rapple', 'rmeat', 'mould', 'rflesh')):      # rot.png: spoiled food
    TILES['s_' + _s] = (_i % 2 / 2, _i // 2 / 2, _i % 2 / 2 + .5, _i // 2 / 2 + .5, 'rot.png')


def surf(name, color=(1.15, 1.15, 1.15), scale=.6, rough=.5, metal=0.0, bump=.5, gray=0.0, uv=False, tag=''):
    return mat('m_' + name + tag, color, metal, rough, 's_' + name, scale, bump, gray=gray, uv=uv)


def soot():
    return mat('soot', (.02, .015, .015), 0, .6)


def steel():
    return mat('steel', (.62, .66, .74), 1, .28, noise_s=5, tint=.3)


def sweep(name, pts, rs, m, seg=12, flat=1.0, nrm=None, smooth=180, rib=0):
    """A body along a line: a radius at every point; flat = thickness across `nrm`. rib: shallow edges round it."""
    P = [Vector(p) for p in pts]
    v, f, n = [], [], Vector(nrm) if nrm else None
    for i, p in enumerate(P):
        t = (P[min(i + 1, len(P) - 1)] - P[max(i - 1, 0)]).normalized()
        if n is None:
            n = t.orthogonal()
        n = (n - t * n.dot(t)).normalized()
        s = t.cross(n)
        for k in range(seg):
            a = 2 * math.pi * k / seg
            r = rs[i] * (1 + (.10 * math.cos(rib * a) if rib else 0))
            v.append(p + s * (r * math.cos(a)) + n * (r * flat * math.sin(a)))
    for i in range(len(P) - 1):
        for k in range(seg):
            a, b = i * seg + k, i * seg + (k + 1) % seg
            f.append((a, b, b + seg, a + seg))
    f += [tuple(range(seg))[::-1], tuple(range((len(P) - 1) * seg, len(P) * seg))]
    me = bpy.data.meshes.new(name)
    me.from_pydata([tuple(x) for x in v], [], f)
    bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bm.to_mesh(me); bm.free()
    return add(me, name, m, smooth)


def smooth_line(pts, n=6):
    """Points on a soft curve through the given ones (Catmull-Rom)."""
    P = [Vector(p) for p in pts]
    out = []
    for i in range(len(P) - 1):
        a, b, c, d = P[max(i - 1, 0)], P[i], P[i + 1], P[min(i + 2, len(P) - 1)]
        for k in range(n):
            t = k / n
            out.append(.5 * ((2 * b) + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t ** 3))
    return out + [P[-1]]


def curve(name, pts, rs, m, n=6, **k):
    L = smooth_line(pts, n)
    R = [r[0] for r in smooth_line([(r, 0, 0) for r in rs], n)]
    return sweep(name, L, R, m, **k)


def leaf(base, tip, w, m, nrm=(0, 1, 0), bend=0.0, thick=.16, seg=6):
    """A feather or a leaf: a flat body, broad in its middle, bent towards nrm."""
    a, b, n = Vector(base), Vector(tip), Vector(nrm)
    k = (.35, .8, 1, .98, .8, .45, .04)
    return sweep('leaf', [a.lerp(b, i / 6) + n * (bend * math.sin(math.pi * i / 6 * .9)) for i in range(7)], [w * q for q in k], m, seg, thick, nrm, 60)


def now():
    return set(bpy.context.scene.objects)


def put(obs, loc=(0, 0, 0), rot=(0, 0, 0), s=1.0):
    """Turns, sizes and moves things as one."""
    bpy.context.view_layer.update()
    S = Matrix.Diagonal((*s, 1)) if hasattr(s, '__len__') else Matrix.Scale(s, 4)
    M = Matrix.Translation(loc) @ Matrix.Rotation(rot[2], 4, 'Z') @ Matrix.Rotation(rot[1], 4, 'Y') @ Matrix.Rotation(rot[0], 4, 'X') @ S
    for o in obs:
        o.matrix_world = M @ o.matrix_world
    bpy.context.view_layer.update()


def fit(lo, hi, how='min', obs=None):
    """Sizes everything into a box given in game axes, middle on middle. how: min = inside it, max = the longest side fits,
    all = every side fits."""
    obs = obs or now()
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    p = []
    for o in obs:
        if o.type in ('MESH', 'CURVE', 'FONT'):
            e = o.evaluated_get(dg); me = e.to_mesh()
            p += [e.matrix_world @ v.co for v in me.vertices]; e.to_mesh_clear()
    a = [min(q[i] for q in p) for i in range(3)]; b = [max(q[i] for q in p) for i in range(3)]
    A, B = (-hi[0], -hi[2], lo[1]), (-lo[0], -lo[2], hi[1])
    r = [(B[i] - A[i]) / (b[i] - a[i]) for i in range(3)]
    if how != 'all':
        i = max(range(3), key=lambda q: b[q] - a[q])
        r = [min(r) if how == 'min' else r[i]] * 3
    put(obs, [(A[i] + B[i]) / 2 - r[i] * (a[i] + b[i]) / 2 for i in range(3)], s=r)


def wrap(ob, rep, z0, z1, v0=0.0, v1=1.0):
    """Lays a painting round the z axis: `rep` times about, its height from z0 to z1."""
    me = ob.data
    lay = me.uv_layers.get('src') or me.uv_layers.new(name='src')
    for p in me.polygons:
        c = p.center; ca = math.atan2(c.y, c.x)
        for li in p.loop_indices:
            q = me.vertices[me.loops[li].vertex_index].co
            a = math.atan2(q.y, q.x) if q.xy.length > 1e-3 else ca
            a = ca + (a - ca + math.pi) % (2 * math.pi) - math.pi
            lay.data[li].uv = (a / (2 * math.pi) * rep, v0 + (q.z - z0) / (z1 - z0) * (v1 - v0))
    return ob


# ---------------------------------------------------------------- food

def bone_(a, b, r, tag=''):
    m = surf('bone', (1.25, 1.2, 1.05), .7, .55)
    a, b = Vector(a), Vector(b)
    d = (b - a).normalized(); s = d.orthogonal().normalized()
    curve('bone', [a, a.lerp(b, .25), a.lerp(b, .75), b], [r * 1.15, r * .8, r * .8, r * 1.15], m, seg=10)
    for e in (a, b):
        for k in (-1, 1):
            ball('knuckle', r * 1.45, m, e + s * (k * r * 1.05), seg=10)


def apple_body(m, stem):
    o = lathe('apple', [(.0001, -.68), (.24, -.78), (.5, -.70), (.74, -.40), (.90, .05), (.93, .40), (.80, .72), (.52, .86), (.24, .76), (.08, .60), (.0001, .56)], m, 40, 180,
          lambda a: 1 + .035 * math.cos(5 * a))
    wrap(o, 4, -.80, .90, .08, .92)
    curve('stem', [(0, 0, .55), (.03, 0, .85), (.14, 0, 1.12)], [.05, .04, .06], mat('stem', (.22, .12, .05), 0, .8, noise_s=12, tint=.4), 4, seg=8)
    leaf((.05, 0, .92), (.70, -.16, 1.14), .19, stem, (0, -.25, 1), .10)


def green_leaf():
    return mat('green_leaf', (.10, .42, .05), 0, .4, noise_s=9, tint=.45)


@model('food_apple')
def _():
    apple_body(surf('apple', (1.35, 1.0, .95), 1, .14, bump=.1, uv=True), green_leaf())
    fit((-.85, -.8, -.8), (.75, 1.05, .8), 'max')


def spoil(ob, amp, holes, seed, inside):
    """Rots a body: it sinks in between bumps; holes: (direction, radius, depth) are eaten into it and show `inside`."""
    me = ob.data
    c = sum((v.co for v in me.vertices), Vector()) / len(me.vertices)
    me.materials.append(inside)
    k = len(me.materials) - 1
    at = []
    for d, r, h in holes:
        d = Vector(d).normalized()
        at.append((max((v.co for v in me.vertices), key=lambda q: (q - c).normalized().dot(d)).copy(), r, h))
    old = [v.co.copy() for v in me.vertices]
    for v, q in zip(me.vertices, old):
        n = noise.noise(q * 1.7 + Vector((seed, 0, 0))) * .75 + noise.noise(q * 4.5 + Vector((0, seed, 0))) * .35
        w = 1 - amp * max(0, n + .15) * 1.6
        for p, r, h in at:
            e = (q - p).length / r
            if e < 1:
                w -= h * (1 - e ** 3)
            elif e < 1.35:
                w += .05 * (1.35 - e) / .35
        v.co = c + (q - c) * w
    for f in me.polygons:
        m = sum((old[i] for i in f.vertices), Vector()) / len(f.vertices)
        if any((m - p).length < r * .93 for p, r, h in at):
            f.material_index = k
    return [p for p, r, h in at]


def mould(ob, spots, seed):
    """Fuzzy clumps on a body: (direction, size)."""
    m, r = surf('mould', (1.0, 1.05, .95), 1.6, .95, bump=1.0), random.Random(seed)
    me = ob.data
    c = sum((v.co for v in me.vertices), Vector()) / len(me.vertices)
    for d, s in spots:
        d = Vector(d).normalized()
        q = max(me.vertices, key=lambda v: (v.co - c).normalized().dot(d))
        n = (q.co - c).normalized(); u = n.orthogonal().normalized(); w = n.cross(u)
        for i in range(9):
            a, e = i * 2.4, s * math.sqrt(i / 9)
            t = q.co + u * (e * math.cos(a)) + w * (e * math.sin(a)) - n * (.25 * s * (i / 9) ** 2 + .01)
            ball('mould', s * r.uniform(.28, .42) * (1.25 - .6 * i / 9), m, t, (1, 1, 1), 7)


def slime_run(pts, r=.05):
    m = mat('rot_slime', (.30, .34, .04), 0, .06, noise_s=5, tint=.35)
    curve('slime', pts, [r * .6, r, r * .8, r * .9][:len(pts)], m, 4, seg=8)
    ball('drop', r * 1.45, m, Vector(pts[-1]) - Vector((0, 0, r * .6)), (1, 1, 1.35), 10)


def maggot(p, d, s=1.0):
    m = mat('maggot', (.88, .80, .56), 0, .3, noise_s=20, tint=.15)
    p, d = Vector(p), Vector(d).normalized()
    u = d.orthogonal().normalized()
    L = [p - d * .10 * s, p + d * .05 * s, p + d * .15 * s + u * .05 * s, p + d * .20 * s + u * .14 * s]
    curve('maggot', L, [.045 * s, .058 * s, .055 * s, .03 * s], m, 5, seg=8)
    ball('mh', .022 * s, soot(), L[-1], seg=6)


def flies(pts):
    b, w = mat('fly', (.03, .035, .04), .3, .3), mat('fly_wing', (.55, .60, .62), 0, .2)
    for i, p in enumerate(pts):
        n = now()
        ball('fly', .045, b, (0, 0, 0), (1, 1.5, .9), 8); ball('flyh', .032, mat('fly_eye', (.35, .03, .02), 0, .2), (0, -.075, .01), seg=6)
        for s in (-1, 1):
            leaf((s * .02, .01, .035), (s * .13, .07, .075), .035, w, (0, 0, 1), 0, .14)
        put(now() - n, p, (.2, .1 * i, i * 1.9))


@model('food_apple_poison')
def _():      # rotten: shrunk, bruised, eaten into, mouldy
    apple_body(surf('rapple', (1.25, 1.25, 1.1), 1, .3, bump=.5, uv=True), mat('dead_leaf', (.22, .13, .05), 0, .8, noise_s=9, tint=.5))
    o = [q for q in now() if q.name.startswith('apple')][0]
    h = spoil(o, .16, (((-.25, -1, .10), .34, .30), ((.95, .35, -.15), .24, .24), ((-.7, .8, .3), .20, .2)), 3, surf('rflesh', (1.1, 1.0, .9), .9, .2, bump=.7))
    mould(o, (((.62, -.75, .28), .20), ((-.8, -.35, .55), .16), ((.1, .9, -.2), .24), ((.45, -.7, -.5), .11)), 5)
    maggot(h[0] + Vector((.04, .10, .02)), (-.1, -1, .15), 1.25); maggot(h[0] + Vector((-.12, .12, -.10)), (-.4, -1, -.3), .85); maggot(h[1] + Vector((-.08, 0, 0)), (1, .2, .3), 1)
    slime_run([h[0] + Vector((.02, .02, -.26)), h[0] + Vector((.03, -.02, -.42)), h[0] + Vector((.02, .06, -.62)), h[0] + Vector((.02, .10, -.80))], .045)
    slime_run([h[1] + Vector((.0, 0, -.18)), h[1] + Vector((-.02, 0, -.34)), h[1] + Vector((-.12, 0, -.52))], .04)
    flies(((.55, -.75, .95), (-.75, -.55, .85), (-.95, -.6, -.2)))
    fit((-.9, -.85, -.8), (.75, 1.05, .8), 'max')


def crossbones():
    bone_((-1.15, 0, -.95), (1.15, .10, .95), .13)
    bone_((1.15, 0, -.95), (-1.15, -.10, .95), .13)


@model('bones_side')
def _():      # behind the poison apple: across the z axis of the game
    crossbones()
    put(now(), rot=(0, 0, math.pi / 2))
    fit((-.35, .12, -1.5), (.35, 2.75, 1.5), 'max')


@model('bones_front')
def _():
    crossbones()
    fit((-1.4, -1.2, -.4), (1.4, 1.2, .4), 'max')


@model('food_banana')
def _():
    y = mat('banana', (1.0, .62, .04), 0, .35, noise_s=2.2, tint=.18)
    d = mat('stem', (.22, .12, .05), 0, .8, noise_s=12, tint=.4)
    g = mat('banana_neck', (.62, .62, .08), 0, .4, noise_s=6, tint=.3)
    for i, a in enumerate((-.72, -.25, .22, .70)):      # a hand: all hang from one crown, bend forward and spread, tips apart
        n = now(); k = (.93, 1.03, 1, .9)[i]; u = (.10, -.04, 0, .14)[i]
        P = [(0, .02, .02), (0, -.02, -.20), (0, -.12, -.46), (0, -.42, -.92 + u * .5), (0, -.88 * k, -1.24 + u), (0, -1.34 * k, -1.28 + u), (0, -1.56 * k, -1.20 + u)]
        curve('ban', P[1:], [.105, .17, .25, .265, .18, .065], y, 5, seg=6, smooth=40)
        curve('neck', [P[0], P[1], (0, -.075, -.36)], [.10, .108, .135], g, 3, seg=8)
        ball('tip', .07, d, (0, -1.58 * k, -1.19 + u), seg=8)
        put(now() - n, rot=(0, 0, a))
    curve('crown', [(0, .10, .30), (0, .05, .14), (0, 0, -.06)], [.10, .13, .17], d, 3, seg=10)      # around the ends of the necks
    fit((-1.1, .72, -1.0), (1.1, 2.75, 1.3), 'max')


@model('food_cherry')
def _():
    r = mat('cherry', (.62, .012, .02), 0, .06, noise_s=2, tint=.3)
    g = mat('stalk', (.22, .36, .06), 0, .6, noise_s=9, tint=.3)
    for x, y, z, k in ((-.42, .05, -.30, 1), (.45, -.10, -.42, .94)):
        n = now()
        lathe('cherry', [(.0001, -.46), (.24, -.42), (.42, -.22), (.48, .04), (.42, .28), (.24, .40), (.10, .36), (.0001, .31)], r, 28, 180, lambda a: 1 - .05 * max(0, math.cos(a + 1.57)) ** 8)
        put(now() - n, (x, y, z), (0, 0, 0), k)
        curve('stalk', [(x, y, z + .30), (x * .82, y, .55), (.02, 0, 1.38)], [.028, .026, .04], g, 6, seg=8)
    leaf((.02, 0, 1.36), (.88, -.10, 1.08), .22, green_leaf(), (0, -.3, 1), .10)
    fit((-.72, -.45, -.52), (.62, 1.42, .52), 'max')


def drumstick(m):
    b = surf('bone', (1.25, 1.2, 1.05), .7, .55)
    curve('meat', [(0, 0, -1.12), (0, -.03, -.92), (.02, -.04, -.45), (.01, 0, .10), (0, 0, .52), (0, 0, .66)], [.10, .46, .62, .42, .19, .15], m, 5, seg=24, rib=3)
    curve('shank', [(0, 0, .40), (0, 0, .75), (0, 0, 1.02)], [.13, .10, .12], b, 4, seg=12)
    for s in (-1, 1):
        ball('knuckle', .16, b, (s * .11, 0, 1.08), seg=12)


@model('food_chicken')
def _():
    drumstick(surf('chicken', (1.35, 1.2, 1.0), .5, .22, bump=.6))
    put(now(), rot=(-.6, 0, 0))
    fit((-.55, -1.15, -.95), (.5, 1.15, .8), 'max')


@model('food_chicken_bad')
def _():
    drumstick(surf('rmeat', (1.35, 1.3, 1.15), .55, .22, bump=.8))
    o = [q for q in now() if q.name.startswith('meat')][0]
    h = spoil(o, .20, (((-.35, -1, -.15), .30, .34), ((.9, .3, -.5), .24, .28), ((-.6, .8, .2), .24, .28)), 8, surf('rflesh', (1.15, .75, .65), 1.0, .2, bump=.7, tag='_m'))
    mould(o, (((.55, -.8, .35), .19), ((-.9, -.2, -.45), .20), ((.2, .95, -.4), .22), ((.35, -.8, -.75), .12)), 6)
    maggot(h[0] + Vector((.05, .10, .04)), (.1, -1, .2), 1.3); maggot(h[0] + Vector((-.10, .11, -.06)), (-.4, -1, -.2), 1.0); maggot(h[0] + Vector((.0, .12, -.14)), (.3, -1, -.5), .8); maggot(h[1] + Vector((-.08, 0, 0)), (1, .1, .3), 1.1)
    slime_run([h[0] + Vector((.0, .03, -.24)), h[0] + Vector((.02, .0, -.44)), h[0] + Vector((.04, .10, -.68)), h[0] + Vector((.04, .16, -.88))], .05)
    slime_run([h[1] + Vector((0, 0, -.16)), h[1] + Vector((-.06, 0, -.36)), h[1] + Vector((-.16, 0, -.56))], .045)
    flies(((.62, -.6, .75), (-.65, -.55, .55), (.75, -.5, -.35)))
    put(now(), rot=(-.35, 0, 0))
    fit((-.6, -.95, -.75), (.6, 1.55, .7), 'max')


@model('food_ham')
def _():
    glaze = surf('chicken', (1.35, .85, .75), .45, .2, bump=.5, tag='_ham')
    fat = mat('fat', (.74, .52, .32), 0, .4, noise_s=6, tint=.15)
    pink = surf('meat', (1.35, 1.25, 1.15), .5, .3, bump=.3, gray=.15, tag='_ham')
    L = lathe('ham', [(.86, 0), (.96, .10), (1.0, .35), (.92, .75), (.66, 1.15), (.36, 1.42), (.24, 1.58), (.20, 1.62)], glaze, 36, 60, lambda a: 1 + .05 * math.cos(2 * a))
    lathe('fat', [(.80, -.03), (.88, -.02), (.87, .05), (.80, .05)], fat, 36, 60, lambda a: 1 + .05 * math.cos(2 * a))
    lathe('face', [(.0001, -.035), (.5, -.03), (.81, -.02), (.81, .05), (.0001, .06)], pink, 36, 60, lambda a: 1 + .05 * math.cos(2 * a))
    b = surf('bone', (1.25, 1.2, 1.05), .7, .55)
    torus('marrow', .13, .05, b, (.18, .10, -.045), seg=18)
    ball('marrow2', .09, mat('marrow', (.55, .15, .10), 0, .5), (.18, .10, -.03), (1, 1, .4), 10)
    curve('shank', [(0, 0, 1.45), (0, 0, 1.9), (0, 0, 2.15)], [.14, .11, .14], b, 3, seg=12)
    for s in (-1, 1):
        ball('knuckle', .15, b, (s * .11, 0, 2.2), seg=10)
    for i in range(12):      # the crossed cuts of a glazed ham
        a = i * math.pi / 6
        ball('clove', .035, soot(), (.985 * math.cos(a), .985 * math.sin(a), .45 + .22 * (i % 2)), seg=6)
    put(now(), rot=(math.radians(-62), 0, .3))      # the cut side to the front
    fit((-.85, -.85, -.9), (1.05, .95, .9), 'max')


@model('food_melon')
def _():
    flesh, rind = surf('melon', (1.25, 1.1, 1.1), .62, .2, bump=.4), surf('rind', (1.3, 1.3, 1.1), .55, .25, bump=.1)
    pale = mat('pale', (.80, .88, .50), 0, .4, noise_s=8, tint=.12)
    n, W = 25, math.radians(26)
    E = Matrix.Diagonal((1.35, 1.0, 1.0))
    def pt(r, t, w):      # t round the half disc, w across the slice
        return tuple(E @ Vector((r * math.cos(t), r * math.sin(t) * math.sin(w), -r * math.sin(t) * math.cos(w))))
    v, f = [], []      # the rind
    for j in range(7):
        w = -W + 2 * W * j / 6
        v += [pt(1, math.pi * i / (n - 1), w) for i in range(n)]
    for j in range(6):
        for i in range(n - 1):
            f.append((j * n + i, j * n + i + 1, (j + 1) * n + i + 1, (j + 1) * n + i))
    def mk(name, v, f, m, s):
        me = bpy.data.meshes.new(name); me.from_pydata(v, [], f)
        bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-4)
        c = Vector((0, 0, -.45))
        bm.normal_update()
        for q in bm.faces:
            if q.normal.dot(q.calc_center_median() - c) < 0:
                q.normal_flip()
        bm.to_mesh(me); bm.free()
        return add(me, name, m, s)
    mk('rind', v, f, rind, 50)
    for w in (-W, W):
        for r0, r1, m in ((.0, .86, flesh), (.86, .945, pale), (.945, 1.0, rind)):
            rr = np.linspace(r0, r1, 5 if r0 == 0 else 2)
            v = [pt(r, math.pi * i / (n - 1), w) for r in rr for i in range(n)]
            mk('cut', v, [(j * n + i, j * n + i + 1, (j + 1) * n + i + 1, (j + 1) * n + i) for j in range(len(rr) - 1) for i in range(n - 1)], m, 20)
    put(now(), rot=(.25, .12, .35))
    fit((-1.2, -.75, -.85), (1.2, .95, .95), 'max')


@model('food_pineapple')
def _():      # one body: the game keeps the leaves apart, they are left out there. y .25..2.95 of the item, its node at 1.52
    p = [(.0001, -1.0), (.30, -.99), (.52, -.86), (.66, -.52), (.70, -.10), (.65, .32), (.50, .64), (.28, .78), (.0001, .80)]
    L = smooth_line([(r, 0, z) for r, z in p], 4)
    b = lathe('pine', [(max(q.x, .0001), q.z) for q in L], surf('pine', (1.45, 1.3, 1.1), 1, .4, bump=1.0, uv=True), 48, 60)
    wrap(b, 3, -1.0, .80, 0, 1.25)
    for v in b.data.vertices:      # its scales stand out a little
        a = math.atan2(v.co.y, v.co.x); k = 1 + .035 * abs(math.sin(a * 6 + v.co.z * 8) * math.sin(a * 6 - v.co.z * 8))
        v.co.x *= k; v.co.y *= k
    g = mat('pine_leaf', (.10, .40, .12), 0, .4, noise_s=7, tint=.5)
    r = random.Random(3)
    for ring, (n, L, out) in enumerate(((9, .62, .95), (8, .88, .62), (6, 1.05, .32), (4, 1.12, .12))):
        for i in range(n):
            a = 2 * math.pi * (i + .37 * ring) / n + r.uniform(-.1, .1)
            c, s = math.cos(a), math.sin(a)
            sweep('pl', [(c * .16, s * .16, .72), (c * (.16 + out * L * .35), s * (.16 + out * L * .35), .72 + L * .45), (c * (.16 + out * L * .72), s * (.16 + out * L * .72), .72 + L * .82), (c * (.16 + out * L * 1.1), s * (.16 + out * L * 1.1), .72 + L * .88)],
                  [.10, .11, .07, .006], g, 6, .28, (c, s, .4), 50)
    fit((-.72, -1.27, -.72), (.72, 1.43, .72), 'max')


@model('food_steak')
def _():
    fat = mat('fat', (.74, .52, .32), 0, .4, noise_s=6, tint=.15)
    o = [(-.62, .82), (-.05, .92), (.52, .74), (.90, .28), (.80, -.28), (.34, -.62), (.02, -.92), (-.46, -.86), (-.86, -.40), (-.92, .28)]
    O = [(p.x, p.y) for p in smooth_line([(*p, 0) for p in o + o[:1]], 5)][:-1]
    plate('fat', O, .44, fat, .10)
    M = [(x * .85 + .0, y * .85 + .02) for x, y in O]
    plate('meat', M, .52, surf('meat', (1.25, .95, .9), .55, .22, bump=.4), .07)
    b = surf('bone', (1.3, 1.25, 1.1), .9, .55)
    for y in (-.25, .25):
        torus('bone', .16, .055, b, (-.38, y, .30), (math.pi / 2, 0, 0), 20)
        ball('marrow', .12, mat('marrow', (.55, .15, .10), 0, .5), (-.38, y * .98, .30), (1, .4, 1), 10)
    put(now(), rot=(-.25, 0, .25))
    fit((-.95, -.95, -.75), (.95, .95, .75), 'max')


@model('food_ribs')
def _():      # meat and bones in one, at the node of the meat
    m = surf('chicken', (1.35, .72, .55), .45, .2, bump=.7, tag='_ribs')
    b = surf('bone', (1.3, 1.25, 1.1), .7, .55)
    for i in range(6):
        z = -.70 + i * .28
        k = 1 - .025 * (i - 2.5) ** 2
        curve('rib', [(-.92 * k, .32, z + .05), (-.55, .0, z), (0, -.13, z - .02), (.55, .0, z), (.92 * k, .32, z + .05)], [.07, .075, .08, .075, .07], b, 4, seg=10)
        curve('meat', [(-.66 * k, .10, z + .02), (-.45, -.02, z), (0, -.13, z - .02), (.45, -.02, z), (.66 * k, .10, z + .02)], [.12, .175, .185, .175, .12], m, 4, seg=14, flat=.85, nrm=(0, 1, 0))
        for s in (-1, 1):
            ball('end', .085, b, (s * .93 * k, .33, z + .05), seg=8)
    put(now(), rot=(-.2, 0, .2))
    fit((-.95, -.82, -.65), (.95, .85, .65), 'max')


@model('food_plate')
def _():      # the plate with its dinner; node at y 1.08
    s = silver()
    lathe('plate', [(.0001, -.02), (.50, -.02), (.62, .02), (.98, .20), (1.03, .23), (.98, .25), (.62, .09), (.0001, .06)], s, 48, 40)
    torus('rim', 1.0, .03, gold(), (0, 0, .235), seg=48)
    n = now()
    drumstick(surf('chicken', (1.35, 1.2, 1.0), .5, .22, bump=.6))
    put(now() - n, (-.12, .12, .33), (math.pi / 2 - .1, 0, .9), .60)
    pea, car = mat('pea', (.16, .55, .06), 0, .25, noise_s=8, tint=.25), mat('carrot', (.95, .30, .03), 0, .35, noise_s=9, tint=.25)
    r = random.Random(8)
    for i in range(26):
        a, d = r.uniform(-.5, .9), r.uniform(.2, .55)
        ball('pea', .065, pea, (d * math.cos(a) + .12, d * math.sin(a) - .02, .13 + .07 * (i % 3)), seg=8)
    for i in range(4):
        sweep('carrot', [(-.40 + i * .13, -.66, .14), (-.33 + i * .13, -.35, .16), (-.28 + i * .13, -.02, .24)], [.03, .065, .085], car, 10)
        leaf((-.28 + i * .13, -.02, .25), (-.24 + i * .13, .18, .36), .05, green_leaf(), (0, 0, 1))
    ball('potato', .20, surf('chicken', (1.2, 1.15, .8), .8, .5, gray=.3, tag='_pot'), (.42, .45, .22), (1.2, .9, .8), 12)
    fit((-1.03, -.06, -1.03), (1.03, .75, 1.03), 'max')


# ---------------------------------------------------------------- junk

@model('junk', 1024)
def _():      # box x -1.73..1.91, y 0..2.9
    r = random.Random(12)
    f = hill(1.75, 1.75, .62, 9)
    rust, wood = surf('scrap', (1.1, 1.05, 1.0), .55, .55, .3, .8), wood_m('w_brown', (4.6, 4.0, .95))
    flat = wood_flat(wood)
    heap('dirt', f, 1.72, 1.72, surf('scrap', (.80, .74, .66), .45, .8, bump=1.0, gray=.45, tag='_dirt'))
    for i in range(16):      # plates and boards that stick out
        a, d = r.uniform(0, 6.28), r.uniform(.3, 1.35)
        x, y = d * math.cos(a), d * math.sin(a)
        L, w = r.uniform(.35, .75), r.uniform(.12, .30)
        o = box('scrap', (-L / 2, -w / 2, -.025), (L / 2, w / 2, .025), rust if i % 3 else flat, .012)
        move(o, (x, y, f(x, y) + .06), (r.uniform(-.6, .6), r.uniform(-.6, .6), r.uniform(0, 3)))
    n = now()      # a cart wheel
    torus('tyre', .66, .055, iron(), seg=32); torus('felloe', .58, .07, flat, seg=32, seg2=6)
    ball('hub', .16, flat, (0, 0, 0), (1, 1, 1.1), 12); torus('hubr', .15, .035, iron(), (0, 0, .06), seg=16)
    for i in range(8):
        a = i * math.pi / 4
        tube('spoke', [(.1 * math.cos(a), .1 * math.sin(a), 0), (.55 * math.cos(a), .55 * math.sin(a), 0)], .042, flat)
    put(now() - n, (-.78, -.62, .70), (1.05, .25, -.35))
    n = now()      # the sign
    tube('post', [(0, 0, -1.2), (.04, 0, .5)], .055, flat)
    for i, (z, a) in enumerate(((.16, .02), (.46, -.03), (.76, .015))):
        o = box('board', (-.68, -.035, z - .14), (.68 + .05 * i, .035, z + .14), flat, .02); move(o, rot=(0, a, 0))
    t = bpy.data.curves.new('junk', 'FONT'); t.body, t.size, t.extrude, t.align_x, t.offset = 'JUNK', .56, .012, 'CENTER', .012
    o = bpy.data.objects.new('junk', t); bpy.context.scene.collection.objects.link(o)
    t.materials.append(mat('red_paint', (.75, .03, .015), 0, .5, noise_s=14, tint=.4)); move(o, (0, -.045, .27), (math.pi / 2, 0, 0))
    for x in (-.55, .58):
        for z in (.16, .46, .76):
            ball('nail', .028, iron(), (x, -.04, z), seg=6)
    put(now() - n, (.35, .25, 1.62), (-.08, .16, .12))
    n = now()      # a bent sword
    curve('blade', [(0, 0, 0), (.02, 0, .55), (.18, 0, 1.05), (.45, 0, 1.35)], [.09, .09, .08, .015], rust, 5, seg=6, flat=.22, nrm=(0, 1, 0), smooth=30)
    tube('guard', [(-.24, 0, 0), (.24, 0, 0)], .04, iron()); tube('grip', [(0, 0, 0), (0, 0, -.3)], .045, surf('leather'))
    put(now() - n, (.95, .55, .55), (.15, .55, .4))
    n = now()      # an old boot, a skull, a jug, a gear
    boot(surf('leather', (1.0, .85, .75), .8, .7), False)
    put(now() - n, (.95, -.95, .52), (.0, .5, .8), .42)
    skull((-.05, -1.18, .55), .85, (-.25, .1, .2), surf('bone', (1.1, 1.0, .85), .7, .55), soot())
    n = now()
    lathe('jug', [(.10, 0), (.26, .06), (.32, .25), (.24, .48), (.10, .58), (.09, .72), (.13, .76)], surf('clay', (1.0, 1.0, 1.0), .8, .5), 20, 60)
    put(now() - n, (-1.05, .65, .40), (.0, -1.0, .4))
    n = now()
    lathe('gear', [(.30, -.05), (.30, .05), (.12, .05), (.12, -.05)], rust, 32, 30, lambda a: 1.0 + .16 * (math.cos(10 * a) > 0))
    put(now() - n, (.45, -.85, .72), (.7, .3, 0))
    fit((-1.73, 0, -1.75), (1.8, 2.75, 1.75), 'max')


# ---------------------------------------------------------------- special power-ups

@model('hammer')
def _():      # upright: the game's handle with the two halves of its head
    g, s, blue = gold(), steel(), mat('rune', (.10, .45, 1.0), 0, .3, emit=(.05, .35, 1.0), emit_s=.6)
    lea = surf('leather', (1.2, 1.05, .95), 1.1, .6)
    tube('shaft', [(0, 0, -1.30), (0, 0, .60)], .085, wood_flat(wood_m('w_brown', (4.6, 4.0, .95))), 12)
    for i in range(9):
        torus('wrap', .098, .034, lea, (0, 0, -1.18 + i * .085), (.16, 0, 0), 16, 6)
    ball('pommel', .16, g, (0, 0, -1.40), seg=14); torus('pr', .11, .03, g, (0, 0, -1.26), seg=16)
    for z in (-.38, .18):
        torus('band', .10, .035, g, (0, 0, z), seg=16)
    box('head', (-.27, -.62, .42), (.27, .62, .98), s, .06)
    for y in (-1, 1):
        lo, hi = sorted((y * .60, y * .80))
        box('face', (-.34, lo, .35), (.34, hi, 1.05), trim(silver()), .05)
        lo, hi = sorted((y * .52, y * .60))
        box('collar', (-.31, lo, .38), (.31, hi, 1.02), g, .02)
        for x in (-.27, .27):
            for z in (.43, .97):
                ball('stud', .05, g, (x, y * .81, z), seg=8)
    box('mid', (-.30, -.13, .39), (.30, .13, 1.01), g, .03)
    for x in (-1, 1):      # a rune of lightning on each side
        o = plate('bolt', [(-.05, .24), (.10, .24), (.03, .06), (.14, .06), (-.08, -.26), (-.01, -.03), (-.12, -.03)], .05, blue, .01)
        move(o, (x * .30, 0, .70), (0, 0, math.pi / 2))
        for y in (-.36, .36):
            o = plate('runes', [(-.03, .16), (.03, .16), (.03, .04), (.12, .12), (.12, .04), (.03, -.05), (.03, -.16), (-.03, -.16), (-.03, -.05), (-.12, .04), (-.12, .12), (-.03, .04)], .03, blue, .005)
            move(o, (x * .275, y, .70), (0, 0, math.pi / 2))
    fit((-.42, .38, -.95), (.42, 3.25, .95), 'max')


@model('halo')
def _():
    g = mat('halo', (1.0, .72, .22), .6, .18, emit=(1.0, .62, .12), emit_s=.9)
    torus('ring', .68, .075, g, seg=48, seg2=12); torus('ring2', .55, .028, g, seg=48)
    for i in range(16):
        a = i * math.pi / 8
        L = .20 if i % 2 else .12
        sweep('ray', [(.70 * math.cos(a), .70 * math.sin(a), 0), ((.74 + L) * math.cos(a), (.74 + L) * math.sin(a), 0)], [.055, .004], g, 6, .6, (0, 0, 1))
        ball('pearl', .035, mat('pearl', (1, .97, .88), 0, .15, emit=(1, .9, .7), emit_s=.6), (.615 * math.cos(a), .615 * math.sin(a), .02), seg=8)


def finger(base, d, L, m, claw, up=(0, 0, 1), curl=.6, r=.085):
    b, d, u = Vector(base), Vector(d).normalized(), Vector(up)
    p, a = [b], 0
    for k in (.42, .32, .26):
        p.append(p[-1] + (d * math.cos(a) - u * math.sin(a)) * L * k); a += curl
    curve('finger', p, [r * 1.1, r * 1.05, r * .92, r * .7], m, 5, seg=10)
    for q in p[1:-1]:
        ball('joint', r * 1.18, m, q + u * .01, seg=8)
    sweep('claw', [p[-1] - (p[-1] - p[-2]) * .15, p[-1] + (d * math.cos(a) - u * math.sin(a)) * L * .13, p[-1] + (d * math.cos(a + .4) - u * math.sin(a + .4)) * L * .28], [r * .72, r * .5, .004], claw, 8)


@model('hand_death')
def _():
    m = surf('leather', (.62, .95, .42), .9, .5, bump=.7, gray=.8, tag='_dead')
    c = mat('claw', (.05, .045, .03), 0, .25)
    curve('arm', [(0, .95, .06), (0, .55, .05), (0, .25, .02)], [.19, .16, .21], m, 4, seg=14, flat=.75, nrm=(0, 0, 1))
    curve('palm', [(0, .32, .02), (0, .05, .04), (0, -.30, .03), (0, -.42, 0)], [.20, .34, .37, .30], m, 5, seg=18, flat=.36, nrm=(0, 0, 1))
    for i, (x, L) in enumerate(((-.29, .72), (-.10, .84), (.09, .80), (.27, .62))):
        finger((x, -.36, .02), (x * .45, -1, .12), L, m, c, curl=.42)
        tube('sinew', [(x * .5, .15, .125), (x, -.36, .11)], .022, m)
    finger((.30, .02, 0), (.95, -.62, .05), .62, m, c, curl=.35, r=.095)
    g = gold()
    torus('cuff', .20, .045, g, (0, .70, .06), (math.pi / 2, 0, 0), 24, scale=(1, 1, 1))
    for x in (-.17, 0, .17):
        gem(random.Random(2), 'red' if 'red' in GEMS else list(GEMS)[0], (x, .70, .06 + math.sqrt(max(.01, .06 - x * x))), .06)
    ball('stump', .13, mat('blood', (.35, .01, .01), 0, .3), (0, .95, .06), (1, .3, .75), 10)
    fit((-2.75, .45, .45), (-1.05, 1.65, 3.05), 'max')


@model('heart_amulet')
def _():
    g, red = gold(), mat('heart_red', (.72, .01, .02), 0, .05, emit=(.7, .0, .01), emit_s=.35)
    H = []
    for i in range(40):
        t = 2 * math.pi * i / 40
        H.append((16 * math.sin(t) ** 3 / 17, (13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t)) / 17))
    def dome(k, h, m, y0):      # a swollen heart, both sides
        v, f = [], []
        for s in (-1, 1):
            b = len(v)
            for q in np.linspace(1, 0, 8):
                v += [(x * k * q, s * (y0 + h * math.sqrt(max(0, 1 - q ** 2.2))), (z + .15) * k * q - .15 * k) for x, z in H]
            f += [(b + j * 40 + i, b + j * 40 + (i + 1) % 40, b + (j + 1) * 40 + (i + 1) % 40, b + (j + 1) * 40 + i) for j in range(7) for i in range(40)]
        f += [(i, (i + 1) % 40, 320 + (i + 1) % 40, 320 + i) for i in range(40)]
        me = bpy.data.meshes.new('heart'); me.from_pydata(v, [], f)
        bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-4); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bm.to_mesh(me); bm.free()
        return add(me, 'heart', m, 50)
    dome(1.0, .24, trim(gold()), .06); dome(.60, .30, red, .12)
    for s in (-1, 1):
        tube('bezel', [(x * .62, s * .27, z * .62) for x, z in H + H[:1]], .035, g)
        tube('edge', [(x * .985, s * .055, z * .985) for x, z in H + H[:1]], .045, g)
        for i in range(0, 40, 4):
            x, z = H[i]; ball('pearl', .04, g, (x * .82, s * .21, z * .82), seg=8)
    for i, (x, z, r) in enumerate(((0, .92, .13), (0, 1.16, .15), (0, 1.42, .15), (0, 1.68, .15))):
        torus('link', r, .042, g, (x, 0, z), (math.pi / 2, 0, 0 if i % 2 else math.pi / 2), 20, 8, (1, 1.15, 1))
    fit((-2.45, .2, -.25), (-.95, 2.85, .65), 'max')


@model('gas_mask')
def _():
    lea, br = surf('leather', (1.25, 1.1, .95), .85, .5), mat('brass', (.80, .50, .16), 1, .3, noise_s=6, tint=.35)
    lathe('hood', [(.0001, 1.0), (.30, .96), (.56, .78), (.68, .45), (.66, .10), (.56, -.25), (.40, -.48), (.30, -.55)][::-1], lea, 36, 180, lambda a: 1 + .10 * max(0, -math.sin(a)) ** 3)
    glass = mat('eye_glass', (.10, .42, .12), 0, .05, emit=(.05, .5, .08), emit_s=.5)
    for s in (-1, 1):
        n = now()
        lathe('rim', [(.17, 0), (.25, 0), (.25, .12), (.20, .15), (.17, .12)], br, 24, 40)
        ball('glass', .18, glass, (0, 0, .08), (1, 1, .45), 14)
        for i in range(6):
            ball('screw', .022, iron(), (.225 * math.cos(i * 1.047), .225 * math.sin(i * 1.047), .14), seg=6)
        put(now() - n, (s * .29, -.55, .32), (math.pi / 2, 0, s * .42))
    n = now()      # the snout with its filter
    lathe('snout', [(.24, 0), (.24, .16), (.20, .18), (.20, .22), (.28, .24), (.28, .52), (.24, .56), (.0001, .57)], br, 28, 35)
    for i in range(7):
        a = i * math.pi / 3
        ball('hole', .035, soot(), (.14 * math.cos(a) * (i < 6), .14 * math.sin(a) * (i < 6), .575), (1, 1, .4), 8)
    put(now() - n, (0, -.48, -.12), (math.pi / 2 + .25, 0, 0))
    for z, k in ((.70, 1.0), (.12, 1.04)):
        torus('strap', .62 * k, .045, surf('leather', (.7, .6, .5), .85, .6, tag='_d'), (0, .02, z), seg=36, scale=(1, 1, 1.4))
    curve('hose', [(.02, -.72, -.30), (.05, -.85, -.62), (.0, -.55, -.95), (.0, -.2, -1.15)], [.10, .10, .10, .10], iron(), 6, seg=12)
    for q in smooth_line([(.02, -.72, -.30), (.05, -.85, -.62), (.0, -.55, -.95), (.0, -.2, -1.15)], 5):
        torus('rib', .105, .025, iron(), q, (1.1 - (q.z + .3) * 1.2, 0, 0), 14, 6)
    box('canister', (-.34, -.42, -1.72), (.34, .16, -1.10), surf('scrap', (1.3, 1.2, 1.05), .8, .45, .3, .6), .05)
    for z in (-1.62, -1.22):
        box('cband', (-.36, -.44, z - .04), (.36, .18, z + .04), br, .02)
    fit((-.75, -1.40, -.8), (.75, 1.42, .8), 'max')


@model('hourglass')
def _():
    w, g = wood_flat(wood_m('w_brown', (4.6, 4.0, .95))), gold()
    for z in (-1, 1):
        lathe('disc', [(.56, z * .86 - .07), (.62, z * .86 - .04), (.62, z * .86 + .04), (.56, z * .86 + .07)], w, 32, 30)
        torus('disc_r', .62, .035, g, (0, 0, z * .86), seg=32)
        lathe('cap', [(.30, z * .74 - .05), (.33, z * .74 - .02), (.33, z * .74 + .02), (.30, z * .74 + .05)], g, 24, 30)
        ball('knob', .10, g, (0, 0, z * .97), (1, 1, .6), 10)
    for i in range(4):
        a = i * math.pi / 2 + .785
        c, s = .49 * math.cos(a), .49 * math.sin(a)
        curve('post', [(c, s, -.84), (c, s, -.45), (c, s, 0), (c, s, .45), (c, s, .84)], [.055, .04, .065, .04, .055], w, 5, seg=10)
        for z in (-.62, 0, .62):
            torus('pr', .062, .022, g, (c, s, z), seg=12, seg2=6)
    sand, glass = mat('sand', (1.0, .62, .16), 0, .25, noise_s=22, tint=.25, emit=(1, .5, .08), emit_s=.15), mat('glass', (.55, .75, .85), 0, .04, emit=(.3, .5, .6), emit_s=.12)
    R = lambda z: .045 + .33 * math.sin(min(1, abs(z) / .72) * math.pi * .62) ** 1.1
    Z = np.linspace(-.74, .74, 33)
    for a, b, m in ((0, 9, sand), (9, 16, glass), (16, 25, sand), (25, 32, glass)):
        lathe('bulb', [(R(z), z) for z in Z[a:b + 1]], m, 28, 180)
    fit((-.62, -1.0, -.62), (.62, 1.0, .62), 'max')


def boot(m, wings=True):
    curve('shaft', [(0, .34, 1.05), (0, .33, .55), (0, .30, -.05), (0, .16, -.45), (0, -.25, -.66), (0, -.68, -.76), (0, -.92, -.80)], [.37, .33, .27, .31, .30, .25, .13], m, 5, seg=22)
    ball('heel', .30, m, (0, .32, -.58), (1, .95, 1), 16)
    d = surf('leather', (.45, .36, .30), .9, .7, tag='_sole')
    curve('sole', [(0, .66, -.93), (0, .2, -.95), (0, -.5, -.95), (0, -1.02, -.90)], [.24, .27, .29, .12], d, 5, seg=12, flat=.28, nrm=(0, 0, 1))
    box('heelb', (-.24, .18, -1.08), (.24, .62, -.92), d, .03)
    if wings:
        g = gold()
        for z, r in ((.98, .375), (.10, .30)):
            torus('cuff', r, .05, g, (0, .33, z), seg=28)
        for s in (-1, 1):
            ball('hinge', .11, g, (s * .29, .34, .18), (.6, 1, 1), 12)


def wing(root, spine, n, L0, L1, a0, a1, w, m, cover, nrm, side=1, layers=3):
    """Feathers along a spine (x, z). a0..a1: their direction in degrees from the first to the last."""
    S = smooth_line([(x, 0, z) for x, z in spine], 8)
    R = Vector(root); N = Vector(nrm)
    X = Vector((side, 0, 0)) if abs(N.y) > .5 else Vector((0, 1, 0))
    P = lambda q, d: R + X * q.x + Vector((0, 0, q.z)) + N * d
    for lay in range(layers):
        k = (1, .62, .34)[lay]
        cnt = int(n * (1, 1.15, 1.3)[lay])
        for i in range(cnt):
            t = i / (cnt - 1)
            q = S[min(len(S) - 1, int(t * (len(S) - 1) + .5))]
            a = math.radians(a0 + (a1 - a0) * t)
            L = (L0 + (L1 - L0) * t ** .8) * k
            d = .05 * lay + .012 * (i % 2)
            e = Vector((q.x + L * math.cos(a), 0, q.z + L * math.sin(a)))
            for s in (-1, 1) if lay else (1,):
                leaf(P(q, s * d), P(e, s * (d * .4 + .03 * (1 - t))), w * (1, .9, .75)[lay], m, N * s, .03, .22)
    curve('spine', [P(q, 0) for q in S[::4] + S[-1:]], [cover * (1 - .55 * i / max(1, len(S[::4]))) for i in range(len(S[::4] + S[-1:]))], m, 3, seg=10)


def white_feather():
    return mat('wfeather', (.86, .88, .93), 0, .45, noise_s=7, tint=.12)


@model('boot_wings')
def _():
    boot(surf('leather', (1.5, 1.2, .85), .75, .45))
    for s in (-1, 1):
        n = now()
        wing((0, 0, 0), [(0, 0), (.18, .32), (.45, .62), (.78, .85)], 8, .35, .95, 8, 38, .085, white_feather(), .07, (0, 1, 0))
        put(now() - n, (s * .33, .36, .18), (0, 0, math.pi / 2 - s * .16))
    fit((-.55, -.95, -1.05), (.55, 1.15, .95), 'max')


def big_wing(side):
    wing((0, 0, 0), [(.04, 2.35), (.26, 3.0), (.70, 3.42), (1.18, 3.40)], 11, .75, 2.0, -96, -66, .115, white_feather(), .13, (0, 1, 0), side)
    g = gold()
    torus('clasp', .13, .05, g, (side * .08, 0, 2.38), (math.pi / 2, 0, 0), 18)


@model('wing_a')
def _():      # game x 0..1.6 is Blender x -1.6..0
    big_wing(-1)
    fit((-.08, 1.2, -.16), (1.72, 3.75, .2), 'max')


@model('wing_b')
def _():
    big_wing(1)
    fit((-1.72, 1.2, -.16), (.08, 3.75, .2), 'max')


@model('xray_glasses')
def _():
    br = mat('brass', (.80, .50, .16), 1, .3, noise_s=6, tint=.35)
    lens = mat('xlens', (.10, .85, .12), 0, .06, emit=(.05, .9, .08), emit_s=.9)
    dark = mat('xswirl', (.01, .16, .02), 0, .2, emit=(.0, .2, .02), emit_s=.3)
    for s in (-1, 1):
        n = now()
        lathe('rim', [(.34, -.10), (.44, -.10), (.47, .0), (.44, .12), (.38, .14), (.34, .10)], br, 32, 40)
        ball('lens', .36, lens, (0, 0, .03), (1, 1, .32), 20)
        tube('swirl', [(.29 * k / 40 * math.cos(k * .42), .29 * k / 40 * math.sin(k * .42), .152 - .07 * (k / 40) ** 2) for k in range(41)], .018, dark)
        for i in range(8):
            ball('screw', .032, iron(), (.415 * math.cos(i * .785), .415 * math.sin(i * .785), .125), seg=6)
        put(now() - n, (s * .56, -1.08, 0), (math.pi / 2, 0, 0))
        curve('temple', [(s * 1.02, -1.02, .06), (s * 1.08, -.4, .08), (s * 1.06, .5, .06), (s * 1.0, .95, -.10), (s * .98, 1.15, -.32)], [.06, .05, .05, .06, .05], surf('leather', (1.1, .95, .85), 1.0, .5), 6, seg=8)
        ball('hinge', .09, br, (s * 1.03, -1.02, .05), seg=10)
    curve('bridge', [(-.16, -1.08, .06), (0, -1.10, .16), (.16, -1.08, .06)], [.05, .06, .05], br, 5, seg=10)
    fit((-1.16, .98, -1.22), (1.16, 1.97, 1.22), 'all')


@model('arrow_reflect')
def _():
    s, g = silver(), gold()
    b = mat('beam', (.35, .75, 1.0), .3, .12, emit=(.15, .55, 1.0), emit_s=.9)
    z = [(0, 0, -1.25), (0, 0, -.72), (.42, 0, -.36), (-.26, 0, .16), (.10, 0, .52), (.10, 0, .95)]
    tube('shaft', z, .062, s, 10); tube('beam', [(x, -.05, q) for x, _, q in z], .026, b); tube('beam2', [(x, .05, q) for x, _, q in z], .026, b)
    for x, _, q in z[1:-1]:
        ball('joint', .095, g, (x, 0, q), seg=12)
    move(plate('head', [(0, .55), (.27, -.10), (.09, -.02), (.06, -.14), (-.06, -.14), (-.09, -.02), (-.27, -.10)], .11, s, .045), (.10, 0, .98))
    for k in range(3):
        a = k * 2.094 + 1.57
        for i in range(5):
            r = Vector((math.cos(a), math.sin(a), 0))
            leaf(Vector((0, 0, -1.30 + i * .10)) + r * .04, Vector((0, 0, -1.50 + i * .10)) + r * .24, .055, g, r.cross(Vector((0, 0, 1))), 0, .3)
    fit((-.55, -1.55, -.3), (.6, 1.55, .3), 'max')


def heater(k=1.0):
    q = [(-.72, 1.02), (-.36, .93), (0, 1.0), (.36, .93), (.72, 1.02), (.74, .45), (.66, -.05), (.44, -.56), (0, -1.12), (-.44, -.56), (-.66, -.05), (-.74, .45)]
    return [(x * k, z * k) for x, z in q]


@model('shield_light')
def _():
    g = gold()
    plate('body', heater(.97), .14, mat('enamel', (.86, .80, .62), .3, .2, noise_s=3, tint=.12), .03)
    plate('field', heater(.80), .20, mat('sky', (.05, .16, .60), .2, .15, noise_s=4, tint=.45), .03)
    for y in (-.06, .06):
        tube('rim', [(x, y, z) for x, z in heater(.97) + heater(.97)[:1]], .062, g)
        tube('rim2', [(x, y * 1.5, z) for x, z in heater(.80) + heater(.80)[:1]], .030, g)
    for x, z in heater(.90)[::1]:
        ball('stud', .042, g, (x, -.085, z), seg=8)
    n = now(); medallion(2, .50, .12); put(now() - n, (0, -.05, 0), s=(1, 1.3, 1))
    fit((-.77, .42, -.3), (.79, 2.72, .16), 'max')


@model('shield_fire')
def _():
    lathe_ = lathe('body', [(.0001, .24), (.40, .21), (.74, .12), (.92, .02), (.96, -.06), (.90, -.10), (.0001, -.06)][::-1], trim(gold()), 48, 50)
    torus('rim', .94, .065, gold(), (0, 0, -.02), seg=48)
    for i in range(16):
        a = i * math.pi / 8
        ball('stud', .05, gold(), (.80 * math.cos(a), .80 * math.sin(a), .10), seg=8)
    put(now(), rot=(math.pi / 2, 0, 0))
    n = now(); medallion(0, .58, 0); put(now() - n, (0, -.17, 0))
    fit((-3.62, -1.0, -.18), (-1.68, 1.0, .28), 'max')


@model('shield_mirror')
def _():
    o = [(-.68, 1.12), (0, .62), (.68, 1.12), (.68, -.62), (0, -1.12), (-.68, -.62)]
    w = wood_flat(wood_m('w_brown', (4.6, 4.0, .95)))
    plate('wood', o, .20, w, .03)
    mi = surf('crystal', (1.1, 1.05, 1.1), .5, .05, .3, .4, gray=.55, tag='_mirror')
    plate('mirror', [(x * .66, z * .70 - .03) for x, z in o], .28, mi, .05)
    for y in (-.10, .10):
        tube('rim', [(x, y, z) for x, z in o + o[:1]], .065, iron())
        tube('mrim', [(x * .68, y * 1.35, z * .72 - .03) for x, z in o + o[:1]], .035, silver())
        studs([(x * .84, y * 1.15, z * .85) for x, z in o] + [(s * .57, y * 1.15, z) for s in (-1, 1) for z in (.55, .1, -.3)], silver(), .055)
    fit((-.72, -1.18, -.22), (.72, 1.2, .24), 'max')


def dart(m, head, fl, L=1.0):
    """An arrow along -z of the game (Blender +y), its tail at the origin."""
    tube('shaft', [(0, 0, 0), (0, L * .8, 0)], .045, m, 10)
    sweep('head', [(0, L * .74, 0), (0, L * .80, 0), (0, L * 1.05, 0)], [.05, .15, .004], head, 8, .45, (0, 0, 1), 25)
    for k in range(3):
        a = k * 2.094 + 1.57
        r = Vector((math.cos(a), 0, math.sin(a)))
        for i in range(4):
            leaf(Vector((0, .02 + i * .07, 0)) + r * .03, Vector((0, -.10 + i * .07, 0)) + r * .17, .04, fl, r.cross(Vector((0, 1, 0))), 0, .35)


def fan(n, spread):
    g = gold()
    fl = mat('fletch', (.75, .05, .03), 0, .5, noise_s=9, tint=.3)
    for i in range(n):
        t = 0 if n == 1 else (i / (n - 1) - .5) * 2
        b = now()
        dart(wood_flat(wood_m('w_brown', (4.6, 4.0, .95))), steel(), fl, 2.05 - .18 * abs(t))
        put(now() - b, (0, 0, .012 * i), (0, 0, -t * spread))
    b = now()
    medallion(1, .33, 0)
    put(now() - b, (0, .62, 0), (math.pi / 2, 0, 0))
    torus('clasp', .30, .06, g, (0, .62, 0), seg=28)


@model('arrows_three')
def _():
    fan(3, .55)
    fit((-1.25, -.27, -1.57), (1.25, .30, .74), 'max')


@model('arrows_five')
def _():
    fan(5, .95)
    fit((-1.3, -.27, -1.32), (1.3, .30, 1.0), 'max')


@model('invul_gold')
def _():
    t, g = trim(gold()), gold()
    o = lathe('gem', [(.0001, -1.35), (1.18, 0), (.0001, 1.35)], t, 4, 20)
    c = [Vector((1.18 * math.cos(i * math.pi / 2), 1.18 * math.sin(i * math.pi / 2), 0)) for i in range(4)]
    P = [Vector((0, 0, -1.35)), Vector((0, 0, 1.35))]
    for i in range(4):
        for q in (c[(i + 1) % 4], P[0], P[1]):
            tube('edge', [c[i], q], .055, g)
    for q in c + P:
        ball('cap', .13, g, q, seg=12)
    for i in range(4):
        for z in (-1, 1):
            m = (c[i] + c[(i + 1) % 4] + P[(z + 1) // 2]) / 3
            gem(random.Random(i), list(GEMS)[(i * 2 + (z > 0)) % 4], m * 1.0, .17)
    fit((-1.3, .08, -1.3), (1.3, 3.15, 1.3), 'max')


@model('invul_silver')
def _():
    s, t = silver(), trim(silver())
    box('cube', (-.60, -.60, -.60), (.60, .60, .60), t, .03)
    e = .62
    for a in (-e, e):
        for b in (-e, e):
            tube('e', [(-e, a, b), (e, a, b)], .075, s); tube('e', [(a, -e, b), (a, e, b)], .075, s); tube('e', [(a, b, -e), (a, b, e)], .075, s)
            for c in (-e, e):
                ball('c', .12, s, (a, b, c), seg=12)
    for ax in range(6):
        n = now()
        torus('ring', .30, .05, s, (0, 0, .62), seg=28)
        gem(random.Random(1), 'blue' if 'blue' in GEMS else list(GEMS)[2], (0, 0, .62), .23, (0, 0, .4))
        put(now() - n, rot=[(0, 0, 0), (math.pi, 0, 0), (math.pi / 2, 0, 0), (-math.pi / 2, 0, 0), (0, math.pi / 2, 0), (0, -math.pi / 2, 0)][ax])
    fit((-.72, -.72, -.72), (.72, .72, .72), 'max')


def crystal_mat(name, c):
    return mat('cry_' + name, tuple(1.7 * q + .03 for q in c), 0, .06, 's_crystal', .9, .9, emit=tuple(c), emit_s=.07, gray=1)


def shard(m, L0, L1, r, loc=(0, 0, 0), rot=(0, 0, 0), seg=6, turn=.3):
    o = lathe('shard', [(.0001, -L0), (r * .55, -L0 * .62), (r, 0), (r * .92, L1 * .45), (.0001, L1)], m, seg, 15, lambda a: 1 + .10 * math.sin(3 * a + turn))
    return move(o, loc, rot)


@model('crystal_blue')
def _():
    m = crystal_mat('ice', (.22, .50, 1.0))
    shard(m, 2.2, 1.0, .62)
    for i in range(5):
        a = i * 1.257
        shard(m, .75, .55, .20, (.42 * math.cos(a), .42 * math.sin(a), .55), (.45 * math.sin(a), -.45 * math.cos(a) * -1, 0), 5)
    torus('band', .60, .06, silver(), (0, 0, .10), seg=30)
    fit((-.75, .45, -.75), (.75, 3.95, .75), 'max')


CRYSTAL = {'black': (.10, .08, .14), 'blue': (.05, .20, 1.0), 'green': (.05, .75, .12), 'orange': (1.0, .32, .02), 'purple': (.48, .06, .90), 'red': (.95, .03, .04), 'white': (.85, .90, 1.0), 'yellow': (1.0, .75, .05)}


def realm_crystal(n):
    m = crystal_mat(n, CRYSTAL[n])
    shard(m, 1.45, 1.55, .40, turn=.6)
    for i in range(6):
        a = i * 1.047 + .3
        shard(m, .42, .42 + .1 * (i % 2), .13, (.33 * math.cos(a), .33 * math.sin(a), -.05 + .16 * (i % 3)), (-.5 * math.sin(a), .5 * math.cos(a), 0), 5)
    for z in (-.42, .52):
        torus('band', .385 if z < 0 else .40, .042, gold(), (0, 0, z), seg=28)
    fit((-.52, 1.05, -.52), (.52, 4.2, .52), 'max')


for _n in CRYSTAL:
    model('gem_' + _n)(lambda n=_n: realm_crystal(n))


@model('potion_grow')
def _():
    g = gold()
    lathe('glass', [(.0001, 0), (.80, .02), (1.12, .22), (1.22, .55), (1.02, .92), (.95, 1.0), (1.02, 1.10), (.90, 1.42), (.52, 1.66), (.36, 1.74), (.36, 1.98)], liquid('growth', (.42, .02, .22), (1.0, .30, .62), .5), 40, 60)
    torus('waist', .97, .07, g, (0, 0, 1.0), seg=40); torus('neck', .38, .06, g, (0, 0, 1.74), seg=28); torus('foot', .84, .06, g, (0, 0, .05), seg=40)
    lathe('cork', [(.30, 1.92), (.36, 2.02), (.40, 2.36), (.34, 2.45)], cork(), 20)
    for i in range(4):      # an arrow up: it makes you grow
        a = i * math.pi / 2
        o = plate('up', [(0, .30), (.22, .02), (.09, .02), (.09, -.26), (-.09, -.26), (-.09, .02), (-.22, .02)], .10, g, .02)
        move(o, (1.20 * math.sin(a), -1.20 * math.cos(a), .56), (0, 0, a))
    fit((-1.3, 0, -1.3), (1.3, 2.62, 1.3), 'max')


@model('potion_shrink')
def _():
    g = gold()
    p = smooth_line([(.62, 0, 0), (.78, 0, .35), (1.10, 0, 1.1), (1.12, 0, 1.75), (.82, 0, 2.35), (.46, 0, 2.70), (.42, 0, 2.95)], 5)
    o = lathe('glass', [(.0001, 0)] + [(q.x, q.z) for q in p], liquid('shrinking', (.55, .16, .0), (1.0, .60, .12), .5), 48, 60, lambda a: 1 + .13 * math.cos(6 * a))
    for v in o.data.vertices:
        a = v.co.z * .85
        x, y = v.co.x, v.co.y
        v.co.x, v.co.y = x * math.cos(a) - y * math.sin(a), x * math.sin(a) + y * math.cos(a)
    for k in range(3):      # gold wound round it
        L = []
        for q in p:
            a = q.z * .85 + k * 2.094 + math.pi / 6
            L.append((q.x * .93 * math.cos(a), q.x * .93 * math.sin(a), q.z))
        tube('wind', L, .045, g)
    torus('foot', .64, .07, g, (0, 0, .05), seg=36); torus('neck', .46, .07, g, (0, 0, 2.80), seg=28)
    lathe('cork', [(.30, 2.85), (.36, 2.96), (.42, 3.30), (.36, 3.42)], mat('cork2', (.24, .06, .28), 0, .7, noise_s=14, tint=.4), 20)
    fit((-1.22, 0, -1.22), (1.22, 3.5, 1.22), 'max')


@model('crossbow')
def _():      # points to +z of the game (Blender -y)
    w, g, s = wood_flat(wood_m('w_brown', (4.6, 4.0, .95))), gold(), steel()
    curve('stock', [(0, 1.9, -.55), (0, 1.35, -.30), (0, .55, -.05), (0, -.3, .0), (0, -1.1, .0)], [.30, .22, .20, .20, .16], w, 6, seg=12, flat=.62, nrm=(1, 0, 0), smooth=60)
    box('groove', (-.10, -1.15, .13), (.10, .75, .22), g, .02)
    for sgn in (-1, 1):
        curve('limb', [(0, -1.02, .10), (sgn * .8, -1.0, .10), (sgn * 1.6, -.62, .12), (sgn * 2.1, .02, .14)], [.17, .15, .11, .05], s, 7, seg=10, flat=.6, nrm=(0, 1, 0))
        tube('string', [(sgn * 2.07, .0, .15), (0, .55, .24)], .022, surf('bone'))
        ball('nock', .08, g, (sgn * 2.08, .0, .14), seg=10)
    torus('stirrup', .26, .045, iron(), (0, -1.38, .02), (0, 0, 0), 24)
    box('lash', (-.19, -1.12, -.18), (.19, -.86, .27), surf('leather', (1.1, .95, .85), 1.0, .5), .04)
    curve('trigger', [(0, .62, -.18), (0, .78, -.42), (0, 1.02, -.52)], [.045, .04, .03], iron(), 4, seg=8)
    box('nut', (-.09, .50, .18), (.09, .68, .34), iron(), .03)
    n = now(); dart(w, steel(), mat('fletch_y', (.95, .65, .05), 0, .45, noise_s=9, tint=.25), 2.6); put(now() - n, (0, .72, .28), (0, 0, math.pi))
    fit((-2.2, .95, -2.4), (2.2, 2.75, 2.7), 'max')


def cut_gem(name, r0, r1, z0, z1, m):
    lathe('gem', [(r0 * .92, z0), (r0, z0 + .02), (r1, z1 - .04), (r1 * .94, z1)], m, 4, 15)
    for z, r in ((z0 + .02, r0), (z1 - .04, r1)):
        c = [(r * math.cos(i * math.pi / 2), r * math.sin(i * math.pi / 2), z) for i in range(5)]
        tube('bez', c, .035, gold())
        for q in c[:4]:
            ball('b', .055, gold(), q, seg=8)
    put(now(), rot=(0, 0, math.pi / 4))


def jewel_mat(n, c):
    return mat('jw_' + n, c, 0, .05, noise_s=2.5, tint=.35, emit=c, emit_s=.06)


@model('turbo_red', 256)
def _():
    k = 1.52
    cut_gem('r', .70 * k * .98, 1.08 * k, .2, .8, jewel_mat('red', (.80, .015, .015)))
    g = gold()
    box('t1', (-.55, .30, .79), (.55, .55, .87), g, .03); box('t2', (-.14, -.62, .79), (.14, .42, .87), g, .03)


@model('turbo_yellow', 256)
def _():
    k = 1.52
    cut_gem('y', .35 * k, .68 * k, -.2, .2, jewel_mat('yellow', (1.0, .62, .03)))


@model('turbo_green', 256)
def _():
    cut_gem('g', .05, .52, .82, 1.34, jewel_mat('green', (.04, .62, .06)))


@model('scroll')
def _():
    w, g = wood_flat(wood_m('w_brown', (4.6, 4.0, .95))), gold()
    p = smooth_line([(0, -.22, .92), (0, -.02, .98), (0, .06, .78), (0, -.10, .35), (0, -.02, -.10), (0, .30, -.45), (0, .48, -.72), (0, .38, -.92), (0, .24, -.86)], 6)
    m = surf('parch', (1.25, 1.2, 1.1), 1, .7, bump=.25, uv=True)
    n = len(p); L = [0]
    for a, b in zip(p, p[1:]):
        L.append(L[-1] + (b - a).length)
    v, f, uv = [], [], []
    X = (-.72, -.36, 0, .36, .72)
    for s in (-.012, .012):
        for i, q in enumerate(p):
            t = (p[min(i + 1, n - 1)] - p[max(i - 1, 0)]).normalized(); nn = Vector((0, -t.z, t.y))
            v += [(x, q.y + nn.y * s, q.z + nn.z * s) for x in X]
    for s in range(2):
        for i in range(n - 1):
            for k in range(4):
                a = s * n * 5 + i * 5 + k
                f.append((a, a + 1, a + 6, a + 5) if s else (a + 5, a + 6, a + 1, a))
    me = bpy.data.meshes.new('sheet'); me.from_pydata(v, [], f)
    lay = me.uv_layers.new(name='src')
    for lp in me.loops:
        q = lp.vertex_index % (n * 5); lay.data[lp.index].uv = (X[q % 5] / 1.5 + .5, 1 - L[q // 5] / L[-1])
    add(me, 'sheet', m, 180)
    for y, z in ((-.12, .88), (.36, -.84)):
        tube('rod', [(-.86, y, z), (.86, y, z)], .085, w, 12)
        for s in (-1, 1):
            ball('knob', .15, g, (s * .92, y, z), seg=14); torus('kr', .10, .035, g, (s * .78, y, z), (0, math.pi / 2, 0), 18)
        lathe_ = tube('roll', [(-.72, y, z), (.72, y, z)], .115, surf('parch', (1.1, 1.05, .95), .5, .7, tag='_r'), 12)
    fit((-.98, -1.12, -.8), (.98, 1.12, .3), 'max')


# ---------------------------------------------------------------- things that move: every piece is a bone of its own

MOTION = {}


def bone_id(obs, i):
    for o in obs:
        o['bone'] = i


def motion(name, frames):
    """frames: per picture, per bone a 4 x 4 matrix in Blender axes."""
    MOTION[name] = frames


def pieces(ob, key, thick=0.0, first=0):
    """Cuts a mesh into pieces by a key per face; each becomes an object with a number of its own. Returns how many there are now."""
    me = ob.data
    keys = [key(p) for p in me.polygons]
    ids = {k: i for i, k in enumerate(sorted(set(keys)))}
    for k, i in ids.items():
        m2 = me.copy()
        bm = bmesh.new(); bm.from_mesh(m2); bm.faces.ensure_lookup_table()
        bmesh.ops.delete(bm, geom=[f for f, q in zip(bm.faces, keys) if q != k], context='FACES')
        bm.to_mesh(m2); bm.free()
        o = bpy.data.objects.new('piece', m2); bpy.context.scene.collection.objects.link(o)
        o.matrix_world = ob.matrix_world.copy(); o['smooth'], o['bone'] = ob.get('smooth', 40), first + i
        if thick:
            s = o.modifiers.new('s', 'SOLIDIFY'); s.thickness, s.offset = thick, -1
    bpy.data.objects.remove(ob)
    return first + len(ids)


def fall(name, nf, count, seed, spread=(1.4, 3.7), up=(.16, .36), rest=.9):
    """The pieces fly apart, turn, come down flat and stay. Worked out from their shapes, the same every time."""
    bpy.context.view_layer.update()
    dg = bpy.context.evaluated_depsgraph_get()
    r = random.Random(seed)
    P = {}
    for o in bpy.context.scene.objects:
        b = o.get('bone')
        if b is None:
            continue
        e = o.evaluated_get(dg); me = e.to_mesh()
        P.setdefault(b, []).extend(e.matrix_world @ v.co for v in me.vertices); e.to_mesh_clear()
    G = .055 * (24 / max(nf, 24)) ** 2
    U = 24 / max(nf, 24)
    fr = [[None] * count for _ in range(nf)]
    for b in range(count):
        a = np.array([tuple(q) for q in P[b]]); c = a.mean(0)
        w, ax = np.linalg.eigh(np.cov((a - c).T) + np.eye(3) * 1e-9)      # thinnest side first
        n = Vector(ax[:, 0]); n = n if n.dot(Vector((c[0], c[1], .2))) >= 0 else -n
        up_ = Vector((r.uniform(-.13, .13), r.uniform(-.13, .13), 1)).normalized()
        q = Matrix.Rotation(r.uniform(-.7, .7), 3, 'Z').to_quaternion() @ n.rotation_difference(up_)
        axis, ang = q.to_axis_angle(); ang += 2 * math.pi * r.choice((0, 1, 1, -1))
        R1 = np.array(q.to_matrix())
        low = -((a - c) @ R1.T)[:, 2].min() + .015
        out = Vector((c[0], c[1], 0)); out = out.normalized() if out.length > .15 else Vector((r.uniform(-1, 1), r.uniform(-1, 1), 0)).normalized()
        out = Matrix.Rotation(r.uniform(-.35, .35), 3, 'Z') @ out
        D = r.uniform(*spread); v = r.uniform(*up) * U
        T = max(3.0, (v + math.sqrt(v * v + 2 * G * max(.05, c[2] - low))) / G)
        for f in range(nf):
            t = min(f / T, 1)
            z = c[2] + v * f - G * f * f / 2 if f < T else low
            d = D * (rest * t if t < 1 else rest + (1 - rest) * (1 - math.exp(-(f - T) / 2.5)))
            M = Matrix.Translation((c[0] + out.x * d, c[1] + out.y * d, z)) @ Matrix.Rotation(ang * t ** .85, 4, axis) @ Matrix.Translation([-x for x in c])
            fr[f][b] = M
    motion(name, fr)


def break_barrel(name, wood, dark=None):
    H = 2.73
    staves(.02, H - .02, 1.0, 1.21, wood)
    b = [o for o in now() if o.name.startswith('staves')][0]
    r = random.Random(7); cut = [r.randint(3, 5) for _ in range(14)]
    n = pieces(b, lambda p: (p.index // 32) * 2 + ((p.index % 32) // 4 >= cut[p.index // 32] + (p.index % 4) % 2), .085)
    for t in (.09, .30, .70, .91):
        z, rr, w = t * H, barrel_r(t), .11
        h = lathe('hoop', [(rr - .02, z - w), (rr + .035, z - w + .02), (rr + .035, z + w - .02), (rr - .02, z + w)], iron(), 32, 30)
        bm = bmesh.new(); bm.from_mesh(h.data); bmesh.ops.delete(bm, geom=[q for q in bm.faces if len(q.verts) > 4], context='FACES'); bm.to_mesh(h.data); bm.free()
        n = pieces(h, lambda p, t=t: int((math.atan2(p.center.y, p.center.x) + math.pi + t * 9) % (2 * math.pi) // math.pi), .03, n)
    for z in (H - .16, .1):
        lid = lathe('lid', [(.0001, z - .03), (.93, z - .03), (.93, z + .03), (.0001, z + .031)], wood_flat(wood), 24, 30)
        n = pieces(lid, lambda p: int((p.center.x + 1.0) // .52), 0, n)
    fall(name, 24, n, 11)


for _n, _w, _c in (('break_barrel', 'w_brown', (4.6, 4.0, .95)), ('break_barrel_red', 'w_red', (5.2, .40, .20)), ('break_barrel_green', 'w_green', (1.1, 4.6, .4))):
    model(_n)(lambda n=_n, w=_w, c=_c: break_barrel(n, wood_m(w, c)))


# ---------------------------------------------------------------- the desert: jars and chests

JARS = {
    'jar_clay': ([(.52, 0), (.62, .10), (.78, .70), (.90, 1.45), (.82, 1.85), (.55, 2.12), (.50, 2.26), (.66, 2.50), (.70, 2.59)], 25),
    'jar_red': ([(.62, 0), (.80, .10), (1.18, .55), (1.44, 1.08), (1.30, 1.42), (1.00, 1.66), (.96, 1.80), (1.12, 2.16), (1.20, 2.27)], 31),
    'jar_green': ([(.58, 0), (.66, .08), (.80, .70), (.91, 1.35), (.86, 1.75), (.62, 1.98), (.60, 2.10), (.74, 2.33), (.80, 2.41)], 32)}


def jar_mats(n):
    if n == 'jar_clay':
        return surf('clay', (1.25, 1.15, 1.0), 1, .65, bump=.5, uv=True), 3
    c = ((1.75, .42, .25), 1) if n == 'jar_red' else ((.42, 1.35, .40), 1)
    return surf('frieze', c[0], 1, .35, bump=.4, uv=True, gray=.35, tag=n), 4


def jar_body(n, m, rep):
    p, _ = JARS[n]
    L = smooth_line([(r, 0, z) for r, z in p], 3)
    H = p[-1][1]
    o = lathe('jar', [(q.x, q.z) for q in L], m, 40, 60)
    me = o.data      # no lid over its mouth
    bm = bmesh.new(); bm.from_mesh(me); bm.faces.ensure_lookup_table(); bmesh.ops.delete(bm, geom=[bm.faces[-1]], context='FACES'); bm.to_mesh(me); bm.free()
    wrap(o, rep, 0, H, 0, 2 if n == 'jar_clay' else 1.5)
    return o


def jar(n):
    m, rep = jar_mats(n)
    p, _ = JARS[n]; H = p[-1][1]; g = gold()
    o = jar_body(n, m, rep)
    s = o.modifiers.new('s', 'SOLIDIFY'); s.thickness, s.offset = .08, -1
    lathe('dark', [(.0001, H - .42), (p[-3][0] * .96, H - .40)], soot(), 28, 60)
    rm = surf('clay', (.95, .75, .6), .8, .7, tag='_rim') if n == 'jar_clay' else trim(g)
    torus('lip', p[-1][0], .065, rm, (0, 0, H - .03), seg=40)
    torus('neck', p[-3][0] + .02, .055, rm, (0, 0, p[-3][1]), seg=40)
    torus('foot', p[0][0] + .02, .05, rm, (0, 0, .05), seg=40)
    if n == 'jar_clay':
        for k in (-1, 1):
            curve('handle', [(k * .56, 0, 2.30), (k * 1.02, 0, 2.38), (k * 1.17, 0, 1.98), (k * .84, 0, 1.60)], [.07, .075, .07, .08], rm, 6, seg=10)
    for a in (0, math.pi):
        if n == 'jar_red':      # the fire sign of the explosive barrels, the skull of the poisoned ones
            b = now(); medallion(0, .46, 0); put(now() - b, (1.32 * math.sin(a), -1.32 * math.cos(a), .98), (.18, 0, a))
        elif n == 'jar_green':
            skull((.88 * math.sin(a), -.88 * math.cos(a), 1.22), 1.05, (0, 0, a), surf('bone', (1.2, 1.15, 1.0), .7, .55), soot())
    if n == 'jar_red':
        tube('fuse', [(0, 0, H - .4), (.10, 0, H - .05), (.34, -.05, H + .06)], .055, mat('rope', (.75, .55, .25), 0, .8, noise_s=40, tint=.4))
        lathe('powder', [(.0001, H - .22), (.94, H - .30)], mat('powder', (.06, .05, .05), 0, .9, noise_s=30, tint=.5), 28, 60)
    if n == 'jar_green':
        lathe('pool', [(.0001, H - .14), (.71, H - .15)], mat('slime', (.14, .75, .03), 0, .12, emit=(.10, .7, .01), emit_s=.35), 28, 60)


def jar_break(n):
    m, rep = jar_mats(n)
    o = jar_body(n, m, rep)
    r = random.Random(3)
    c = [q.center.copy() for q in r.sample(list(o.data.polygons), 34)]
    k = pieces(o, lambda p: min(range(34), key=lambda i: (p.center - c[i]).length), .10)
    fall('break_' + n, JARS[n][1], k, 5, (.9, 3.0), (.10, .28))


for _n in JARS:
    model(_n)(lambda n=_n: jar(n))
    model('break_' + _n)(lambda n=_n: jar_break(n))


def desert_wall(name, w, h, m, y, z0, rep):
    """A painted panel: x -w..w, standing at y, the painting `rep` times along it."""
    me = bpy.data.meshes.new(name)
    me.from_pydata([(-w, y, z0), (w, y, z0), (w, y, z0 + h), (-w, y, z0 + h)], [], [(0, 1, 2, 3)])
    lay = me.uv_layers.new(name='src')
    for li, q in zip(range(4), ((0, 0), (rep, 0), (rep, 1), (0, 1))):
        lay.data[li].uv = q
    return add(me, name, m, 20)


def desert_mats(silver_):
    g = silver() if silver_ else gold()
    fr = surf('frieze', (1.25, 1.35, 1.5) if silver_ else (1.35, 1.25, 1.1), 1, .4, bump=.5, uv=True, gray=.45 if silver_ else 0, tag='_s' if silver_ else '_g')
    hi = surf('hiero', (1.3, 1.4, 1.6) if silver_ else (1.4, 1.25, 1.0), .8, .3, .45, .8, gray=1 if silver_ else 0, tag='_s' if silver_ else '_g')
    return g, fr, hi, mat('lapis', (.03, .10, .42), .1, .15, noise_s=9, tint=.4)


def desert_bottom(silver_=False, fill=None):
    """x -1.79..1.79, y (game) -.89..0.89, z -.89..0.89, open at the top."""
    g, fr, hi, la = desert_mats(silver_)
    X, Y, Z = 1.74, .84, .89
    for s in (-1, 1):
        lo, hi_ = sorted((s * Y, s * (Y - .10)))
        box('side', (-X, lo, -Z), (X, hi_, Z - .04), la, .01)
        lo, hi_ = sorted((s * X, s * (X - .10)))
        box('end', (lo, -Y, -Z), (hi_, Y, Z - .04), la, .01)
        n = now(); desert_wall('panel', X - .14, 1.22, fr, -Y - .008, -.61, 3); put(now() - n, rot=(0, 0, 0 if s < 0 else math.pi))
        n = now(); desert_wall('panel', Y - .14, 1.22, fr, -X - .008, -.61, 1.4); put(now() - n, rot=(0, 0, s * math.pi / 2))
    box('floor', (-X, -Y, -Z), (X, Y, -Z + .1), la, 0)
    for z0, z1, e in ((-.89, -.62, .05), (.60, .89, .05)):      # carved bands
        for s in (-1, 1):
            lo, h_ = sorted((s * (Y + e), s * (Y - .08))); box('band', (-X - e, lo, z0), (X + e, h_, z1), hi, .02)
            lo, h_ = sorted((s * (X + e), s * (X - .08))); box('band', (lo, -Y - e, z0), (h_, Y + e, z1), hi, .02)
    for x in (-1, 1):
        for y in (-1, 1):
            tube('col', [(x * (X + .01), y * (Y + .01), -.62), (x * (X + .01), y * (Y + .01), .62)], .10, g, 12)
            for z in (-.55, -.2, .15, .5):
                torus('cr', .105, .028, la, (x * (X + .01), y * (Y + .01), z), seg=14, seg2=6)
    n = now()      # a winged scarab as its lock
    ball('scarab', .20, la, (0, 0, 0), (.85, .45, 1.1), 16); ball('head', .09, g, (0, -.02, .24), (1.2, .6, .8), 10); ball('sun', .11, mat('sun', (.85, .10, .03), 0, .15), (0, -.02, .40), (1, .5, 1), 12)
    torus('sunr', .115, .025, g, (0, -.02, .40), (math.pi / 2, 0, 0), 18, 6)
    for s in (-1, 1):
        for i in range(6):
            a = math.radians(-8 + i * 13)
            leaf((s * .14, 0, .0), (s * (.14 + (.62 - .05 * i) * math.cos(a)), -.01 * i, (.62 - .05 * i) * math.sin(a)), .055, g if i % 2 else la, (0, -1, 0), .02, .35)
    put(now() - n, (0, -Y - .08, -.05))
    if fill:
        n = now()
        chest_fill(fill)
        put(now() - n, (0, Y * .98, .86), s=(1.62 / 1.44, .78 / 1.09, .75))


def desert_lid(silver_=False, x0=0.0):
    """Hinge at the origin, z (game) 0..1.79, a low vault .40 high."""
    g, fr, hi, la = desert_mats(silver_)
    n0 = now()
    X, D, H = 1.79, 1.79, .40
    N = 12
    A = [(-D / 2 + D / 2 * math.cos(math.pi * i / N), H * math.sin(math.pi * i / N) ** .7) for i in range(N + 1)]
    def vault(xa, xb, grow, m, rep, uvv=2):
        v = [(x, y + (y + D / 2) / (D / 2) * grow, z + (grow if 0 < i < N else 0)) for x in (xa, xb) for i, (y, z) in enumerate(A)]
        k = N + 1
        me = bpy.data.meshes.new('vault'); me.from_pydata(v, [], [(i, i + 1, k + i + 1, k + i) for i in range(N)] + [tuple(range(k)), tuple(range(k, 2 * k))[::-1]])
        bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bm.to_mesh(me); bm.free()
        lay = me.uv_layers.new(name='src')
        for lp in me.loops:
            i = lp.vertex_index
            lay.data[lp.index].uv = ((i // k) * rep, (i % k) / N * uvv)
        return add(me, 'vault', m, 45)
    vault(-X + .05, X - .05, 0, fr, 3)
    box('under', (-X + .05, -D + .03, .0), (X - .05, -.03, .03), la, 0)
    for xa, xb in ((-X, -X + .20), (X - .20, X), (-.62, -.46), (.46, .62)):
        vault(xa, xb, .035, hi if abs(xa) > 1 or abs(xb) > 1 else g, .12)
    for y in (-D, -.02):
        box('edge', (-X, y - .03, .0), (X, y + .05, .11), hi, .02)
    studs([(x, -D - .03, .055) for x in (-1.6, -1.2, -.8, -.4, 0, .4, .8, 1.2, 1.6)], la, .045)
    n = now()      # the eye on top
    ball('eye', .20, mat('sun', (.85, .10, .03), 0, .15), (0, -D / 2, H + .01), (1, 1, .35), 16); torus('er', .21, .045, g, (0, -D / 2, H + .02), seg=24)
    for i in range(12):
        a = i * math.pi / 6
        sweep('ray', [(.24 * math.cos(a), -D / 2 + .24 * math.sin(a), H), (.40 * math.cos(a), -D / 2 + .40 * math.sin(a), H - .015)], [.045, .006], g, 6, .6, (0, 0, 1))
    if x0:
        put(now() - n0, (x0, 0, 0))


model('chest_desert', 1024)(lambda: desert_bottom())
model('chest_desert_silver', 1024)(lambda: desert_bottom(True))
model('chest_desert_silver_gold', 1024)(lambda: desert_bottom(True, 'gold'))
for _f in ('junk', 'silver', 'mix', 'gold', 'goldgems', 'gems'):
    model('chest_desert_' + _f, 1024)(lambda f=_f: desert_bottom(False, f))
model('chest_desert_lid')(lambda: desert_lid())
model('chest_desert_silver_lid')(lambda: desert_lid(True))
model('chest_desert_blast_lid')(lambda: desert_lid(False, -1.79))      # the exploding one has its lid's origin at the side


def wreck(t):
    """What is left of a chest: x -2.1..1.7, floor at y -.67."""
    w, r = chest_wood(), random.Random(17)
    for i in range(17):
        L, b = r.uniform(.6, 1.5), r.uniform(.14, .30)
        a, d = r.uniform(0, 6.28), r.uniform(.1, 1.15)
        o = box('board', (-L / 2, -b / 2, -.045), (L / 2, b / 2, .045), w if i % 4 else t, .02)
        move(o, (d * math.cos(a), d * math.sin(a) * .85, .07 + .07 * (i % 5)), (r.uniform(-.25, .25), r.uniform(-.22, .22), r.uniform(0, 3.1)))
    n = now(); chest_lid(t); put(now() - n, (-.45, .75, .62), (.65, .35, .4), .62)
    for i in range(3):
        o = box('strap', (-.5, -.07, -.03), (.5, .07, .03), t, .015); move(o, (r.uniform(-1, 1), r.uniform(-.8, .8), .30), (r.uniform(-.3, .3), r.uniform(-.5, .5), r.uniform(0, 3)))
    fit((-2.0, -.67, -1.75), (1.65, 1.0, 1.45), 'max')
    bpy.context.view_layer.update()


model('wreck_gold')(lambda: wreck(gold()))
model('wreck_silver')(lambda: wreck(silver()))


# ---------------------------------------------------------------- rapid fire: arrows through a spinning ring

@model('rapid_fire', 1024)
def _():      # 120 pictures at 60 a second; pieces 0..3 arrows, 4 the ring. The middle is the origin, the front is -y.
    vio = mat('rf_vio', (.15, .01, .46), .1, .3, noise_s=5, tint=.6, emit=(.16, .01, .8), emit_s=.10)
    hot = mat('rf_hot', (.50, .22, .85), 0, .3, emit=(.5, .2, 1), emit_s=.40)
    n = now()
    lathe('head', [(.0001, .46), (.10, .46), (.25, .40), (.0001, .98)], mat('rf_head', (.85, .36, .05), .6, .25, noise_s=6, tint=.4, emit=(1, .3, .02), emit_s=.02), 4, 20)
    lathe('collar', [(.0001, .34), (.085, .36), (.10, .42), (.085, .48), (.0001, .50)], gold(), 12)
    lathe('shaft', [(.0001, -.12), (.062, -.10), (.062, .38), (.0001, .40)], hot, 10)
    for i in range(3):      # the flame behind it
        a = i * 2 * math.pi / 3
        curve('flame', [(.05 * math.cos(a), .05 * math.sin(a), .18), (.15 * math.cos(a + .5), .15 * math.sin(a + .5), -.14), (.10 * math.cos(a + 1.1), .10 * math.sin(a + 1.1), -.46), (.02 * math.cos(a), .02 * math.sin(a), -.80)], [.03, .085, .055, .004], vio, 5, seg=8)
    first = now() - n
    bone_id(first, 0)
    for k in range(1, 4):
        cp = []
        for o in first:
            c = o.copy(); c.data = o.data.copy(); bpy.context.scene.collection.objects.link(c); cp.append(c)
        bone_id(cp, k)
    n = now()
    torus('ring', .72, .085, trim(gold()), seg=40, seg2=12)
    torus('rim', .72, .05, gold(), (0, 0, .085), seg=40); torus('rim', .72, .05, gold(), (0, 0, -.085), seg=40)
    for i in range(3):
        a = i * 2 * math.pi / 3
        P = lambda r, d, z=0: (r * math.cos(a + d), r * math.sin(a + d), z)
        ball('stud', .15, gem_m('violet') if 'gem_m' in globals() else vio, P(.80, 0), (1, 1, 1.1), 12)
        torus('seat', .14, .035, gold(), P(.80, 0), (0, 0, 0), 16)
        curve('blade', [P(.84, .15), P(1.05, .55), P(1.24, 1.0), P(1.36, 1.5), P(1.40, 1.95)], [.13, .16, .13, .075, .004], vio, 6, seg=10, flat=.45, nrm=(0, 0, 1))
        curve('glow', [P(.86, .18, .05), P(1.03, .55, .07), P(1.21, 1.0, .055), P(1.33, 1.45, .02)], [.03, .05, .035, .004], hot, 6, seg=6)
    bone_id(now() - n, 4)
    aim = Vector((.62, -.56, .50)).normalized().to_track_quat('Z', 'Y').to_matrix().to_4x4()
    N, CYC, fr = 120, 40, []
    for k in range(N):
        sway = Matrix.Rotation(math.radians(16 * math.sin(2 * math.pi * k / N)), 4, 'Z') @ aim
        row = []
        for i in range(4):
            t = (k / CYC + i / 4) % 1
            g = max(.001, min(1, t / .16, (1 - t) / .14)); g = g * g * (3 - 2 * g)
            row.append(sway @ Matrix.Translation((0, 0, -1.55 + 3.1 * t)) @ Matrix.Rotation(4 * math.pi * t / 2, 4, 'Z') @ Matrix.Scale(max(g, .001), 4))
        row.append(sway @ Matrix.Rotation(2 * math.pi * k / N, 4, 'Z'))
        fr.append(row)
    motion('rapid_fire', fr)


# ---------------------------------------------------------------- the phoenix: body and two wings of two parts

@model('phoenix', 1024)
def _():      # pictures 1..21 of the game's wing beat; body z (game) -1.6..1.45, head to +z
    f, g = surf('phoenix', (1.35, 1.2, 1.0), .75, .35, bump=.6), mat('ph_feather', (1.0, .42, .03), .1, .35, noise_s=5, tint=.45, emit=(1, .25, .0), emit_s=.18)
    tip = mat('ph_tip', (.95, .10, .01), .1, .35, noise_s=5, tint=.4, emit=(1, .12, .0), emit_s=.25)
    curve('body', [(0, .62, .62), (0, .25, .60), (0, -.30, .66), (0, -.70, .84), (0, -.98, 1.00), (0, -1.16, 1.02), (0, -1.26, 1.0)], [.10, .24, .29, .20, .15, .155, .08], f, 6, seg=18)
    sweep('beak', [(0, -1.22, 1.0), (0, -1.36, .98), (0, -1.47, .90)], [.075, .05, .004], gold(), 8)
    for s in (-1, 1):
        ball('eye', .032, soot(), (s * .125, -1.15, 1.06), seg=8)
        curve('leg', [(s * .11, .05, .42), (s * .12, .16, .22), (s * .12, .10, .10)], [.05, .035, .03], gold(), 3, seg=8)
        for k in (-1, 0, 1):
            sweep('toe', [(s * .12, .10, .10), (s * .12 + k * .07, -.06, .09)], [.025, .006], gold(), 6)
    for i in range(5):
        leaf((0, -1.05 + i * .03, 1.12), ((i - 2) * .05, -.86 + i * .04, 1.34 - .03 * abs(i - 2)), .035, tip, (1, 0, 0), .02, .4)
    for i in range(9):
        t = (i - 4) / 4
        leaf((t * .08, .50, .62), (t * .62, 1.55 - .28 * abs(t), .52 + .05 * (i % 2)), .10, g if i % 2 else tip, (0, 0, 1), .05, .2)
    bone_id(now(), 0)
    J = 1.25      # the elbow
    for s in (-1, 1):
        for part in (0, 1):
            n = now()
            x0, x1 = ((.0, J), (J, 2.65))[part]
            cnt = (10, 11)[part]
            for lay in range(3):
                for i in range(cnt):
                    t = i / (cnt - 1); x = x0 + (x1 - x0) * t * (.97 if part == 0 else .62)
                    a = math.radians(88 - (6 + 74 * t if part else 6 * t))
                    L = ((.95 + .1 * t) if part == 0 else 1.0 + .35 * t) * (1, .62, .33)[lay]
                    b = Vector((x, -.02, .0))
                    for z in (-1, 1) if lay else (1,):
                        leaf(b + Vector((0, 0, z * .022 * lay)), b + Vector((L * math.cos(a), L * math.sin(a), z * .01)), .125 * (1, .9, .8)[lay], (tip, g, g)[lay] if part else (g, g, f)[lay], (0, 0, z), .03, .16, 4)
            curve('arm', [(x0, -.03, 0), ((x0 + x1) / 2 * (1 if part == 0 else .9), -.10 if part == 0 else -.06, 0), (x1 if part == 0 else x0 + (x1 - x0) * .62, -.02, 0)], [.13, .11, .10] if part == 0 else [.10, .08, .03], f, 5, seg=10)
            new = now() - n
            bpy.context.view_layer.update()
            if s < 0:
                put(new, s=(-1, 1, 1))
            put(new, (s * .16, -.12, .86))
            bone_id(new, 1 + (s > 0) * 2 + part)
    # the beat: up in pictures 2..14, down in 15..21, the hand a little behind the arm
    el = lambda f: 34 + 36 * math.sin(2 * math.pi * (f - 7) / 20)
    fr = []
    for k in range(1, 22):
        row = [Matrix.Translation((0, 0, -.05 * math.sin(2 * math.pi * (k - 7) / 20)))]
        for s in (-1, 1):
            sw = .42 * math.cos(2 * math.pi * (k - 1) / 20)
            root = Matrix.Translation((s * .16, -.12, .86))
            arm = root @ Matrix.Rotation(-s * math.radians(el(k)), 4, 'Y') @ Matrix.Rotation(s * -sw * .55, 4, 'Z')
            hand = Matrix.Translation((s * J, 0, 0)) @ Matrix.Rotation(-s * math.radians(1.1 * (el(k - 3) - el(k))), 4, 'Y') @ Matrix.Translation((-s * J, 0, 0))
            row += [arm @ root.inverted(), arm @ hand @ root.inverted()]
        fr.append(row)
    motion('phoenix', fr)
