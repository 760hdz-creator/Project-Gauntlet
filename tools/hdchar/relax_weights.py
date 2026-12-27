"""Step 2 of bl_relax.py: solve bone weights so no edge of the skin grows or shrinks much in any animation frame.

    python relax_weights.py <io.npz> [--keep 0.02] [--steps 500]

Every edge longer than 1.12 times or shorter than 0.7 times its A-pose length costs; so does every step away from the old
weights (--keep). A vertex may only use bones its surroundings use. At most four bones a vertex.
"""
import argparse
import numpy as np
import torch

import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import armskin  # noqa: E402

p = argparse.ArgumentParser()
p.add_argument("io")
p.add_argument("--keep", type=float, default=0.02)
p.add_argument("--steps", type=int, default=500)
p.add_argument("--noarm", action="store_true", help="leave the arm skin's bones as they are (armskin.py)")
p.add_argument("--thick", type=float, default=8, help="price of a limb that gets thinner than 0.88 or thicker than 1.15 times its A-pose measure (struts through the limb)")
p.add_argument("--even", type=float, default=0, help="points at a shoulder closer together than about this move alike (no teeth from long thin triangles in the armpit)")
p.add_argument("--tidy", type=float, default=0, help="smooth torn rims: vertices further than this share of their edges from the middle of their neighbours")
a = p.parse_args()
d = dict(np.load(a.io))
dev = "cuda"
from scipy.sparse import coo_matrix  # noqa: E402
from scipy.sparse.csgraph import connected_components  # noqa: E402
_, part = connected_components(coo_matrix((np.ones(len(d["e"])), d["e"].T), shape=(len(d["w"]),) * 2), directed=False)
one = d["w"].argmax(1)
hard = np.zeros(len(part), bool)
for k_ in np.unique(part):                                       # a loose piece held by one bone (shield, wand, bone, knob) stays as it is
    m = part == k_
    if m.sum() > 30 and len(np.unique(one[m])) == 1 and d["w"][m].max(1).min() > 0.98:
        hard |= m
        print("relax: hard piece of %d vertices on %s" % (m.sum(), d["names"][one[m][0]]))
d["rigid"] = d["rigid"] | hard
# Knight, Dwarf, Sorceress and Jester have a second set of bone names. Arms only: with the legs, thickness ties tear the Sorceress's skirt
ALIAS = {"LEFTU#0": "L_SHOULD", "LEFTL#0": "L_ELBO", "LEFTHAND": "L_WRIST", "RIGHT#0": "R_SHOULD", "RIGHT#2": "R_ELBO", "RIGHTHAN": "R_WRIST"}
if "LEFTU#0" in [str(x) for x in d["names"]]:
    d["names"] = np.array([ALIAS.get(str(x), str(x)) for x in d["names"]])
if not a.noarm:
    d["w"], d["arm"] = armskin.repair(d["v"], d["w"], d["e"], [str(x) for x in d["names"]], d["joints"], d["rigid"])
