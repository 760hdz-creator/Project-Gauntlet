"""World items, third part: levers, floor buttons, targets, spikes, saws and fire vents. Loaded by bl_items.py.
trap_surfaces.png: 4 x 4 painted surfaces; trap_faces.png: 3 x 3 painted faces on magenta."""

for _i, _s in enumerate(('iron', 'blade', 'blood', 'stone', 'redl', 'greenl', 'oak', 'brass', 'lava', 'ember', 'sand', 'frost', 'rope', 'bark', 'ivory', 'leaves')):
    TILES['s_t' + _s] = (_i % 4 / 4 + .004, _i // 4 / 4 + .004, _i % 4 / 4 + .246, _i // 4 / 4 + .246, 'trap_surfaces.png')

_before = set(MODELS)


def tm(name, k=1.25, scale=.6, rough=.5, metal=0.0, bump=.6, tag='', **kw):
    c = k if hasattr(k, '__len__') else (k, k, k)
    return mat('t_' + name + tag, c, metal, rough, 's_t' + name, scale, bump, **kw)


def lava_m(k=1.6):
    """Glows by itself: the painting is the light too."""
    m = tm('lava', k, .45, .7)
    b = next(n for n in m.node_tree.nodes if n.type == 'BSDF_PRINCIPLED')
    im = next(n for n in m.node_tree.nodes if n.type == 'TEX_IMAGE')
    m.node_tree.links.new(im.outputs[0], b.inputs['Emission Color']); b.inputs['Emission Strength'].default_value = .8
    return m


def glow(c, s=.8):
    """A cut stone with some light of its own: cloudy inside, brighter towards one side."""
    d = tuple(q * .16 for q in c)
    return liquid('glow%s' % (c,), d, tuple(min(1, q * 1.05 + .04) for q in c), s * .45)


RED, GREEN = (.95, .03, .03), (.05, .85, .10)
IRON = lambda: tm('iron', 1.7, .7, .45, .3)
BRASS = lambda: tm('brass', 1.5, .6, .35, .3)
STEEL = lambda: tm('blade', 1.2, .5, .3, .3, .3)

# ---------------------------------------------------------------- painted faces


def cell(i):
    """One face of the sheet: picture (magenta filled with near black), its mask, middle and half size in pixels."""
    src = bpy.data.images.load(os.path.join(SRC, 'trap_faces.png'), check_existing=True)
    w, h = src.size
    a = np.empty(w * h * 4, np.float32); src.pixels.foreach_get(a); a = a.reshape(h, w, 4)[::-1]
    c = a[h * (i // 3) // 3:h * (i // 3 + 1) // 3, w * (i % 3) // 3:w * (i % 3 + 1) // 3].copy()
    ok = ~((c[..., 0] - c[..., 1] > .25) & (c[..., 2] - c[..., 1] > .25))
    ys, xs = np.where(ok)
    y0, y1, x0, x1 = np.percentile(ys, .2), np.percentile(ys, 99.8), np.percentile(xs, .2), np.percentile(xs, 99.8)
    c[~ok] = (.012, .01, .01, 1)
    im = bpy.data.images.get('face%d' % i)
    if not im:
        im = bpy.data.images.new('face%d' % i, c.shape[1], c.shape[0]); im.pixels.foreach_set(np.ascontiguousarray(c[::-1]).ravel()); im.pack()
    return im, c, ok, ((x0 + x1) / 2, (y0 + y1) / 2), ((x1 - x0) / 2, (y1 - y0) / 2)


def face(i, rx, ry=None, relief=.05, seg=48, rings=14, square=False, inset=.97, color=(1.3, 1.3, 1.3), gray=0.0, light=0.0, tag=''):
    """A painted face lying flat, upwards, raised by its own light and dark; its rim at z = 0."""
    ry = ry or rx
    im, c, ok, (cx, cy), (hx, hy) = cell(i)
    lum = c[..., :3] @ np.array([.3, .55, .15], np.float32); k = 4
    pad = np.pad(lum, k + 1, mode='edge'); cs = np.cumsum(np.cumsum(pad, 0), 1); q = 2 * k + 1
    sm = (cs[q:, q:] - cs[:-q, q:] - cs[q:, :-q] + cs[:-q, :-q]) / q / q
    v, f, uv = [], [], []
    for j in range(rings + 1):
        for s in range(seg):
            an = 2 * math.pi * s / seg + (math.pi / 4 if square else 0); d = j / rings
            x, y = d * math.cos(an), d * math.sin(an)
            if square:
                e = 1 / max(abs(math.cos(an)), abs(math.sin(an))); x, y = x * e, y * e
            px, py = cx + x * hx * inset, cy - y * hy * inset
            l = float(sm[min(max(int(py), 0), sm.shape[0] - 1), min(max(int(px), 0), sm.shape[1] - 1)])
            v.append((x * rx, y * ry, relief * l if j < rings else 0)); uv.append((px / c.shape[1], 1 - py / c.shape[0]))
    for j in range(rings):
        for s in range(seg):
            a, b = j * seg + s, j * seg + (s + 1) % seg
            f.append((a, a + seg, b + seg, b))
    me = bpy.data.meshes.new('face'); me.from_pydata(v, [], f)
    lay = me.uv_layers.new(name='src')
    for lp in me.loops:
        lay.data[lp.index].uv = uv[lp.vertex_index]
    m = mat('face%d%s' % (i, tag), color, .1, .45, im, 1, .4, uv=True, gray=gray)
    if light:
        b = next(n for n in m.node_tree.nodes if n.type == 'BSDF_PRINCIPLED')
        l = b.inputs['Base Color'].links[0].from_socket
        m.node_tree.links.new(l, b.inputs['Emission Color']); b.inputs['Emission Strength'].default_value = light
    ob = add(me, 'face', m, 50)
    bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=1e-5); bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    if sum(q.normal.z for q in bm.faces) < 0:
        bmesh.ops.reverse_faces(bm, faces=bm.faces)
    bm.to_mesh(me); bm.free()
    return ob


def saw_disc(R=1.23, t=.06):
    """The outline of the painted blade, tooth by tooth, standing in x and height."""
    im, c, ok, (cx, cy), (hx, hy) = cell(2)
    n, h = 240, (hx + hy) / 2
    rad = []
    for i in range(n):
        a = 2 * math.pi * i / n; r = 1.1 * h
        while r > h * .5 and not ok[min(max(int(cy - r * math.sin(a)), 0), ok.shape[0] - 1), min(max(int(cx + r * math.cos(a)), 0), ok.shape[1] - 1)]:
            r -= 1
        rad.append((r - 1.5) / h)
    m = mat('saw', (1.35, 1.35, 1.4), .3, .3, im, 1, .3, uv=True)
    for side in (1, -1):
        v, f, uv = [(0, side * t * 1.4, 0)], [], [(cx, cy)]
        for k, d in ((.16, 1.4), (.2, 1.0), (.74, 1.0), (1, .18)):
            for i in range(n):
                a = 2 * math.pi * i / n; r = rad[i] if k == 1 else k
                v.append((R * r * math.cos(a), side * t * d, R * r * math.sin(a))); uv.append((cx + r * h * math.cos(a), cy - r * h * math.sin(a)))
        for i in range(n):
            j = (i + 1) % n; f.append((0, 1 + i, 1 + j))
            for q in range(3):
                f.append((1 + q * n + i, 1 + (q + 1) * n + i, 1 + (q + 1) * n + j, 1 + q * n + j))
        me = bpy.data.meshes.new('saw'); me.from_pydata(v, [], f if side < 0 else [q[::-1] for q in f])
        lay = me.uv_layers.new(name='src')
        for lp in me.loops:
            x, y = uv[lp.vertex_index]; lay.data[lp.index].uv = (x / c.shape[1], 1 - y / c.shape[0])
        add(me, 'saw', m, 30)


def upright(obs, loc=(0, 0, 0)):
    """Lying face up -> standing, facing the game's +z."""
    put(obs, loc, (math.pi / 2, 0, 0))


# ---------------------------------------------------------------- levers

THEMES = {'': (IRON, BRASS, 'redl', 'greenl'), '_ice': (lambda: tm('frost', 1.3, .7, .3, .2), lambda: tm('blade', (1.1, 1.3, 1.6), .5, .3, .3, tag='_c'), 'redl', 'greenl'),
          '_dream': (lambda: tm('ivory', 1.1, .6, .6), lambda: tm('iron', .8, .7, .4, .3, tag='_d'), 'redl', 'greenl'), '_desert': (lambda: tm('brass', 1.4, .6, .35, .3, tag='_p'), lambda: tm('sand', 1.2, .5, .7), 'redl', 'greenl')}


def grips(z0, z1, r, trim):
    """The grip twice, red (piece 1) and green (piece 2), with a stone of its colour on top."""
    for i, (l, c) in enumerate((('redl', RED), ('greenl', GREEN))):
        a = now()
        prof = [(r * .8, z0), (r * 1.1, z0 + .06)] + [(r * (1 + .10 * math.sin(k * 1.9)), z0 + .1 + (z1 - z0 - .2) * k / 12) for k in range(13)] + [(r * 1.1, z1 - .04), (r * .8, z1)]
        lathe('grip', prof, tm(l, (2.4, 1.3, 1.3) if i == 0 else (1.2, 2.3, 1.3), .9, .55), 20, 60)
        ball('stone', r * .95, glow(c, .7), (0, 0, z1 + r * .75), (1, 1, 1.1), 16)
        bone_id(now() - a, 1 + i)
    a = now()
    for z in (z0, z1):
        torus('ring', r * 1.05, .045, trim, (0, 0, z), seg=20)
    for k in range(4):
        an = k * math.pi / 2 + .4
        tube('claw', [(r * .9 * math.cos(an), r * .9 * math.sin(an), z1), (r * 1.12 * math.cos(an), r * 1.12 * math.sin(an), z1 + r * .7), (r * .75 * math.cos(an), r * .75 * math.sin(an), z1 + r * 1.35)], .035, trim)
    bone_id(now() - a, 0)


def swing(name, a0, a1, at, green):
    """Nine pictures; the grip is green from picture `green` on."""
    fr = []
    for k in range(9):
        M = Matrix.Translation(at) @ Matrix.Rotation(math.radians(a0 + (a1 - a0) * k / 8), 4, 'X')
        no = Matrix.Translation(at) @ Matrix.Diagonal((1e-4, 1e-4, 1e-4, 1))
        fr.append([M, M if k + 1 < green else no, M if k + 1 >= green else no])
    motion(name, fr)


def lever(name, th):
    rod, trim = THEMES[th][0](), THEMES[th][1]()
    a = now()
    lathe('rod', [(.14, -.32), (.17, -.2), (.13, .1), (.12, 1.2), (.16, 1.55), (.13, 1.7), (.12, 2.0), (.12, 3.4)], rod, 14, 50)
    for z in (.95, 1.55):
        torus('ring', .15, .05, trim, (0, 0, z), seg=18)
    bone_id(now() - a, 0)
    grips(1.95, 3.45, .20, trim)
    swing(name, -36, 36, (0, 0, 0), 4)


def wall_lever(name, th):
    rod, trim = THEMES[th][0](), THEMES[th][1]()
    grips(1.15, 2.25, .22, trim)      # built upwards, laid out from the wall below
    a = now()
    for s in (-1, 1):
        tube('arm', [(s * .52, 0, -.2), (s * .52, 0, .55), (s * .40, 0, .85), (0, 0, .95)], .095, rod, 12)
        ball('pin', .16, trim, (s * .55, 0, 0), (.8, 1, 1), 12)
    lathe('hub', [(.14, .80), (.2, .86), (.2, 1.02), (.13, 1.08), (.12, 1.3)], trim, 16, 40)
    bone_id(now() - a, 0)
    put(now(), rot=(math.pi / 2, 0, 0))
    swing(name, -43.5, 42.5, (0, -.65, 3.45), 3)


for _t in THEMES:
    if _t != '_desert':
        model('lever' + _t)(lambda t=_t: lever('lever' + t, t))
    model('lever_wall' + _t)(lambda t=_t: wall_lever('lever_wall' + t, t))


def slab(name, w0, d0, w1, d1, z0, z1, m, bevel=.04):
    """A block that narrows upwards."""
    v = [(-w0, -d0, z0), (w0, -d0, z0), (w0, d0, z0), (-w0, d0, z0), (-w1, -d1, z1), (w1, -d1, z1), (w1, d1, z1), (-w1, d1, z1)]
    me = bpy.data.meshes.new(name); me.from_pydata(v, [], [(3, 2, 1, 0), (4, 5, 6, 7), (0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7)])
    ob = add(me, name, m, 30)
    if bevel:
        b = ob.modifiers.new('b', 'BEVEL'); b.width, b.segments = bevel, 2
    return ob


def lever_base(body, trim, bolts):
    slab('body', .66, 1.36, .50, 1.02, -.01, 1.22, body, .05)
    slab('foot', .72, 1.42, .69, 1.38, -.01, .16, trim)
    for s in (-1, 1):
        box('lip', (s * .34 - .14, -1.04, 1.18), (s * .34 + .14, 1.04, 1.31), trim, .03)
        box('lip', (-.48, s * .92 - .13, 1.18), (.48, s * .92 + .13, 1.31), trim, .03)
        for y in (-1, 1):
            ball('bolt', .07, bolts, (s * .34, y * .92, 1.31), (1, 1, .6), 10)
            tube('edge', [(s * .69, y * 1.39, .1), (s * .52, y * 1.04, 1.2)], .06, trim)
        ob = lathe('boss', [(.0001, .0), (.30, .0), (.30, .05), (.20, .09), (.0001, .12)], bolts, 4, 20)
        move(ob, (s * .585, 0, .62), (0, s * (math.pi / 2 - .13), 0))
    box('dark', (-.2, -.8, 1.16), (.2, .8, 1.235), soot(), 0)


model('lever_base')(lambda: lever_base(tm('oak', 1.6, .7, .6), IRON(), BRASS()))
model('lever_base_ice')(lambda: lever_base(tm('frost', 1.2, .6, .35), tm('iron', (1.3, 1.5, 1.8), .7, .4, .3, tag='_b'), tm('blade', (1.1, 1.3, 1.6), .5, .3, .3, tag='_c')))
model('lever_base_dream')(lambda: lever_base(tm('ivory', 1.05, .5, .6), tm('iron', .9, .7, .4, .3, tag='_d'), BRASS()))


@model('lever_block')
def _():       # y 2.6..4.3: what a wall lever sits on
    box('body', (-.50, -1.05, 2.64), (.50, .90, 4.27), tm('oak', 1.6, .7, .6), .05)
    for z in (2.72, 4.19):
        box('band', (-.57, -1.12, z - .11), (.57, .95, z + .11), IRON(), .03)
        for s in (-1, 1):
            for y in (-.8, 0, .65):
                ball('bolt', .055, BRASS(), (s * .57, y, z), (.6, 1, 1), 8)


# ---------------------------------------------------------------- the desert's

@model('obelisk')
def _():
    s = tm('sand', 1.25, .55, .75, 0, .9)
    slab('foot', .70, .70, .66, .66, 0, .30, s, .04)
    slab('body', .56, .56, .36, .36, .28, 2.62, s, .03)
    slab('ring', .66, .66, .60, .60, .30, .42, BRASS(), .02)
    slab('ring', .46, .46, .45, .45, 2.05, 2.2, BRASS(), .02)
    slab('cap', .42, .42, .42, .42, 2.6, 2.78, BRASS(), .03)
    slab('top', .36, .36, .02, .02, 2.78, 3.38, s, .015)


def desert_arm(l, c):
    a = now()
    lathe('rod', [(.10, -.02), (.13, .06), (.09, .16), (.09, .9)], BRASS(), 14, 50)
    lathe('grip', [(.08, .75), (.135, .8)] + [(.12 + .012 * math.sin(k * 1.9), .84 + k * .08) for k in range(11)] + [(.13, 1.68), (.09, 1.72)], tm(l, (2.4, 1.3, 1.3) if c == RED else (1.2, 2.3, 1.3), .9, .55), 18, 60)
    ball('stone', .15, glow(c, .7), (0, 0, 1.84), seg=16)
    for z in (.76, 1.70):
        torus('ring', .12, .035, BRASS(), (0, 0, z), seg=18)
    put(now() - a, rot=(0, -math.pi / 2, 0))


model('desert_arm_red')(lambda: desert_arm('redl', RED))
model('desert_arm_green')(lambda: desert_arm('greenl', GREEN))


def pyramid(c):
    slab('p', .36, .36, .015, .015, 1.86, 2.32, glow(c, .7), .02)
    slab('b', .42, .42, .40, .40, 1.80, 1.90, BRASS(), .02)


model('desert_gem_red')(lambda: pyramid(RED))
model('desert_gem_green')(lambda: pyramid(GREEN))


# ---------------------------------------------------------------- floor buttons, targets, plates

def button(i, top, c):
    st = tm('stone', 1.5, .5, .8, 0, .9)
    slab('base', 1.0, 1.0, .90 if top > .2 else .97, .90 if top > .2 else .97, -.05, top * .72, st, .03)
    lathe('ring', [(.84, top * .5), (.84, top * .80), (.78, top * .88), (.76, top * .5)], IRON(), 40, 35, caps=False)
    put({face(i, .77, relief=.05 if top > .2 else .03)}, (0, 0, top * .86))
    for x in (-1, 1):
        for y in (-1, 1):
            ball('bolt', .085, IRON(), (x * .80, y * .80, top * .72), (1, 1, .55 if top > .2 else .25), 10)


model('button_red')(lambda: button(0, .46, RED))
model('button_green')(lambda: button(1, .09, GREEN))


def target(i):
    a = now()
    lathe('rim', [(1.42, -.2), (1.58, -.17), (1.62, 0), (1.58, .17), (1.42, .2)], IRON(), 48, 40, caps=False)
    put({face(i, 1.5, relief=.03)}, (0, 0, .17))
    b = face(i, 1.5, relief=.03); put({b}, (0, 0, -.17), (math.pi, 0, 0))
    upright(now() - a)


model('target_red')(lambda: target(3))
model('target_green')(lambda: target(4))


@model('target_block')
def _():
    box('body', (-.72, -1.1, -.72), (.72, .40, .72), tm('oak', 1.6, .7, .6), .05)
    for y in (-.98, .28):
        box('band', (-.80, y - .12, -.80), (.80, y + .12, .80), IRON(), .03)


@model('target_beam')
def _():
    box('beam', (-.27, -2.26, -.27), (.27, -1.07, .27), tm('oak', 1.6, .7, .6), .03)
    box('band', (-.31, -1.35, -.31), (.31, -1.12, .31), IRON(), .02)


@model('plate_crimson')
def _():
    slab('foot', 2.0, 2.0, 1.9, 1.9, 0, .20, tm('stone', 1.4, .4, .8, 0, .9), .03)
    put({face(8, 1.88, relief=.09, seg=64, rings=22, square=True)}, (0, 0, .205))


def hatch(dy):
    slab('frame', 1.9, 1.9, 1.86, 1.86, dy + .16, dy + .34, tm('oak', 1.4, .5, .6), .03)
    put({face(7, 1.88, relief=.10, seg=64, rings=22, square=True)}, (0, 0, dy + .345))


model('hatch_star')(lambda: hatch(0))
model('hatch_star_low')(lambda: hatch(-.35))


# ---------------------------------------------------------------- spikes and force field posts: paintings of their own

def picture(name, tint=None, glow_only=False, crop=0):
    """A painting of src/ as an image. tint: colour of everything that is not blood; glow_only: the lit red parts, the rest black."""
    key = name + str(tint) + str(glow_only)
    im = bpy.data.images.get(key)
    if im:
        return im
    src = bpy.data.images.load(os.path.join(SRC, name + '.png'), check_existing=True)
    w, h = src.size
    a = np.empty(w * h * 4, np.float32); src.pixels.foreach_get(a); a = a.reshape(h, w, 4)
    if crop:
        a = a[crop:h - crop, crop:w - crop].copy(); h, w = a.shape[:2]
    red = np.clip((a[..., 0] - 1.9 * np.maximum(a[..., 1], a[..., 2])) * 9, 0, 1)[..., None]
    if tint:
        l = a[..., :3].mean(2, keepdims=True); a[..., :3] = a[..., :3] * red + l * np.array(tint, np.float32) * (1 - red)
    if not glow_only:
        a[..., 0:1] *= 1 + .4 * red; a[..., 1:3] *= 1 - .85 * red      # deep red: the game's lamps wash it out
    if glow_only:
        a[..., :3] *= red * np.clip((a[..., 0:1] - .42) * 4, 0, 1)
    im = bpy.data.images.new(key, w, h); im.pixels.foreach_set(np.ascontiguousarray(np.clip(a, 0, 1)).ravel()); im.pack()
    return im


def mesh_uv(name, v, f, uv, m, smooth):
    used = sorted({i for q in f for i in q}); at = {i: k for k, i in enumerate(used)}      # no loose points: they would count in fit()
    v, uv, f = [v[i] for i in used], [uv[i] for i in used], [[at[i] for i in q] for q in f]
    me = bpy.data.meshes.new(name); me.from_pydata(v, [], f)
    lay = me.uv_layers.new(name='src')
    for lp in me.loops:
        lay.data[lp.index].uv = uv[lp.vertex_index]
    return add(me, name, m, smooth)


def spike(h, r, m, collar, turn=0.0, at=(0, 0), z0=None, seg=4, k=.10):
    """A blade of four hollow sides on a forged collar, from -h to h. m: a painting (tip = its top) or a material."""
    z0 = -h if z0 is None else z0; L = 2 * h; n = 16
    prof = [(r * .95, 0), (r * .80, .12), (r * .71, .28), (r * .62, .45), (r * .50, .62), (r * .36, .78), (r * .19, .9), (.004, 1)]
    if isinstance(m, bpy.types.Image):
        m = mat('spike ' + m.name, (1.5, 1.35, 1.35), .15, .22, m, 1, .35, uv=True)
    v, f, uv = [], [], []
    for q, t in prof:
        for i in range(n + 1):
            a = 2 * math.pi * i / n; e = q * (1 - k * 2 * math.sin(2 * (a + turn)) ** 2)
            v.append((e * math.cos(a), e * math.sin(a), z0 + L * t)); uv.append((i / n, .02 + .96 * t))
    w = n + 1
    for j in range(len(prof) - 1):
        for i in range(n):
            f.append((j * w + i, j * w + i + 1, (j + 1) * w + i + 1, (j + 1) * w + i))
    o = [mesh_uv('spike', v, f, uv, m, 25)]
    if collar:
        o.append(lathe('collar', [(r * .9, z0), (r * 1.15, z0 + .05), (r * 1.15, z0 + .15), (r * .8, z0 + .22)], collar, 16, 35))
    put(o, (at[0], at[1], 0))
    return o


BLOOD = lambda: picture('spike_blood')
model('spike_tall', 512)(lambda: spike(1.55, .20, BLOOD(), IRON()))
model('spike', 512)(lambda: spike(1.18, .19, BLOOD(), IRON()))
model('spike_dark', 512)(lambda: spike(1.34, .20, picture('spike_blood', (.62, .64, .72)), BRASS()))
model('spike_bone', 512)(lambda: spike(.93, .19, picture('spike_blood', (1.9, 1.7, 1.3)), None))

# where the spikes of the game come up (node places in ANIM.PS2, game x and z) and the thorns of the other kind
SPIKES = ((1.9, .06), (2.04, -.89), (-2.44, 1.12), (-.93, 1.14), (-1.09, .08), (.59, -.95), (.55, 1.11), (.4, .13), (-.94, -.92), (-2.58, .13), (-2.39, -.92), (2.07, 1.1))
THORNS = ((-2.58, -1.59, .13), (-2.48, -2.44, 1.11), (-2.44, -2.44, -.92), (-1.14, -2.44, .08), (-.99, -1.71, -.91), (-.98, -2.44, 1.14), (.40, -1.52, .12), (.56, -2.2, 1.09), (.59, -2.2, -.95), (1.89, -2.44, .05), (2.05, -2.44, -.89), (2.07, -2.44, 1.09))


def blood_plate(places):
    """The painted base, 6 x 3, with a rimmed hole for each spike. The border of the painting keeps its shape, the middle is stretched."""
    im = picture('spike_plate', crop=6); w, h = im.size
    a = np.empty(w * h * 4, np.float32); im.pixels.foreach_get(a); lum = a.reshape(h, w, 4)[..., :3].mean(2)
    X, Y, e, nx, ny = 3.0, 1.5, .25, 96, 48; be = e / (2 * Y) * h / w      # border: e units of the plate = be of the picture's width
    px = lambda x: be * (x + X) / e if x < -X + e else 1 - be * (X - x) / e if x > X - e else be + (1 - 2 * be) * (x + X - e) / (2 * X - 2 * e)
    v, f, uv = [], [], []
    for j in range(ny + 1):
        for i in range(nx + 1):
            x, y = -X + 2 * X * i / nx, -Y + 2 * Y * j / ny; s, t = px(x), j / ny
            c, r = min(int(s * w), w - 1), min(int(t * h), h - 1)
            l = float(lum[max(r - 5, 0):r + 6, max(c - 5, 0):c + 6].mean()); rim = i in (0, nx) or j in (0, ny)
            v.append((x, y, 0 if rim else .07 + .07 * l + (.02 if abs(x) > X - e or abs(y) > Y - e else 0))); uv.append((s, t))
    for j in range(ny):
        for i in range(nx):
            q = j * (nx + 1) + i; f.append((q, q + 1, q + nx + 2, q + nx + 1))
    mesh_uv('plate', v, f, uv, mat('plate', (1.45, 1.2, 1.15), .1, .35, im, 1, .4, uv=True), 40)
    rim = tm('blood', (1.3, .3, .25), .9, .3, .3, .4, tag='_rim')
    for x, z in places:
        a = now()
        lathe('rim', [(.20, .06), (.33, .06), (.33, .12), (.29, .155), (.23, .155), (.20, .12)], rim if (x + z) % 1 < .6 else IRON(), 24, 30, caps=False)
        lathe('hole', [(.0001, .115), (.215, .115), (.215, .12), (.0001, .12)], soot(), 20)
        put(now() - a, (-x, -z, 0))


model('spike_grate', 1024)(lambda: blood_plate(SPIKES))
model('spike_grate_vine', 1024)(lambda: blood_plate([(x, z) for x, _, z in THORNS]))


@model('spike_thorns')
def _():
    r = random.Random(3)
    for x, y, z in THORNS:      # tips, the game's axes
        h = (y + 4.7) / 2
        spike(h, .21, picture('spike_blood', (.55, 1.5, .4)), tm('bark', 1.3, .7, .8), r.uniform(0, 1), (-x, -z), -4.7, k=.05)


@model('spike_broken')
def _():
    r = random.Random(5)
    for k in range(8):
        a = now(); h = r.uniform(.45, .62); spike(h, .17, BLOOD(), IRON() if k % 2 else None)
        put(now() - a, (-3 + .85 * k, r.uniform(-1, 1), .25), (r.uniform(-1.2, 1.2), r.uniform(-1.0, 1.0), r.uniform(0, 6)))
    fit((-3.27, .02, -1.41), (3.34, 1.37, 1.91), 'all')


# ---------------------------------------------------------------- the posts of the force field (a wall trap)

def pillar(W=1.45, H0=-1.0, H1=3.38, t=.22, keep=None):      # broken: no light left
    """A slab with the painted demon on both sides, standing, its faces to -y and y. keep(x, z): False = broken away."""
    im = picture('trap_pillar', crop=8); w, h = im.size
    a = np.empty(w * h * 4, np.float32); im.pixels.foreach_get(a); lum = a.reshape(h, w, 4)[..., :3].mean(2)
    k = 5; pad = np.pad(lum, k + 1, mode='edge'); cs = np.cumsum(np.cumsum(pad, 0), 1); q = 2 * k + 1
    sm = (cs[q:, q:] - cs[:-q, q:] - cs[q:, :-q] + cs[:-q, :-q]) / q / q
    m = mat('pillar' + ('_off' if keep else ''), (2.3, 2.25, 2.1), .1, .5, im, 1, .5, uv=True)
    b = next(n for n in m.node_tree.nodes if n.type == 'BSDF_PRINCIPLED')
    if not keep and not b.inputs['Emission Color'].links:      # eyes, runes and crystal: a light of their own
        g = m.node_tree.nodes.new('ShaderNodeTexImage'); g.image = picture('trap_pillar', glow_only=True, crop=8)
        u = m.node_tree.nodes.new('ShaderNodeUVMap'); u.uv_map = 'src'
        m.node_tree.links.new(u.outputs[0], g.inputs[0]); m.node_tree.links.new(g.outputs[0], b.inputs['Emission Color']); b.inputs['Emission Strength'].default_value = 2.2
    nx, nz = 40, 60
    pt = lambda i, j: (-W + 2 * W * i / nx, H0 + (H1 - H0) * j / nz)
    ok = lambda i, j: 0 <= i < nx and 0 <= j < nz and (keep is None or keep(*pt(i + .5, j + .5)))
    for s in (-1, 1):
        v, f, uv = [], [], []
        for j in range(nz + 1):
            for i in range(nx + 1):
                x, z = pt(i, j); u = i / nx if s < 0 else 1 - i / nx
                l = float(sm[min(int(j / nz * h), h - 1), min(int(u * w), w - 1)])
                v.append((x, s * (t + (.16 * min(l, .6) if 0 < i < nx and 0 < j < nz else 0)), z)); uv.append((u, j / nz))
        for j in range(nz):
            for i in range(nx):
                if ok(i, j):
                    c = j * (nx + 1) + i; c = (c, c + 1, c + nx + 2, c + nx + 1); f.append(c if s < 0 else c[::-1])
        mesh_uv('face', v, f, uv, m, 45)
    v, f = [], []
    for j in range(nz):
        for i in range(nx):
            if ok(i, j):
                for di, dj, p, r in ((-1, 0, (0, 1), (0, 0)), (1, 0, (1, 0), (1, 1)), (0, -1, (0, 0), (1, 0)), (0, 1, (1, 1), (0, 1))):
                    if not ok(i + di, j + dj):
                        (x0, z0), (x1, z1) = pt(i + p[0], j + p[1]), pt(i + r[0], j + r[1]); c = len(v)
                        v += [(x0, -t, z0), (x1, -t, z1), (x1, t, z1), (x0, t, z0)]; f.append((c, c + 3, c + 2, c + 1))
    me = bpy.data.meshes.new('edge'); me.from_pydata(v, [], f); add(me, 'edge', tm('stone', 1.2, .6, .8, tag='_p'), 30)


def crown(W=1.45, H1=3.38):
    """Iron on top: a rail and five blades, the middle one the tallest."""
    box('rail', (-W - .06, -.30, H1 - .10), (W + .06, .30, H1 + .10), IRON(), .04)
    for i, hh in enumerate((.26, .36, .52, .36, .26)):
        a = now(); spike(hh, .13, BLOOD(), IRON()); put(now() - a, (-W + .22 + (2 * W - .44) * i / 4, 0, H1 + hh + .06))


def posts(inner, outer):
    """Both posts; the passage and its field are between them."""
    for s in (-1, 1):
        a = now(); pillar(t=max((outer - inner) / 2 - .02, .14)); crown()
        put(now() - a, (s * (inner + outer) / 2, 0, 0), (0, 0, s * math.pi / 2))


model('field_post_s', 1024)(lambda: posts(2.69, 3.04))
model('field_post', 1024)(lambda: posts(3.79, 4.28))
model('field_post_l', 1024)(lambda: posts(4.74, 5.35))


def post_broken(lo, hi, cut):
    r = random.Random(cut); w = [r.uniform(-.22, .22) for _ in range(24)]
    edge = lambda x: 1.7 + (1 if cut else -1) * x * .75 + w[int((x + 1.45) * 7)] + .1 * math.sin(x * 9)
    pillar(keep=lambda x, z: z < edge(x)); put(now(), rot=(0, 0, math.pi / 2)); fit(lo, hi, 'all')


model('field_post_broken')(lambda: post_broken((-.25, -2.38, -1.75), (.25, 2.38, 1.36), 0))
for _n, _a, _b in (('_s', 2.66, 3.02), ('', 3.74, 4.26), ('_l', 4.68, 5.32)):
    model('field_post_broken2' + _n)(lambda a=_a, b=_b: post_broken((a, -.13, -1.57), (b, 4.03, 1.35), 1))


# ---------------------------------------------------------------- saws

model('saw')(lambda: saw_disc())


def bent_saw():
    saw_disc(1.35, .05)
    n, u = Vector((-1.23, -.28, -.84)), Vector((.48, -.98, -1.04))      # two half diagonals of the game's square, Blender axes
    X = n.normalized(); N = X.cross(u).normalized(); Z = X.cross(N)
    M = Matrix((X, N, Z)).transposed().to_4x4()
    for o in now():
        o.matrix_world = M @ o.matrix_world


model('saw_loose')(bent_saw)


@model('saw_slot')
def _():
    m = IRON()
    box('dark', (-3.05, -.3, .004), (3.05, .3, .02), soot(), 0)
    for s in (-1, 1):
        box('side', (-3.2, s * .49 - .31, 0), (3.2, s * .49 + .31, .09), m, .03)
        box('edge', (-3.0, s * .19 - .05, .0), (3.0, s * .19 + .05, .13), tm('blood', 1.3, .7, .35, .3), .02)
        box('end', (s * 3.02 - .18, -.8, 0), (s * 3.02 + .18, .8, .13), m, .03)
        for i in range(6):
            ball('bolt', .07, BRASS(), (-2.5 + i, s * .58, .09), (1, 1, .5), 8)


@model('saw_slot_broken')
def _():
    r = random.Random(2)
    for s in (-1, 1):
        for k in range(3):
            a = now(); x = s * (1.1 + k * .9)
            box('p', (x - .42, -.42, 0), (x + .40, .42, .08), IRON(), .03); ball('bolt', .07, BRASS(), (x, .2, .08), (1, 1, .5), 8)
            put(now() - a, (0, r.uniform(-.7, .7), .05), (r.uniform(-.12, .12), r.uniform(-.05, .05), 0))
    fit((-3.59, .02, -1.34), (3.52, .36, 1.35), 'all')


# ---------------------------------------------------------------- the forest's: a swinging axe and a swinging log (positions in the game's axes)

def gp(x, y, z):
    return Vector((-x, -z, y))


def rope(a, b, r=.11, n=0):
    a, b = gp(*a), gp(*b); L = (b - a).length; n = n or max(4, int(L / .5)); m = tm('rope', 1.5, .9, .85)
    u = (b - a).normalized(); p = u.orthogonal().normalized(); q = u.cross(p); K = min(160, max(12, int(L * 5)))
    for w in range(2):        # two strands wound round each other
        sweep('rope', [a.lerp(b, i / K) + (p * math.cos(i / K * L * 3.2 + w * math.pi) + q * math.sin(i / K * L * 3.2 + w * math.pi)) * r * .55 for i in range(K + 1)], [r * .72] * (K + 1), m, 6)


def log(a, b, r=.78, cut=True, point=None):
    a, b = gp(*a), gp(*b); K = 9; rn = random.Random(4)
    sweep('log', [a.lerp(b, i / K) for i in range(K + 1)], [r * (.93 + .10 * rn.random()) for _ in range(K + 1)], tm('bark', 1.6, .45, .9, 0, 1.0), 18, rib=6, smooth=60)
    d = (b - a).normalized()
    for e, s in ((a, -1), (b, 1)):
        sweep('cut', [e, e + d * s * .03], [r * .86] * 2, mat('ends', (.62, .40, .20), 0, .8, noise_s=9, tint=.4), 18, smooth=30)
    for t in (.12, .88):
        c = a.lerp(b, t); sweep('band', [c - d * .16, c + d * .16], [r * 1.07] * 2, IRON(), 20, smooth=30)
    if point:
        p = gp(*point); sweep('tip', [b - d * .1, b.lerp(p, .15), b.lerp(p, .6), p], [r * .98, r * .92, r * .45, .02], BLOOD(), 16, smooth=50)


def axe_head(a, b, c0, c1):
    """The log a..b with a broad blade; c0 / c1: the blade's far corners."""
    log(a, b)
    A, B, C0, C1 = gp(*a), gp(*b), gp(*c0), gp(*c1); n = (B - A).cross(C0 - A).normalized(); K = 16
    v, f = [], []
    for s in (1, -1):
        for i in range(K + 1):
            t = i / K; bow = math.sin(math.pi * t); base = A.lerp(B, .08 + .84 * t); far = C0.lerp(C1, t); out = (far - base)
            for d, th in ((0, .16), (.55, .12), (.86, .07), (1, .008)):
                v.append(base + out * (d * (.80 + .22 * bow)) + n * (s * th))
    w = 4
    for s in range(2):
        for i in range(K):
            for d in range(3):
                q = s * (K + 1) * w + i * w + d; f.append((q, q + 1, q + 1 + w, q + w) if s else (q, q + w, q + 1 + w, q + 1))
    for i in (0, K):
        for d in range(3):
            q = i * w + d; p = q + (K + 1) * w; f.append((q, p, p + 1, q + 1))
    me = bpy.data.meshes.new('blade'); me.from_pydata([tuple(q) for q in v], [], f)
    bm = bmesh.new(); bm.from_mesh(me); bmesh.ops.recalc_face_normals(bm, faces=bm.faces); bm.to_mesh(me); bm.free()
    add(me, 'blade', tm('blood', 1.5, .42, .28, .25, .3, tag='_a'), 35)


@model('forest_axe')
def _():
    axe_head((-8.49, 1.81, .09), (-8.33, -2.22, .09), (-12.17, 1.67, .07), (-12.02, -2.36, .07))
    rope((-7.75, 1.28, .1), (0, .07, .1)); rope((-7.7, -1.62, .1), (0, .07, .1))


@model('forest_axe_loose')
def _():
    axe_head((3.11, -8.11, .09), (6.41, -5.76, .09), (5.24, -11.11, .07), (8.53, -8.77, .07))


model('forest_rope')(lambda: rope((-.01, 14.37, -.02), (-.01, 32.93, -.02), .13))


@model('forest_knot')
def _():
    for k in range(4):
        torus('coil', .16 + .02 * (k % 2), .085, tm('rope', 1.5, .9, .85), (0, 0, 14.28 + k * .15), (.12, 0, k), 18, 8)


@model('forest_log_a')
def _():
    rope((-.67, 10.46, .15), (1.18, -17.08, -.93), .12); log((-2.32, -17.98, -1.15), (4.8, -17.49, -.8), point=(6.18, -17.39, -.73))


@model('forest_log_b')
def _():
    rope((.11, 10.47, -.1), (-.21, -17.15, -.37), .12); log((3.36, -17.87, -.34), (-3.79, -17.74, -.46), point=(-5.21, -17.72, -.48))


model('forest_log_loose_a')(lambda: log((1.3, -2.6, .16), (-1.79, 3.83, -.16), point=(-2.5, 5.2, -.23)))
model('forest_log_loose_b')(lambda: log((-.81, -.79, -2.03), (.53, 5.12, 1.77), point=(.75, 6.1, 2.5)))


def forest_slot(lo, hi):
    """Two halves of a split trunk with a dark gap between them: where the log and the axe come through."""
    m = tm('bark', 1.6, .45, .9, 0, 1.0); L = 2.6
    for s in (-1, 1):
        rn = random.Random(5 + s)
        sweep('half', [(-L + 2 * L * i / 8, s * (.92 + .05 * math.sin(i * 1.3 + s)), .1) for i in range(9)], [.62 * (.88 + .16 * rn.random()) for _ in range(9)], m, 16, .9, (0, 0, 1), 60, 6)
        for e in (-1, 1):
            sweep('cut', [(e * L, s * .92, .1), (e * (L + .03), s * .92, .1)], [.5, .5], mat('ends', (.62, .40, .20), 0, .8, noise_s=9, tint=.4), 14, .9, (0, 0, 1), 30)
        for x in (-1.7, 1.7):
            sweep('band', [(x - .13, s * .92, .1), (x + .13, s * .92, .1)], [.68, .68], IRON(), 18, .9, (0, 0, 1), 30)
    box('gap', (-L, -.45, -.1), (L, .45, .06), soot(), 0)
    fit(lo, hi, 'all')


model('forest_slot_axe')(lambda: forest_slot((-2.68, -.1, -1.9), (2.92, .67, 1.63)))
model('forest_slot_log')(lambda: forest_slot((-4.2, -.1, -1.9), (4.58, .76, 1.63)))


# ---------------------------------------------------------------- fire

def rock_ring(r0, r1, h, seed, n=16, m=None):
    r = random.Random(seed); m = m or tm('ember', 1.5, .5, .9, 0, 1.0)
    for i in range(n):
        a = 2 * math.pi * (i + r.uniform(-.2, .2)) / n; q = (r0 + r1) / 2 * r.uniform(.96, 1.04); w = (r1 - r0) / 2 * r.uniform(.9, 1.15)
        ob = ball('rock', 1, m, seg=8); ob['smooth'] = 25
        for v in ob.data.vertices:
            v.co *= 1 + .28 * noise.noise(v.co * 1.7 + Vector((i * 3.1, seed, 0)))
        put({ob}, (q * math.cos(a), q * math.sin(a), h * .30), (r.uniform(-.3, .3), r.uniform(-.3, .3), a), (w, q * math.pi / n * 1.15, h * r.uniform(.45, .75)))


@model('vent_lava')
def _():
    put({face(6, 1.68, relief=.10, light=.35)}, (0, 0, .02)); rock_ring(1.22, 1.72, .30, 1)


@model('vent_blue')
def _():
    put({face(6, 1.48, relief=.08, light=.5, gray=1, color=(.35, .95, 2.6), tag='b')}, (0, 0, .10)); rock_ring(1.08, 1.50, .30, 2, 14, tm('stone', 1.4, .6, .8, 0, .9))


def crater(R):
    st = tm('stone', 1.2, .4, .85, 0, .9)
    put({face(6, R, relief=.05, gray=.85, color=(.13, .12, .12), tag='x')}, (0, 0, .09)); rock_ring(R * .62, R, .42, 4, 15, st); rock_ring(R * .3, R * .55, .30, 6, 7, st)


model('crater')(lambda: (crater(2.6), put(now(), (0, -.2, 0))))
model('crater_wall')(lambda: (crater(3.0), upright(now(), (-.1, 0, -.2))))


@model('fire_head')
def _():      # x -1.2..1.3, y 2.2..4.7, z -6..-2.9; it breathes towards +z
    a = now()
    put({face(5, 1.22, relief=.42, rings=22, seg=56, color=(1.7, 1.6, 1.55))}, (0, 0, .0))
    lathe('rim', [(1.10, -.5), (1.30, -.42), (1.33, -.05), (1.24, .12), (1.12, .10)], IRON(), 40, 40, caps=False)
    lathe('neck', [(1.05, -2.9), (1.18, -2.6), (1.02, -2.0), (1.16, -1.2), (1.10, -.4)], tm('ember', 1.7, .5, .8, 0, 1.0), 28, 60)
    for i in range(6):
        an = 2 * math.pi * (i + .5) / 6; ball('bolt', .10, BRASS(), (1.24 * math.cos(an), 1.24 * math.sin(an), .10), (1, 1, .7), 10)
    lathe('fire', [(.0001, .10), (.52, .10), (.52, .06), (.0001, .05)], lava_m(), 20)
    for o in now() - a:
        if o.name.startswith('fire'):
            move(o, (0, -.42, 0))
    upright(now() - a, (0, 3.0, 3.45))


@model('fire_plant')
def _():
    r = random.Random(8); bk = tm('bark', 1.6, .6, .85, 0, 1.0); lf = tm('leaves', (1.5, 1.7, 1.2), .5, .5, 0, .6)
    lathe('ring', [(1.25, .42), (1.62, .62), (1.70, .95), (1.45, 1.18), (1.12, 1.08), (.98, .7), (1.05, .42)], bk, 40, 70, lambda a: 1 + .05 * math.sin(a * 7), caps=False)
    put({face(6, 1.1, relief=.08, light=.35)}, (0, 0, .62))
    for i in range(8):
        a = 2 * math.pi * i / 8; c, s = math.cos(a), math.sin(a)
        curve('fang', [(1.26 * c, 1.26 * s, 1.08), (1.02 * c, 1.02 * s, 1.30), (.55 * c, .55 * s, 1.22)], [.15, .11, .015], tm('ivory', 1.3, .9, .45), seg=10)
    for i in range(9):
        a = 2 * math.pi * (i + r.uniform(-.2, .2)) / 9; c, s = math.cos(a), math.sin(a); R = r.uniform(2.45, 2.85)
        leaf((1.35 * c, 1.35 * s, .62), (R * c, R * s, .50 + r.uniform(-.1, .25)), .52, lf, (0, 0, 1), .32, .10, 8)


def brass_pipe(torn):
    hexa = lambda a: 1 / math.cos((a % (math.pi / 3)) - math.pi / 6) * .93
    a = now(); b = BRASS()
    lathe('pipe', [(1.0, -.95), (1.02, -.9), (1.02, .75), (.98, .8)], b, 36, 25, hexa, caps=False)
    for z in (-.80, .0, .72):
        lathe('band', [(1.0, z - .13), (1.12, z - .11), (1.12, z + .11), (1.0, z + .13)], IRON(), 36, 25, hexa, caps=False)
        for i in range(6):
            an = math.pi / 3 * i + math.pi / 6; ball('rivet', .06, b, (1.06 * math.cos(an), 1.06 * math.sin(an), z), seg=8)
    lathe('in', [(.0001, .45), (.96, .45), (.96, .47), (.0001, .47)], soot(), 24)
    if torn:
        for i in range(6):
            an = math.pi / 3 * (i + .5); c, s = math.cos(an), math.sin(an)
            sweep('petal', [(.95 * c, .95 * s, .7), (1.15 * c, 1.15 * s, 1.0), (1.42 * c, 1.42 * s, 1.15)], [.45, .30, .03], b, 8, .12, (c, s, 0), 40)
    else:
        for k in range(-3, 4):
            w = math.sqrt(max(.05, .92 - (k * .27) ** 2)); tube('bar', [(k * .27, -w, .70), (k * .27, w, .70)], .05, IRON()); tube('bar', [(-w, k * .27, .66), (w, k * .27, .66)], .05, IRON())
    return now() - a


model('pipe_wall')(lambda: upright(brass_pipe(False), (0, -.25, 3.25)))
model('pipe_wall_torn')(lambda: (upright(brass_pipe(True)), fit((-1.5, -1.4, -1.5), (1.4, 1.4, 1.5), 'all')))
model('pipe_floor_torn')(lambda: (brass_pipe(True), fit((-1.7, -1.5, -1.2), (1.8, 1.5, 1.5), 'all')))


@model('grate_floor')
def _():
    hexa = lambda a: 1 / math.cos((a % (math.pi / 3)) - math.pi / 6) * .93
    lathe('rim', [(.80, .0), (1.12, .0), (1.12, .22), (1.05, .28), (.82, .28), (.80, .20)], BRASS(), 36, 25, hexa, caps=False)
    lathe('in', [(.0001, .05), (.9, .05), (.9, .07), (.0001, .07)], tm('ember', 1.3, .7), 24)
    for k in range(-2, 3):
        w = math.sqrt(.78 - (k * .28) ** 2); tube('bar', [(k * .28, -w, .20), (k * .28, w, .20)], .05, IRON()); tube('bar', [(-w, k * .28, .17), (w, k * .28, .17)], .05, IRON())


def spike_post(k=1.0):
    lathe('post', [(.20, -1.29), (.27, -1.24), (.27, -1.05), (.22, -1.0), (.22, 1.0), (.27, 1.05), (.27, 1.24), (.20, 1.30)], tm('sand', 1.3, .8, .7, 0, .9), 8, 25)
    for z in (-1.14, 0, 1.14):
        torus('band', .25, .05, BRASS(), (0, 0, z), seg=20)
    for j, z in enumerate((-.85, -.45, -.05, .35, .75)):
        for t in (-.9, 0, .9):
            a = now(); spike(.24, .10, STEEL(), IRON()); s = now() - a      # out towards the game's +x
            put(s, (0, 0, .42)); put(s, rot=(0, -math.pi / 2, 0)); put(s, (0, 0, z + (.18 if t else 0)), (0, 0, t))


model('spike_post')(lambda: spike_post())
model('spike_post_loose')(lambda: (spike_post(), put(now(), rot=(math.radians(27), 0, 0))))


TRAPS = {n for n in MODELS if n not in _before and not n.startswith(('vent', 'fire_head'))}      # painted dark enough already: the game's lamps do the rest
