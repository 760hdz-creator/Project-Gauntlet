"""French and German names for the ten realm maps: one see-through patch a realm and language (our lettering and the parchment
painted over the old words), laid over the game's own picture by runtime/src/hdtex.c. usage: maps.py <work dir> <out dir> [fr] [de]
work dir: M_<level>.png (2048 x 1536, the four HD tiles together) and font.png (the HD letter sheet). Out: assets/HUDs; alpha as in the texture packs, 128 = solid."""
import sys, os, json, numpy as np, cv2
from PIL import Image
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import letters as T
K = 2048 / 1640
SIZE = dict(t=1.30, b=.85, m=.68, s=.60)
# realm: (old word's box x0 y0 x1 y1, its base line, size, French, German, the room it has x0 x1); in 1/1640 of the width. None: stays as it is
R = dict(
 A=[((500, 90, 1088, 218), 210, 't', 'CHÂTEAU', 'BURG', (480, 1100)), ((160, 352, 478, 414), 401, 's', 'Cour', 'Burghof', (150, 480)), ((583, 322, 893, 390), 380, 's', 'Caserne', 'Kaserne', (583, 885)),
    ((1200, 603, 1515, 668), 655, 's', 'Trésor', 'Schatzkammer', (1185, 1512)), ((225, 825, 492, 896), 876, 's', 'Donjon', 'Folterkammer', (150, 495)), ((1243, 840, 1502, 902), 886, 's', 'Armurerie', 'Waffenkammer', (1212, 1508))],
 B=[((112, 132, 993, 282), 255, 't', 'MONTAGNE', 'BERGE', (128, 1060)), ((456, 506, 632, 578), 562, 's', 'Falaises', 'Klippen', (440, 720)), ((210, 640, 364, 717), 701, 's', 'Pic', 'Gipfel', (215, 385)),
    ((690, 810, 885, 882), 869, 's', 'Vallée', 'Tal', (695, 900)), ((1045, 711, 1201, 771), 758, 's', 'Grotte', 'Höhle', (1050, 1250)), ((1133, 532, 1365, 601), 582, 's', 'Caverne', 'Grotte', (1138, 1430)),
    ((1165, 378, 1482, 462), 445, 'b', None, 'Drache', (1170, 1480))],
 C=[((408, 72, 1012, 218), 202, 't', 'DÉSERT', 'WÜSTE', (400, 1020)), ((420, 362, 694, 434), 421, 's', 'Pyramide', 'Pyramide', (395, 700)), ((800, 462, 975, 522), 512, 's', 'Tombe', 'Grab', (800, 1010)),
    ((185, 585, 402, 650), 635, 's', None, 'Tempel', (180, 410)), ((558, 640, 730, 714), 706, 's', 'Ruines', 'Ruinen', (545, 770)), ((1206, 810, 1434, 888), 875, 'b', 'Génie', None, (1200, 1470))],
 D=[((412, 102, 1048, 272), 236, 't', 'FORÊT', 'WALD', (420, 1050)), ((598, 375, 892, 442), 428, 's', None, 'Äste', (600, 890)), ((833, 480, 985, 552), 534, 's', 'Arbre', 'Baum', (830, 1020)),
    ((1036, 418, 1330, 496), 482, 'm', 'Reine', 'Spinnen-', (1036, 1420)), ((1106, 494, 1360, 566), 553, 'm', 'Spider', 'königin', (1090, 1440)), ((88, 692, 313, 760), 747, 's', 'Marais', 'Sumpf', (95, 312)),
    ((1290, 806, 1492, 882), 870, 's', 'Racines', 'Wurzeln', (1268, 1508))],
 E=[((422, 102, 1072, 238), 226, 't', None, 'TEMPEL', (420, 1075)), ((178, 382, 396, 456), 434, 's', None, 'Tempel', (170, 410)), ((1113, 672, 1287, 740), 728, 's', 'Autel', None, (1100, 1300))],
 F=[((136, 512, 388, 606), 600, 't', 'LES', 'DIE', (100, 400)), ((82, 596, 900, 722), 705, 't', 'ENFERS', 'UNTERWELT', (88, 868)), ((848, 140, 1020, 195), 186, 's', 'Portes', 'Tore', (840, 1060)),
    ((478, 792, 694, 856), 843, 's', 'Trône', 'Thron', (480, 700))],
 G=[((545, 108, 1100, 232), 200, 't', None, 'PROVINZ', (545, 1100)), ((306, 222, 484, 284), 270, 's', 'Ville', 'Stadt', (300, 500)), ((960, 430, 1257, 484), 474, 's', 'Mausolée', None, (950, 1290)),
    ((676, 655, 950, 720), 702, 's', 'Cimetière', 'Friedhof', (655, 990)), ((418, 805, 594, 870), 855, 's', 'Champs', 'Felder', (415, 660))],
 H=[((536, 98, 1120, 222), 210, 't', 'BATAILLE', 'SCHLACHT', (480, 1180)), ((556, 530, 770, 590), 580, 's', 'Tours', 'Türme', (560, 770)), ((1098, 585, 1492, 642), 631, 's', 'Citadelle de Garm', 'Garms Zitadelle', (1075, 1525)),
    ((193, 822, 472, 884), 874, 's', 'Tranchées', 'Gräben', (160, 520)), ((840, 842, 1097, 904), 891, 's', 'Forteresse', 'Festung', (820, 1130))],
 I=[((433, 118, 1144, 242), 214, 't', 'DOMAINE DE GLACE', 'EISLAND', (385, 1180)), ((1068, 462, 1302, 528), 513, 's', None, 'Spalte', (1070, 1300)), ((208, 822, 377, 892), 875, 's', None, 'Lager', (190, 385)),
    ((698, 822, 1084, 890), 876, 's', 'Caverne du Yeti', 'Yetis Grotte', (640, 1095))],
 J=[((608, 118, 1122, 242), 230, 't', 'RÊVES', 'TRAUMWELT', (560, 1180)), ((153, 380, 402, 442), 430, 's', 'Carnaval', 'Karneval', (130, 430)), ((198, 782, 452, 844), 832, 's', 'Terres', 'Gründe', (190, 460)),
    ((548, 515, 727, 570), 561, 's', 'Maison', 'Haus', (545, 760)), ((823, 290, 1130, 354), 341, 's', 'Cauchemar', 'Albtraum', (800, 1138)), ((1188, 832, 1460, 908), 890, 'b', 'Apparition', None, (1120, 1530))],
 K=[((662, 82, 942, 242), 206, 't', 'CIEUX', 'HIMMEL', (500, 925)), ((1180, 165, 1470, 234), 217, 's', 'Chantier', 'Werft', (1170, 1480)), ((1108, 728, 1464, 798), 781, 's', 'Ravitailleur', 'Mutterschiff', (1095, 1500)),
    ((166, 765, 350, 826), 811, 's', 'Flèche', 'Turmspitze', (110, 440)), ((586, 808, 987, 884), 865, 'b', 'Démon de la peste', 'Plagenungeheuer', (500, 1090))])