T = lambda x, t=torch.float32: torch.tensor(x, dtype=t, device=dev)
V, W0, E, A, F = T(d["v"]), T(d["w"]), T(d["e"], torch.long), T(d["amat"]), T(d["frames"])
n, nb = W0.shape
used = (W0.max(0).values > 0).nonzero()[:, 0]
W0, A, F = W0[:, used], A[used], F[:, used]
names = [str(x) for x in d["names"]]
if a.tidy:
    dg = torch.bincount(E.reshape(-1), minlength=n).clamp_min(1).float()[:, None]
    ring = lambda x: torch.zeros_like(x).index_add_(0, E[:, 0], x[E[:, 1]]).index_add_(0, E[:, 1], x[E[:, 0]]) / dg
    el = (V[E[:, 0]] - V[E[:, 1]]).norm(dim=1)[:, None]
    ml = torch.zeros(n, 1, device=dev).index_add_(0, E[:, 0], el).index_add_(0, E[:, 1], el) / dg
    rough = ((V - ring(V)).norm(dim=1, keepdim=True) / ml.clamp_min(1e-6) > a.tidy).float()
    keep = torch.tensor(d["rigid"], device=dev)
    for b in ("HEAD", "WRIST", "HAND", "LEFTHAND", "RIGHTHAN", "ANKLE", "FOOT"):          # face, fists and feet keep their shape
        for k_, nm in enumerate(names):
            if b in nm:
                keep = keep | (T(d["w"])[:, k_] > 0.5)
    z = (torch.zeros_like(rough).index_add_(0, E[:, 0], rough[E[:, 1]]).index_add_(0, E[:, 1], rough[E[:, 0]]) + rough).clamp_max(1) * 0.7
    z = torch.maximum(z, 0.6 * rough) * (~keep)[:, None]
    V1 = V.clone()
    for _ in range(12):
        V1 = V1 + z * (0.6 * (ring(V1) - V1))
    print("relax: tidy, %d rough vertices, moved up to %.3f" % (int((rough[:, 0] * ~keep).sum()), (V1 - V).norm(dim=1).max()))
    m_ = V1 - V
    V1 = V + m_ * (0.08 / m_.norm(dim=1, keepdim=True).clamp_min(1e-9)).clamp_max(1)
    V = V1
    d["v1"] = V1.cpu().numpy()
L0 = (V[E[:, 0]] - V[E[:, 1]]).norm(dim=1).clamp_min(1e-5)


def struts():
    """Pairs of vertices on opposite sides of a limb: from every vertex straight inwards to the skin across."""
    from scipy.spatial import cKDTree
    v, f = V.cpu().numpy(), d["f"]
    fn = np.cross(v[f[:, 1]] - v[f[:, 0]], v[f[:, 2]] - v[f[:, 0]])
    nr = np.zeros_like(v)
    for k in range(3):
        np.add.at(nr, f[:, k], fn)
    nr /= np.linalg.norm(nr, axis=1, keepdims=True) + 1e-12
    limb = np.zeros(n)
    for k_, nm in enumerate(names):
        if any(b in nm for b in ("SHOUL", "ELB", "ARM", "KNE", "HIP", "LEG", "THIGH", "UPP", "WRIST")):
            limb += d["w"][:, k_]
    i = np.where((limb > 0.15) & ~d["rigid"])[0]
    kd, to = cKDTree(v), np.full(n, -1)
    far = 0.13 * np.ptp(v[:, 2])
    for t in np.arange(0.03, far, 0.02):
        j = i[to[i] < 0]
        r, h = kd.query(v[j] - nr[j] * t, k=4)
        for q in range(4):
            hit = (to[j] < 0) & (r[:, q] < 0.025) & ((nr[j] * nr[h[:, q]]).sum(1) < -0.6)
            to[j[hit]] = h[hit, q]
    i = np.where(to >= 0)[0]
    # slits: skin that faces other skin across a narrow gap at a shoulder (a fold of the generated mesh) stays beside it
    sh = np.zeros(n)
    for k_, nm in enumerate(names):
        if "SHOUL" in nm:                                     # not at the hips: a skirt would stick to the legs
            sh += d["w"][:, k_]
    head = names.index("HEAD") if "HEAD" in names else None
    fr = np.where((sh > 0.02) & ~d["rigid"])[0]
    ac = np.full(n, -1)
    for t in np.arange(0.01, 0.21, 0.01):
        j = fr[ac[fr] < 0]
        r, h = kd.query(v[j] + nr[j] * t, k=8)
        for q in range(8):
            g = v[h[:, q]] - v[j]
            lg = np.linalg.norm(g, axis=1)
            hit = (ac[j] < 0) & (r[:, q] < 0.02 + 0.3 * t) & ((nr[j] * nr[h[:, q]]).sum(1) < -0.4) & ((g * nr[j]).sum(1) > 0.5 * lg) & ~d["rigid"][h[:, q]]
            if head is not None:                                    # hair lies loose on the shoulder
                hit &= (d["w"][h[:, q], head] < 0.3) & (d["w"][j, head] < 0.3)
            ac[j[hit]] = h[hit, q]
    k = np.where(ac >= 0)[0]
    return np.stack([i, to[i]], 1), np.stack([k, ac[k]], 1)


