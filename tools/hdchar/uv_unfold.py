"""uv_unfold.py <obj in> <obj out> [--zmin 3.4] [--far 0.03] [--maps a.png,b.png,...] [--pad 6] [--quads quads.npy]

The texture layout of a generated model folds over itself in places: two different parts of the surface use the same
texels. On the body nobody sees it (both parts have the same colour). On a repainted head it shows: the Valkyrie's
right ear and the hair behind it shared texels, so ear paint came back as skin-coloured scraps in the hair, in every
bake, whatever the views or the fill.

This finds faces above --zmin whose texels are also used by a face that lies more than --far away on the surface,
takes the smaller patch of each such pair (plus one ring of neighbours) out of its island and moves it, unrotated and
by whole 8-texel steps, to free space in the layout. Vertices and faces stay; only new 'vt' lines are added and the
moved faces point at them. Every map in --maps (any size that divides 4096) gets the moved texels copied to the new
place, in the file itself: keep a copy first. Run it again on its result until it finds no pair (the ring of
neighbours can bring a new, small overlap). --quads (from bl_quads.py): the model file holds quads, each two
triangles of the obj; both move together, else the quad cannot take the new layout (bl_setuv.py). Writes <obj out>.uvmoved.npy (indices of the moved faces).
"""
import argparse
import numpy as np
import cv2
from scipy.sparse import coo_matrix
from scipy.sparse.csgraph import connected_components

