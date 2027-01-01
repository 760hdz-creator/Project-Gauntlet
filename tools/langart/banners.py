"""French and German words for the pick-up banners (STATIC pictures, 512 x 256 in HD): one see-through patch a banner and language.
usage: banners.py <work dir> <out dir> [fr] [de].  work dir: S_<number>_hd.png, font.png (HD letter sheet), fonts/*.ttf (Google Fonts, OFL).
The French treasure banner (ban_44.png) is made of the banner's own letters and was drawn apart. Out: assets/HUDs; alpha as in the texture packs, 128 = solid."""
import sys, os, numpy as np, cv2
from PIL import Image, ImageDraw, ImageFont
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import letters as T
U = 4
UNC, MET, CIN, CAE, BAN, GEL = 'UncialAntiqua-Regular.ttf', 'Metamorphous-Regular.ttf', 'Cinzel.ttf', 'CaesarDressing-Regular.ttf', 'Bangers-Regular.ttf', 'Gelasio-Italic.ttf'
# number: font, colour top, colour bottom, rim/glow colour, its size and strength, shadow (dx dy colour) or None, extra weight, slant, how the old word is found
#         boxes of the old words, room for the new ones (x0 y0 x1 y1 a line), French lines, German lines
pale, gold = (226, 255, 222), (196, 186, 22)
B = {
 4: dict(f=CIN, c=(pale, (205, 240, 200)), g=((20, 190, 40), 5, 1.0), w=2, drip=1, how='all', old=[(226, 70, 466, 226)], room=[(228, 78, 468, 126), (228, 146, 468, 200)], fr=['FRUIT', 'EMPOISONNÉ'], de=['GIFTIGES', 'OBST']),
 5: dict(f=CIN, c=(pale, (205, 240, 200)), g=((20, 190, 40), 5, 1.0), w=2, drip=1, how='all', old=[(234, 70, 468, 238)], room=[(232, 78, 468, 126), (232, 146, 468, 200)], fr=['VIANDE', 'EMPOISONNÉE'], de=['GIFTIGES', 'FLEISCH']),
 94: dict(f=MET, c=((226, 196, 118), (160, 126, 66)), g=((150, 120, 70), 15, .5), sh=(3, 4, (62, 30, 14)), w=7, tex=1, how='all', old=[(287, 70, 494, 188), (304, 36, 496, 222)], room=[(292, 104, 482, 156)], fr=['FERRAILLE'], de=['SCHROTT']),
 101: dict(f=MET, c=(pale, (196, 232, 196)), g=((190, 200, 60), 6, .8), w=5, how='all', old=[(240, 18, 466, 236)], room=[(238, 46, 474, 110), (238, 142, 474, 206)], fr=['PORTE-', 'CLÉS'], de=['SCHLÜSSEL-', 'BUND']),
 109: dict(f=None, c=((240, 240, 226), (214, 206, 206)), g=((170, 20, 40), 5, .9), w=2, how='all', old=[(310, 80, 494, 152)], room=[(312, 88, 490, 142)], fr=['Magie'], de=['Magie']),
 112: dict(f=BAN, c=((212, 200, 40), (190, 160, 14)), g=((60, 16, 4), 3, .9), sh=(3, 3, (170, 24, 10)), w=1, slant=.12, how='hue', old=[(84, 16, 112, 78), (91, 70, 117, 97), (104, 16, 342, 106)], room=[(108, 26, 346, 98)], fr=['VIANDE'], de=['FLEISCH']),
 125: dict(f=MET, c=((222, 214, 230), (168, 150, 178)), g=((70, 30, 64), 3, .8), w=3, how='pale', old=[(140, 18, 318, 80), (168, 94, 374, 158)], room=[(138, 28, 330, 74), (150, 102, 376, 150)], fr=['PIERRE', 'DE RUNE'], de=['RUNEN-', 'STEIN']),
 24: dict(f=None, c=((214, 196, 40), (186, 160, 16)), g=((20, 12, 30), 4, .9), w=0, slant=.16, how='gold', old=[(120, 16, 402, 98)], room=[(112, 26, 404, 92)], fr=['PIÈCES'], de=['MÜNZEN']),
 31: dict(f=MET, c=((96, 232, 206), (60, 196, 176)), g=((6, 60, 60), 4, .9), w=3, how='teal', old=[(176, 12, 460, 94)], room=[(178, 24, 462, 86)], fr=['CRISTAL'], de=['KRISTALL']),
 43: dict(f=CAE, c=((150, 250, 40), (90, 210, 24)), g=((10, 40, 6), 3, .9), sh=(2, 3, (150, 50, 20)), w=5, how='lime', old=[(128, 12, 352, 110)], room=[(136, 24, 342, 102)], fr=[], de=['OBST']),
 44: dict(f=UNC, c=((196, 214, 14), (170, 190, 6)), g=((24, 4, 20), 4, .9), w=3, spark=1, how='lime', old=[(104, 14, 460, 98)], room=[(116, 26, 452, 72)], fr=[], de=['SCHATZ']),
 45: dict(f=None, c=((206, 206, 34), (180, 170, 12)), g=((24, 4, 20), 4, .9), w=1, how='gold', old=[(142, 18, 378, 92), (144, 98, 282, 162)], room=[(144, 32, 340, 80), (144, 104, 300, 152)], fr=['icône', 'dorée'], de=['goldene', 'Ikone']),
 99: dict(f=MET, c=(pale, (196, 232, 196)), g=((190, 200, 60), 6, .8), w=5, how='all', old=[(258, 90, 472, 206)], room=[(252, 112, 478, 186)], fr=['CLÉ'], de=['SCHLÜSSEL'], room_de=[(194, 146, 490, 206)]),
 102: dict(f=None, c=((214, 210, 40), (184, 170, 14)), g=((16, 8, 20), 4, .9), w=0, slant=.16, how='gold', old=[(32, 20, 478, 84)], room=[(40, 32, 474, 78)], fr=['OBJETS DE LÉGENDE'], de=['LEGENDÄRE OBJEKTE']),
 162: dict(f=GEL, c=((248, 244, 226), (226, 214, 196)), g=((170, 16, 16), 6, 1.0), w=3, how='all', old=[(214, 22, 452, 82), (228, 76, 424, 138)], room=[(212, 32, 462, 74), (216, 86, 452, 128)], fr=['OBJETS', 'SPÉCIAUX'], de=['SPEZIAL-', 'OBJEKTE'])}

