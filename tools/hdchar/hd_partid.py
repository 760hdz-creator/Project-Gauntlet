"""Rule-made base colour for a rigid cloth part: material ID from the ORIGINAL part, detail from 3D position.

    <3d-gen venv python> tools/hdchar/hd_partid.py <lod0_apose.obj> <original_part.npz> <painted basecolor.png>
        <out basecolor.png> [--size 2048] [--bias 0.03] [--weave 1]

Why: the painted views give a soft texture for a small part (Warrior tunic: 376 px in a 1536 view), yellow runs
over the edge of the linen flap, and repainting an enlarged crop does not add resolution (Warrior NOTES, pass h).
The original part has one material per cloth (Warrior TUNIC_FU: material 0 = linen flap, 1 = yellow weave), so the
cloth of every texel is known: it is the material of the nearest original triangle (--bias prefers material 0,
the flap, which lies in front of the wrap). The border is then as sharp as the texture.
Colour = the cloth's own colour (mean of its original texture) x the painted texture's brightness (folds, shade,
blurred) x a weave drawn from the 3D position (height and angle around the part), so it has no seams and does not
depend on the UV layout. The weave is INVENTED detail (rule, not original art).
--weave: material numbers drawn as woven leather strips; every other material is cloth (threads, folds).
<original_part.npz>: tris (n,3,3), mats (n), img0, img1 (bind pose, same space as the obj).
"""
import argparse

import cv2
import numpy as np


def load_obj(path):
    v, vt, f = [], [], []
    for l in open(path):
        p = l.split()
        if not p:
            continue
        if p[0] == "v":
            v.append([float(x) for x in p[1:4]])
        elif p[0] == "vt":
            vt.append([float(x) for x in p[1:3]])
        elif p[0] == "f":
            c = [x.split("/") for x in p[1:]]
            for k in range(1, len(c) - 1):
                f.append([(int(c[0][0]) - 1, int(c[0][1]) - 1), (int(c[k][0]) - 1, int(c[k][1]) - 1),
                          (int(c[k + 1][0]) - 1, int(c[k + 1][1]) - 1)])
    return np.array(v), np.array(vt), np.array(f)


def raster_positions(v, vt, f, size):
    pos = np.zeros((size, size, 3), np.float32)
    cov = np.zeros((size, size), bool)
    for tri in f:
        P = v[tri[:, 0]]
        U = vt[tri[:, 1]] * [size, size]
        U[:, 1] = size - U[:, 1]
        x0, y0 = np.floor(U.min(0)).astype(int) - 1
        x1, y1 = np.ceil(U.max(0)).astype(int) + 1
        x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, size - 1), min(y1, size - 1)
        if x1 < x0 or y1 < y0:
            continue
        xs, ys = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        d = (U[1, 1] - U[2, 1]) * (U[0, 0] - U[2, 0]) + (U[2, 0] - U[1, 0]) * (U[0, 1] - U[2, 1])
        if abs(d) < 1e-9:
            continue
        a = ((U[1, 1] - U[2, 1]) * (xs - U[2, 0]) + (U[2, 0] - U[1, 0]) * (ys - U[2, 1])) / d
        b = ((U[2, 1] - U[0, 1]) * (xs - U[2, 0]) + (U[0, 0] - U[2, 0]) * (ys - U[2, 1])) / d
        c = 1 - a - b
        m = (a >= -0.02) & (b >= -0.02) & (c >= -0.02)
        if not m.any():
            continue
        p = a[..., None] * P[0] + b[..., None] * P[1] + c[..., None] * P[2]
        sub = pos[y0:y1 + 1, x0:x1 + 1]
        sub[m] = p[m]
        cov[y0:y1 + 1, x0:x1 + 1] |= m
    return pos, cov