T = 4096


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("src"); ap.add_argument("dst")
    ap.add_argument("--zmin", type=float, default=3.4)
    ap.add_argument("--far", type=float, default=0.03)
    ap.add_argument("--pad", type=int, default=6)
    ap.add_argument("--maps", default="")
    ap.add_argument("--quads", default=None)
    a = ap.parse_args()
    lines = open(a.src).read().splitlines()
    v = np.array([[float(x) for x in l.split()[1:4]] for l in lines if l.startswith("v ")])
    vt = np.array([[float(x) for x in l.split()[1:3]] for l in lines if l.startswith("vt ")])
    fl = [i for i, l in enumerate(lines) if l.startswith("f ")]
    fp = [[q.split("/") for q in lines[i].split()[1:]] for i in fl]
    fv = np.array([[int(q[0]) - 1 for q in p] for p in fp])
    ft = np.array([[int(q[1]) - 1 for q in p] for p in fp])
    nf = len(fv)
    px = np.stack([vt[:, 0] * T - 0.5, (1 - vt[:, 1]) * T - 0.5], 1)
    tri = px[ft]
    cen = tri.mean(1, keepdims=True)
    small = np.round(cen + (tri - cen) * 0.75).astype(np.int32)      # shrunk: faces that only share an edge do not count
    A = np.full((T, T), -1, np.int32); B = np.full((T, T), -1, np.int32)
    for i in range(nf):
        cv2.fillConvexPoly(A, small[i], i)
    for i in range(nf - 1, -1, -1):
        cv2.fillConvexPoly(B, small[i], i)
    k = (A != B) & (A >= 0)
    pr = np.unique(np.stack([A[k], B[k]], 1), axis=0)
    fc = v[fv].mean(1)
    pr = pr[(np.linalg.norm(fc[pr[:, 0]] - fc[pr[:, 1]], axis=1) > a.far) & (fc[pr].max(1)[:, 2] > a.zmin)]
    print("face pairs that share texels and lie apart: %d" % len(pr))
    if not len(pr):
        open(a.dst, "w").write("\n".join(lines) + "\n"); np.save(a.dst + ".uvmoved.npy", np.zeros(0, int)); return
    # faces next to each other in the layout (share two texture vertices)
    ed = {}
    for i in range(nf):
        for j in range(3):
            ed.setdefault((min(ft[i, j], ft[i, (j + 1) % 3]), max(ft[i, j], ft[i, (j + 1) % 3])), []).append(i)
    adj = np.array([(p[0], q) for p in ed.values() if len(p) > 1 for q in p[1:]])
    conf = np.zeros(nf, bool); conf[pr.ravel()] = True
    e = adj[conf[adj[:, 0]] & conf[adj[:, 1]]]
    _, comp = connected_components(coo_matrix((np.ones(len(e)), (e[:, 0], e[:, 1])), shape=(nf, nf)), directed=False)
    d1, d2 = tri[:, 1] - tri[:, 0], tri[:, 2] - tri[:, 0]
    area = np.abs(d1[:, 0] * d2[:, 1] - d1[:, 1] * d2[:, 0]) / 2
    carea = np.bincount(comp, weights=area * conf)
    moved = np.zeros(nf, bool)
    for c in sorted(set(comp[conf]), key=lambda c: carea[c]):       # small patches first
        m = (comp == c) & conf
        hit = (m[pr[:, 0]] & ~moved[pr[:, 1]] & ~m[pr[:, 1]]) | (m[pr[:, 1]] & ~moved[pr[:, 0]] & ~m[pr[:, 0]])
        if hit.any():
            moved |= m
    for i, j in pr:                                                  # a patch that overlaps itself: one face of the pair
        if not moved[i] and not moved[j]:
            moved[i if area[i] < area[j] else j] = True
    grow = moved.copy()
    grow[adj[moved[adj[:, 1]], 0]] = True; grow[adj[moved[adj[:, 0]], 1]] = True
    moved = grow
    if a.quads:
        tri_of = {}
        for i in range(nf):
            tri_of[tuple(sorted(fv[i]))] = i
        pairs = []
        for q in np.load(a.quads):
            if q[3] < 0:
                continue
            # a quad is split along one of its two diagonals; a third triangle on three of its corners (a fin beside
            # it, Valkyrie RED) is not part of it
            t = []
            for ka, kb in (([0, 1, 2], [0, 2, 3]), ([0, 1, 3], [1, 2, 3])):
                ka, kb = tuple(sorted(q[ka])), tuple(sorted(q[kb]))
                if ka in tri_of and kb in tri_of:
                    t = [tri_of[ka], tri_of[kb]]
                    break
            if len(t) != 2:
                raise SystemExit("a quad of the model file does not match two triangles of the obj")
            pairs.append(t)
        pairs = np.array(pairs)
        both = moved[pairs].any(1)
        moved[pairs[both].ravel()] = True
    e = adj[moved[adj[:, 0]] & moved[adj[:, 1]]]
    _, comp = connected_components(coo_matrix((np.ones(len(e)), (e[:, 0], e[:, 1])), shape=(nf, nf)), directed=False)
    groups = [np.where((comp == c) & moved)[0] for c in set(comp[moved])]
    print("faces moved: %d in %d patches" % (moved.sum(), len(groups)))
    occ = np.zeros((T, T), np.uint8)
    for i in range(nf):
        cv2.fillConvexPoly(occ, np.round(tri[i]).astype(np.int32), 1)
    occ = cv2.dilate(occ, np.ones((2 * a.pad + 1, 2 * a.pad + 1), np.uint8))
    maps = [(p, cv2.imread(p, cv2.IMREAD_UNCHANGED)) for p in a.maps.split(",") if p]
    srcs = [m.copy() for _, m in maps]
    newvt = []
    ftn = ft.copy()
    for g in sorted(groups, key=lambda g: -area[g].sum()):
        t = tri[g]
        x0, y0 = np.floor(t.reshape(-1, 2).min(0)).astype(int) - a.pad
        x1, y1 = np.ceil(t.reshape(-1, 2).max(0)).astype(int) + a.pad + 1
        w0, h0 = x1 - x0, y1 - y0
        S = np.zeros((T + 1, T + 1), np.int64); S[1:, 1:] = occ.cumsum(0).cumsum(1)
        # a full layout (Sorceress BLU): the patch moves at a smaller scale when it finds no space at its own size
        for scale in (1.0, 0.8, 0.65, 0.5, 0.4, 0.3):
            w, h = int(np.ceil(w0 * scale)), int(np.ceil(h0 * scale))
            gx = np.arange(x0 % 8, T - w, 8); gy = np.arange(y0 % 8, T - h, 8)
            tot = S[gy[:, None] + h, gx[None] + w] - S[gy[:, None], gx[None] + w] - S[gy[:, None] + h, gx[None]] + S[gy[:, None], gx[None]]
            free = np.argwhere(tot == 0)
            if len(free):
                break
        else:
            raise SystemExit("no free space in the layout for a patch of %d x %d texels" % (w0, h0))
        if scale < 1:
            print("patch of %d x %d texels moved at scale %.2f" % (w0, h0, scale))
        dy, dx = int(gy[free[0][0]] - y0), int(gx[free[0][1]] - x0)
        m = np.zeros((T, T), np.uint8)
        for q in t:
            cv2.fillConvexPoly(m, np.round(q).astype(np.int32), 1)
        occ[y0 + dy:y0 + dy + h, x0 + dx:x0 + dx + w] = 1
        ids = np.unique(ft[g])
        new = {int(o): len(vt) + len(newvt) + n for n, o in enumerate(ids)}
        for o in ids:
            # texel position p goes to (x0 + dx) + (p - x0) * scale; p = u * T - 0.5 is not needed exactly: same offset both ways
            px, py = vt[o, 0] * T, (1 - vt[o, 1]) * T
            newvt.append(((x0 + dx + (px - x0) * scale) / T, 1 - (y0 + dy + (py - y0) * scale) / T))
        for i in g:
            ftn[i] = [new[int(o)] for o in ft[i]]
        for (p, img), src in zip(maps, srcs):
            s = T // img.shape[0]
            small_m = m if s == 1 else (cv2.resize(m * 255, (img.shape[1], img.shape[0]), interpolation=cv2.INTER_AREA) > 0).astype(np.uint8)
            mm = cv2.dilate(small_m, np.ones((2 * max(1, a.pad // s - 1) + 1,) * 2, np.uint8))
            if scale < 1:
                off = lambda o, d: (o + d) / s - o / s * scale + 0.5 * scale - 0.5      # texel centres
                M = np.array([[scale, 0, off(x0, dx)], [0, scale, off(y0, dy)]], np.float64); size = (img.shape[1], img.shape[0])
                blur = cv2.GaussianBlur(src, (0, 0), 0.4 / scale)
                put = cv2.warpAffine(blur, M, size, flags=cv2.INTER_LINEAR); on = cv2.warpAffine(mm, M, size, flags=cv2.INTER_NEAREST) > 0
                img[on] = put[on]
                continue
            ys, xs = np.where(mm > 0)
            ok = (ys + dy // s < img.shape[0]) & (xs + dx // s < img.shape[1]) & (ys + dy // s >= 0) & (xs + dx // s >= 0)
            img[ys[ok] + dy // s, xs[ok] + dx // s] = src[ys[ok], xs[ok]]
    out = []
    last_vt = max(i for i, l in enumerate(lines) if l.startswith("vt "))
    fi = {ln: n for n, ln in enumerate(fl)}
    for i, l in enumerate(lines):
        if i in fi and moved[fi[i]]:
            n = fi[i]
            out.append("f " + " ".join("/".join([q[0], str(ftn[n][j] + 1)] + q[2:]) for j, q in enumerate(fp[n])))
        else:
            out.append(l)
        if i == last_vt:
            out += ["vt %.6f %.6f" % t for t in newvt]
    open(a.dst, "w").write("\n".join(out) + "\n")
    np.save(a.dst + ".uvmoved.npy", np.where(moved)[0])
    for p, img in maps:
        cv2.imwrite(p, img)
    print("texture vertices added: %d; maps updated: %d" % (len(newvt), len(maps)))


if __name__ == "__main__":
    main()