def paint(img, realm, lang):
    rng = np.random.default_rng(7); M = img.astype(np.float32); A = np.zeros(M.shape[:2], np.float32); todo = []
    f = np.zeros(M.shape[:2], np.uint8)
    for box, yb, size, fr, de, room in R[realm]:
        s = fr if lang == 'fr' else de
        if not s: continue
        x0, y0, x1, y1 = (int(round(v * K)) for v in box); q = M[y0:y1, x0:x1]; g = q.mean(2); dark = np.percentile(g, 2.5)
        bg = cv2.GaussianBlur(cv2.morphologyEx(g, cv2.MORPH_CLOSE, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (61, 61))), (0, 0), 10); bg = np.maximum(bg, dark + 25)
        k = (g < dark + .45 * (bg - dark)).astype(np.uint8); n, l, st, _ = cv2.connectedComponentsWithStats(k); k = np.isin(l, [i for i in range(1, n) if st[i, 4] > 50]).astype(np.uint8)
        ink = np.median(q[g <= np.percentile(g, 6)], 0); grow = 11 if size == 't' else 9
        f[y0:y1, x0:x1] |= cv2.dilate(k, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * grow + 1,) * 2)); todo.append((s, size, yb * K, (x0 + x1) / 2, room, ink))
    p = cv2.inpaint(img, f, 9, cv2.INPAINT_TELEA).astype(np.float32); n = cv2.GaussianBlur(rng.normal(size=M.shape[:2]).astype(np.float32), (0, 0), 2.2); p += (n / n.std() * 1.6)[..., None]
    s_ = cv2.GaussianBlur(f.astype(np.float32), (0, 0), 2); M = M * (1 - s_[..., None]) + p * s_[..., None]; A = np.maximum(A, s_)
    for s, size, yb, cx, (r0, r1), ink in todo:
        gap = 3 if size == 't' else 6; S = SIZE[size]; lo, hi = r0 * K, r1 * K; S = min(S, (hi - lo) / (T.width(s, gap) + 8)); k, b = T.word(s, S, gap, rng); h, w = k.shape
        if size == 't' and any(c in 'ÂÉÊÜÖÄ' for c in s): yb += 10                  # room for the accent under the rolled edge
        x = int(min(max(cx - w / 2, lo), hi - w)); y = int(round(yb - b)); q = M[y:y + h, x:x + w]; sh = cv2.GaussianBlur(k, (0, 0), 5); q *= 1 - .22 * sh[..., None]
        mott = cv2.GaussianBlur(rng.normal(size=k.shape).astype(np.float32), (0, 0), 5); v = (k * .93)[..., None]; q[:] = q * (1 - v) + ink * (1 + .18 * mott / mott.std())[..., None] * v
        a = A[y:y + h, x:x + w]; np.maximum(a, np.clip(cv2.GaussianBlur(k, (0, 0), 4) * 3, 0, 1), out=a)
    A[A < .01] = 0
    return np.dstack([M.clip(0, 255), A * 128]).round().astype(np.uint8)

if __name__ == '__main__':
    W, O = sys.argv[1:3]; T.load(W + '/font.png')
    for lang in sys.argv[3:] or ('fr', 'de'):
        os.makedirs(f'{O}/{lang}', exist_ok=True)
        for r in R:
            if not any(e[3 if lang == 'fr' else 4] for e in R[r]): continue
            p = paint(np.asarray(Image.open(f'{W}/M_{r}.png').convert('RGB')), r, lang); p[p[..., 3] == 0] = 0; Image.fromarray(p).save(f'{O}/{lang}/map_{r}.png', optimize=True)