_b, _s = struts()
print("relax: %d ties across slits" % len(_s))
slit = T(np.r_[np.zeros(len(_b)), np.ones(len(_s))], torch.bool)
B2 = T(np.concatenate([_b, _s]), torch.long)
S0 = (V[B2[:, 0]] - V[B2[:, 1]]).norm(dim=1).clamp_min(1e-3)
S0 = torch.where(slit, S0.clamp_min(0.06), S0)
print("relax: %d struts, limb thickness %.2f" % (len(B2), S0.median()))
Lm = L0.mean()
deg = torch.bincount(E.reshape(-1), minlength=n).clamp_min(1).float()[:, None]


def spread(x):
    return torch.zeros_like(x).index_add_(0, E[:, 0], x[E[:, 1]]).index_add_(0, E[:, 1], x[E[:, 0]]) / deg


def lengths(W, fr):
    B = torch.einsum("nb,bij->nij", W, A)
    X = torch.linalg.solve(B[:, :3, :3], (V - B[:, :3, 3])[..., None])[..., 0]
    X = torch.cat([X, torch.ones(n, 1, device=dev)], 1)
    P = torch.einsum("nb,fbij,nj->fni", W, F[fr][:, :, :3], X)
    global thin
    thin = (P[:, B2[:, 0]] - P[:, B2[:, 1]]).norm(dim=2) / S0
    return (P[:, E[:, 0]] - P[:, E[:, 1]]).norm(dim=2)


def thickness():
    """price of the last lengths() call per frame"""
    return a.thick * (torch.relu(0.88 - thin) ** 2 * ~slit + 0.5 * torch.relu(thin - 1.15) ** 2).sum(1)


def cost(L):
    return torch.relu(L - 1.12 * L0) ** 2 + 0.5 * torch.relu(0.7 * L0 - L) ** 2


def score(W):
    """(sum over frames of the extra length of edges over 2.2 times, worst extra length, cost per frame)"""
    s, m, c, pinch = [], [], [], []
    with torch.no_grad():
        for k in range(0, len(F), 24):
            L = lengths(W, slice(k, k + 24))
            x = torch.where((L > 2.2 * L0) & (L > 0.07), L - L0, torch.zeros_like(L))
            s.append(x.sum(1)); m.append(x.max(1).values); c.append((cost(L) / (L0 * Lm)).sum(1) + thickness())
            pinch.append(((thin < 0.65) & ~slit).float().sum(1))
    return torch.cat(s), torch.cat(m), torch.cat(c), torch.cat(pinch)


wide = W0.clone()
for _ in range(12):
    wide = 0.5 * wide + 0.5 * spread(wide)
ok = wide > 2e-3
s0, m0, c0, p0 = score(W0)
rigid = T(d["rigid"], torch.bool)
tight = torch.ones(n, 1, device=dev)
if "HEAD" in [str(d["names"][int(u)]) for u in used]:
    h = [str(d["names"][int(u)]) for u in used].index("HEAD")
    tight[W0[:, h] > 0.97] = 20                                     # the face stays one stiff piece
Z = torch.log(W0.clamp_min(1e-4) * 0.98 + 0.02 * wide / wide.sum(1, keepdim=True)).detach()
g = torch.Generator(device=dev).manual_seed(1)
c = c0.clone()