def old_word(img, d):
    """where the old word is: all of its box, or the pixels of its colour and their dark rim"""
    r, g, b = (img[..., i].astype(int) for i in range(3)); mx = img.max(2).astype(int); how = d['how']; f = np.zeros(mx.shape, np.uint8)
    k = dict(all=mx >= 0, gold=(r > 78) & (g > 66) & (b < .62 * np.minimum(r, g)), lime=(g > 85) & (b < .6 * g), teal=(g > 90) & (b > 70) & (r < .8 * g), pale=(mx > 92) & (img.min(2) > .62 * mx),
             hue=((r > 92) & (g > 78) & (b < 80)) | ((r > 95) & (g < 60) & (b < 60)))[how].astype(np.uint8)
    for x0, y0, x1, y1 in d['old']:
        q = k[y0:y1, x0:x1]
        if how != 'all':
            n, l, st, _ = cv2.connectedComponentsWithStats(q); q = np.isin(l, [i for i in range(1, n) if st[i, 4] > 40]).astype(np.uint8); q = cv2.dilate(q, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (9, 9)))
        f[y0:y1, x0:x1] |= q
    return f

def mask(s, d, W, H, lang, fonts, cap):
    """one line, at U times the size, as big as its room lets it be"""
    if d['f'] is None:
        k, b = T.word(s, 1.0 * U * cap / 100, 4, np.random.default_rng(3)); top = b - int(cap * U)
    else:
        f = ImageFont.truetype(os.path.join(fonts, d['f']), 100)
        try: f.set_variation_by_axes([700])
        except Exception: pass
        x0, y0, x1, y1 = f.getbbox('H'); f = f.font_variant(size=int(100 * cap * U / (y1 - y0)))
        try: f.set_variation_by_axes([700])
        except Exception: pass
        w = int(f.getlength(s)) + 80; im = Image.new('L', (w, int(cap * U * 2.6))); base = int(cap * U * 1.7); ImageDraw.Draw(im).text((40, base), s, font=f, fill=255, anchor='ls', stroke_width=int(min(d.get('w', 0), 2) if 'Ü' in s else d.get('w', 0))); k = np.asarray(im).astype(np.float32) / 255; top = base - int(cap * U); b = base
    if d.get('slant'):
        M = np.float32([[1, -d['slant'], d['slant'] * b], [0, 1, 0]]); e = int(d['slant'] * b) + 8; k = cv2.warpAffine(np.pad(k, ((0, 0), (e, e))), M, (k.shape[1] + 2 * e, k.shape[0]))
    xs = np.where(k.max(0) > .3)[0]; k = k[:, xs[0]:xs[-1] + 1]
    return k, b

