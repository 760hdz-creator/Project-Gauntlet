"""The skin of the upper arm belongs to the arm bone, up to the armpit.

The finish takes skin behind the arm for hair (head bone) and the armpit softening gives the front of the arm to the chest. When the
arm rises, that skin stays behind: a drawn-out web under a thin arm. repair() finds the arm's own skin by walking up the mesh from the
elbow inside a tube round the arm, and gives it to the arm; the change to the chest lies on a slanted plane from armpit to shoulder top.
"""
import numpy as np

import os

SLANT = float(os.environ.get("SLANT", 0.2))        # how far the border leans: more = the armpit corner stays with the chest
ARMS = (("L_SHOULD", "L_ELBO"), ("R_SHOULD", "R_ELBO"))


def repair(v, w, e, names, joints, rigid):
    """v: A-pose positions, joints: A-pose joints. Returns new weights and a mask of the arms' skin."""
    w, skin = w.copy(), np.zeros(len(v), bool)
    low = [i for i, b in enumerate(names) if b in ("HEAD", "NECK")]
    chest = next(names.index(b) for b in ("CHEST_SE", "UPPERTOR", "TORSO_SEC") if b in names)
    for s, el in ARMS:
        if s not in names or el not in names:
            continue
        i, k = names.index(s), names.index(el)
        S, E = joints[i], joints[k]
        d = E - S
        L = np.linalg.norm(d)
        t = (v - S) @ d / L ** 2
        r = np.linalg.norm(v - S - t[:, None] * d, axis=1) / L
        own = (w[:, i] + w[:, k] > 0.85) & ~rigid & (r < 0.45)
        c, x = [], []
        for a in np.arange(0.6, 1.0, 0.05):                       # the middle line of the flesh above the elbow
            m = own & (t > a) & (t < a + 0.05)
            if m.sum() > 8:
                c.append((v[m].min(0) + v[m].max(0)) / 2)
                x.append(a + 0.025)
        if len(c) < 4:
            print("armskin: %s no free arm found" % s)
            continue
        f = np.polyfit(x, np.array(c), 1)
        f[0] = 0.5 * f[0] + 0.5 * d                                # half the bone's direction: a short piece of flesh gives a rough line
        f[1] = np.mean(c, 0) - f[0] * np.mean(x)
        q = v - (f[1] + t[:, None] * f[0])
        r = np.linalg.norm(q, axis=1)
        m = own & (t > 0.6) & (t < 0.95)
        R = np.median(r[m])
        lim = R * (1.6 + 1.2 * np.clip(0.8 - t, 0, 0.6) / 0.6)
        zone = (r < lim) & (t > -0.25) & (t < 1.0) & ~rigid
        reach = m & zone
        ez = e[zone[e[:, 0]] & zone[e[:, 1]]]
        while True:
            n = reach.sum()
            reach[ez[reach[ez[:, 1]], 0]] = True
            reach[ez[reach[ez[:, 0]], 1]] = True
            if reach.sum() == n:
                break
        inward = np.array([-np.sign(S[0]), 0.0, 0.0])
        inward -= inward @ f[0] * f[0] / (f[0] @ f[0])
        inward /= np.linalg.norm(inward)
        h = np.clip(q @ inward / (1.3 * R), -1, 1.6)
        z = np.clip((t - SLANT * h) / 0.4, 0, 1)
        z = z * z * (3 - 2 * z) * np.clip((2.4 - q @ inward / R) / 0.7, 0, 1)      # the flank below the armpit stays with the chest
        a = np.where(reach, np.maximum(z * (1 - w[:, k]), w[:, i]), w[:, i])
        old = w.copy()
        j = np.where(reach & (z > 0.02))[0]
        o = w[j].copy()
        o[:, chest] += o[:, low].sum(1)
        o[:, low] = 0
        o[:, [i, k]] = 0
        free = 1 - a[j] - w[j, k]
        g = o.sum(1)
        o[g < 1e-6, chest] = 1
        o *= (free / np.maximum(o.sum(1), 1e-9))[:, None]
        o[:, i], o[:, k] = a[j], w[j, k]
        w[j] = o
        skin[j] = True
        dg = np.maximum(np.bincount(e.ravel(), minlength=len(v)), 1)[:, None]
        for _ in range(4):                                          # an even change at the rim of the zone
            n = np.zeros_like(w)
            np.add.at(n, e[:, 0], w[e[:, 1]])
            np.add.at(n, e[:, 1], w[e[:, 0]])
            w[j] = 0.5 * w[j] + 0.5 * (n / dg)[j]
        w[j] /= w[j].sum(1, keepdims=True)
        print("armskin: %s radius %.2f, %d vertices of the arm, head's share %.2f -> 0, arm's share %.2f -> %.2f" % (
            s, R, len(j), old[j][:, low].sum(1).mean(), old[j, i].mean(), w[j, i].mean()))
    return w, skin