def solve(Z, ok, steps, lr):
    global c
    Z = Z.clone().requires_grad_(True)
    opt = torch.optim.Adam([Z], lr=lr)
    for t in range(steps):
        if t % 100 == 99:
            c = score(W.detach())[2]
        pick = torch.multinomial(c / c.sum() + 0.3 / len(c), min(len(c), 20), generator=g)
        W = torch.softmax(Z.masked_fill(~ok, -30.0), 1)
        W = torch.where(rigid[:, None], W0, W)
        loss = ((cost(lengths(W, pick)) / (L0 * Lm)).sum() + thickness().sum()) / len(pick)
        loss = loss + a.keep * (tight * (W - W0) ** 2).sum() + 0.1 * a.keep * ((W[E[:, 0]] - W[E[:, 1]]) ** 2).sum()
        opt.zero_grad(); loss.backward(); opt.step()
        for q in opt.param_groups:
            q["lr"] = lr * (1 - 0.9 * t / steps)
    return W.detach(), Z.detach()


W, Z = solve(Z, ok, a.steps, 0.05)
top = torch.zeros_like(ok).scatter_(1, W.topk(min(4, W.shape[1]), 1).indices, True) & (W > 0.01)
W, Z = solve(torch.log(W.clamp_min(1e-4)), top, a.steps // 2, 0.02)
W = torch.where(top | rigid[:, None], W, torch.zeros_like(W))
W = W / W.sum(1, keepdim=True)
if a.even:
    from scipy.spatial import cKDTree
    _v, _w = V.cpu().numpy(), W.cpu().numpy()
    un = [names[int(u)] for u in used]
    s_ = np.stack([_w[:, un.index(b)] if b in un else np.zeros(n) for b in ("L_SHOULD", "R_SHOULD")], 1).max(1)
    hd_ = _w[:, un.index("HEAD")] if "HEAD" in un else np.zeros(n)
    fr = np.where((s_ > 0.02) & (hd_ < 0.3) & ~d["rigid"])[0]
    free = (hd_ < 0.3) & ~d["rigid"]
    kd = cKDTree(_v[free])
    fi = np.where(free)[0]
    area = np.bincount(d["f"].ravel(), np.repeat(np.linalg.norm(np.cross(_v[d["f"][:, 1]] - _v[d["f"][:, 0]], _v[d["f"][:, 2]] - _v[d["f"][:, 0]]), axis=1), 3), minlength=n) + 1e-6
    J_ = d["joints"]
    for _ in range(2):
        new = _w.copy()
        for x, ne in zip(fr, kd.query_ball_point(_v[fr], 2 * a.even)):
            ne = fi[ne]
            g_ = np.exp(-((_v[ne] - _v[x]) ** 2).sum(1) / (2 * (a.even * 0.7) ** 2)) * area[ne]
            new[x] = (g_[:, None] * _w[ne]).sum(0) / g_.sum()
        _w = new
    _w[np.arange(n)[:, None], np.argsort(-_w, 1)[:, 4:]] = 0
    W = T(_w / _w.sum(1, keepdims=True))
s1, m1, c1, p1 = score(W)
print("relax: stretch %.0f -> %.0f, worst edge %.2f -> %.2f, cost %.0f -> %.0f, weights moved: mean %.3f, over 0.2 at %d of %d vertices" % (
    s0.sum(), s1.sum(), m0.max(), m1.max(), c0.mean(), c1.mean(), (W - W0).abs().sum(1).mean() / 2, int(((W - W0).abs().sum(1) / 2 > 0.2).sum()), n))
o = torch.argsort(-s1)[:6].tolist()
print("relax: pinched struts (under 0.65) a frame %.1f -> %.1f, worst frame %d -> %d" % (p0.mean(), p1.mean(), p0.max(), p1.max()))
print("relax: worst frames now " + ", ".join("%s %.1f" % (d["tag"][i], s1[i]) for i in o))
full = np.zeros((n, nb))
full[:, used.cpu().numpy()] = W.cpu().numpy()
d["w1"] = full
np.savez(a.io, **d)