def paint(img, d, lines, lang, fonts):
    rng = np.random.default_rng(5); h, w = img.shape[:2]; f = old_word(img, d); fl = img.astype(np.float32)
    if d['how'] == 'all':                                                     # smooth ground from round the box
        mx = img.max(2); src = ((f == 0) & (mx < 74)).astype(np.float32); src[:26] = 0; src[226:] = 0; src[:, :20] = 0; src[:, 488:] = 0
        near = cv2.dilate(f, np.ones((141, 141), np.uint8)); src *= near; den = cv2.GaussianBlur(src, (0, 0), 42) + 1e-5; p = cv2.GaussianBlur(fl * src[..., None], (0, 0), 42) / den[..., None]; soft = 7.0
    else: p = cv2.inpaint(img, f, 5, cv2.INPAINT_TELEA).astype(np.float32); p = cv2.GaussianBlur(p, (0, 0), 1.5); soft = 1.2
    p += rng.normal(size=p.shape[:2])[..., None] * 1.6; A = np.clip(cv2.GaussianBlur(f.astype(np.float32), (0, 0), soft), 0, 1); base = fl * (1 - A[..., None]) + p * A[..., None]
    C = cv2.resize(base.astype(np.float32), None, fx=U, fy=U, interpolation=cv2.INTER_CUBIC); K = np.zeros(C.shape[:2], np.float32); shade = np.zeros(C.shape[:2], np.float32)
    caps = []; rooms = d.get('room_' + lang, d['room']); slim = {}
    for s, (x0, y0, x1, y1) in zip(lines, rooms):
        cap = y1 - y0; k, b = mask(s, d, w, h, lang, fonts, cap); full = (x1 - x0) * U / k.shape[1]; slim[s] = max(.84, min(1, full)); caps.append(min(cap, cap * full / slim[s]))   # a long word is set a little narrower first
    small = max(min(caps), .62 * max(caps))                                    # two lines: about one size
    for s, (x0, y0, x1, y1), c0 in zip(lines, rooms, caps):
        cap = min(c0, small * 1.25); k, b = mask(s, d, w, h, lang, fonts, cap); k = cv2.resize(k, None, fx=slim[s], fy=1, interpolation=cv2.INTER_AREA); by = int(((y0 + y1) / 2 + cap / 2) * U) - b; bx = int((x0 + x1) / 2 * U - k.shape[1] / 2)
        ys = max(0, -by); k = k[ys:]; by += ys; k = k[:C.shape[0] - by]; v = K[by:by + k.shape[0], bx:bx + k.shape[1]]; np.maximum(v, k[:, :v.shape[1]], out=v)
        yy = (np.arange(C.shape[0]) - ((y0 + y1) / 2 - cap / 2) * U) / (cap * U); o = (np.arange(C.shape[0]) > (y0 - 30) * U) & (np.arange(C.shape[0]) < (y1 + 16) * U); shade[o] = np.clip(yy[o], 0, 1)[:, None]
    col, rad, am = d['g']; gl = np.clip(cv2.GaussianBlur(K, (0, 0), rad * U * .55) * 2.1, 0, 1)
    if d.get('drip'):                                                          # the poison runs down from the letters
        run = np.zeros_like(K); xs = np.where(K.max(0) > .5)[0]
        for x in rng.choice(xs, 26, replace=False):
            ys = np.where(K[:, x] > .5)[0]; y = int(rng.choice(ys)); cv2.line(run, (int(x), y), (int(x), min(run.shape[0] - 90, y + int(rng.uniform(14, 40) * U))), float(rng.uniform(.4, .9)), int(rng.integers(4, 9)))
        gl = np.maximum(gl, cv2.GaussianBlur(run, (0, 0), 3.5))
    gl = (gl * am)[..., None]; C = C * (1 - gl) + np.array(col, np.float32) * gl; ext = gl[..., 0].copy()
    if d.get('sh'):
        dx, dy, sc = d['sh']
        for i in range(1, 7):
            q = cv2.warpAffine(K, np.float32([[1, 0, dx * U * i / 6], [0, 1, dy * U * i / 6]]), (K.shape[1], K.shape[0]))[..., None]; C = C * (1 - q) + np.array(sc, np.float32) * q; ext = np.maximum(ext, q[..., 0])
    n = cv2.GaussianBlur(rng.normal(size=K.shape).astype(np.float32), (0, 0), 10); n /= n.std(); t = 1 + .05 * n
    if d.get('tex'): m = cv2.GaussianBlur(rng.normal(size=K.shape).astype(np.float32), (0, 0), 3.5); t = np.clip(1 + .30 * m / m.std(), .45, 1.5)
    edge = np.clip(cv2.GaussianBlur(K, (0, 0), 5) * 2 - 1, 0, 1); ink = np.array(d['c'][0], np.float32) * (1 - shade[..., None]) + np.array(d['c'][1], np.float32) * shade[..., None]
    C = C * (1 - K[..., None]) + np.clip(ink * (t * (.80 + .20 * edge))[..., None], 0, 255) * K[..., None]; ext = np.maximum(ext, K)
    if d.get('spark'):
        xs = np.where(K.max(0) > .5)[0]; cy = int((d['room'][0][1] + 6) * U)
        for px, py, r in ((xs[0] + .30 * (xs[-1] - xs[0]), cy, 90), (xs[-1] - 20, cy + 130, 100)):
            Y, X = np.mgrid[0:C.shape[0], 0:C.shape[1]].astype(np.float32); X -= px; Y -= py; v = np.exp(-(X * X + Y * Y) / 242)
            for a, l, ww in ((48, 1, 5), (137, 1, 5), (3, .55, 2.5), (92, .75, 2.5)):
                th = np.deg2rad(a); u = X * np.cos(th) + Y * np.sin(th); z = Y * np.cos(th) - X * np.sin(th); tap = np.clip(1 - np.abs(u) / (r * l), 0, 1); v = np.maximum(v, np.clip(1.4 - np.abs(z) / (ww * tap + .01), 0, 1) * np.clip(tap * 2.2, 0, 1))
            v = v[..., None]; C = C * (1 - v) + np.array((236, 240, 150), np.float32) * v; ext = np.maximum(ext, v[..., 0])
    o = cv2.resize(np.clip(C, 0, 255).astype(np.float32), (w, h), interpolation=cv2.INTER_AREA); A = np.maximum(A, np.clip(cv2.resize(ext, (w, h), interpolation=cv2.INTER_AREA) * 1.6, 0, 1)); A[A < .015] = 0
    q = np.dstack([o, A * 128]).round().astype(np.uint8); q[q[..., 3] == 0] = 0; return q

if __name__ == '__main__':
    W, O = sys.argv[1:3]; T.load(W + '/font.png')
    for lang in sys.argv[3:] or ('fr', 'de'):
        os.makedirs(f'{O}/{lang}', exist_ok=True)
        for n, d in B.items():
            if d[lang]: Image.fromarray(paint(np.asarray(Image.open(f'{W}/S_{n}_hd.png').convert('RGB')), d, d[lang], lang, W + '/fonts')).save(f'{O}/{lang}/ban_{n}.png', optimize=True)