def tri_dist(p, tris):
    """Distance of points (n,3) to triangles (m,3,3): (n,m). Ericson, closest point on triangle."""
    a, b, c = tris[None, :, 0], tris[None, :, 1], tris[None, :, 2]
    p = p[:, None, :]
    ab, ac, ap = b - a, c - a, p - a
    d1, d2 = (ab * ap).sum(-1), (ac * ap).sum(-1)
    bp = p - b
    d3, d4 = (ab * bp).sum(-1), (ac * bp).sum(-1)
    cp = p - c
    d5, d6 = (ab * cp).sum(-1), (ac * cp).sum(-1)
    va, vb, vc = d3 * d6 - d5 * d4, d5 * d2 - d1 * d6, d1 * d4 - d3 * d2
    den = np.maximum(va + vb + vc, 1e-12)
    v, w = vb / den, vc / den
    q = a + ab * v[..., None] + ac * w[..., None]                       # inside the face
    def seg(o, e, t):
        return o + e * np.clip(t, 0, 1)[..., None]
    t_ab = d1 / np.maximum(d1 - d3, 1e-12)
    t_ac = d2 / np.maximum(d2 - d6, 1e-12)
    t_bc = (d4 - d3) / np.maximum((d4 - d3) + (d5 - d6), 1e-12)
    inside = (va >= 0) & (vb >= 0) & (vc >= 0)
    cands = np.stack([seg(a, ab, t_ab), seg(a, ac, t_ac), seg(b, c - b, t_bc)], 0)
    de = np.linalg.norm(cands - p[None], axis=-1).min(0)
    df = np.linalg.norm(q - p, axis=-1)
    return np.where(inside, df, de)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("obj")
    ap.add_argument("part")
    ap.add_argument("painted")
    ap.add_argument("out")
    ap.add_argument("--size", type=int, default=2048)
    ap.add_argument("--bias", type=float, default=0.03)
    ap.add_argument("--weave", default="1")
    a = ap.parse_args()
    S = a.size
    v, vt, f = load_obj(a.obj)
    d = np.load(a.part)
    pos, cov = raster_positions(v, vt, f, S)
    idx = np.argwhere(cov)
    pts = pos[cov].astype(np.float64)
    ids = [int(m) for m in np.unique(d["mats"])]
    weave = [int(x) for x in a.weave.split(",")]
    dist = np.empty((len(ids), len(pts)))
    for k, m in enumerate(ids):
        tm = d["tris"][d["mats"] == m]
        for s in range(0, len(pts), 40000):
            dist[k, s:s + 40000] = tri_dist(pts[s:s + 40000], tm).min(1)
        if m not in weave:
            dist[k] -= a.bias                                           # cloth lies in front of the weave
    order = np.sort(dist, 0)
    win = dist.argmin(0)
    edge = np.clip((order[1] - order[0]) / 0.012, 0, 1) if len(ids) > 1 else np.ones(len(pts))
    cols = np.array([np.percentile(d["img%d" % m][..., :3].reshape(-1, 3), 78, axis=0) for m in ids])
    is_weave = np.isin(np.array(ids)[win], weave)
    linen = np.zeros((S, S), np.float32)
    linen[cov] = ~is_weave
    base = np.zeros((S, S, 3), np.float32)
    base[cov] = cols[win] * (0.82 + 0.18 * edge)[:, None]               # a thin dark line where two cloths meet
    painted = cv2.imread(a.painted)[..., ::-1].astype(np.float32) / 255
    painted = cv2.resize(painted, (S, S), interpolation=cv2.INTER_AREA)
    lum = cv2.GaussianBlur(painted @ np.array([0.3, 0.59, 0.11], np.float32), (0, 0), S / 400)
    shade = np.ones((S, S), np.float32)
    for m in (linen > 0.5, (linen <= 0.5) & cov):
        if m.any():
            shade[m] = np.clip(lum[m] / max(np.median(lum[m]), 1e-3), 0.55, 1.25)
    # weave from the 3D position: height z and arc length around the part's vertical axis
    c = (v.min(0) + v.max(0)) / 2
    r = np.median(np.linalg.norm(v[:, :2] - c[:2], axis=1))
    arc = np.arctan2(pos[..., 1] - c[1], pos[..., 0] - c[0]) * r
    z = pos[..., 2]
    row = z / 0.055                                                     # yellow: leather strips, brick pattern
    colu = arc / 0.11 + 0.5 * np.floor(row)
    fr, fc = row - np.floor(row), colu - np.floor(colu)
    groove = np.minimum(np.minimum(fr, 1 - fr) / 0.10, np.minimum(fc, 1 - fc) / 0.05)
    strip = 0.62 + 0.38 * np.clip(groove, 0, 1) ** 0.6
    strip *= 0.94 + 0.06 * np.sin(2 * np.pi * fr) * np.sign(np.sin(np.pi * np.floor(colu)) + 0.5)
    thread = 0.93 + 0.07 * np.sin(2 * np.pi * z / 0.011) * np.sin(2 * np.pi * arc / 0.011)   # linen threads
    fold = 0.96 + 0.04 * np.sin(2 * np.pi * arc / 0.09 + 3 * np.sin(z * 4))
    pattern = np.where(linen > 0.5, thread * fold, strip)
    out = np.clip(base * (shade * pattern)[..., None], 0, 1)
    out[~cov] = 0
    # grow the islands into the gutters so mip maps do not pick up black
    img = (out * 255).astype(np.uint8)
    hole = (~cov).astype(np.uint8)
    img = cv2.inpaint(cv2.resize(img, (S // 2, S // 2)), cv2.resize(hole, (S // 2, S // 2), interpolation=cv2.INTER_NEAREST), 4, cv2.INPAINT_TELEA)
    img = cv2.resize(img, (S, S), interpolation=cv2.INTER_LINEAR)
    fin = (out * 255).astype(np.uint8)
    fin[~cov] = img[~cov]
    cv2.imwrite(a.out, fin[..., ::-1])
    print("texels %d, materials %s, share %s, colours %s" % (len(pts), ids, (np.bincount(win, minlength=len(ids)) / len(pts)).round(2), cols.round(2).tolist()))


if __name__ == "__main__":
    main()
