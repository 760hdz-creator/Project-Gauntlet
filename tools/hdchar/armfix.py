"""The upper arm of an HD model turns about the model's own shoulder, not about the game's joint.

The game's shoulder joints lie outside and above the drawn shoulders. An arm that turns about them swings its flesh out of the
body: long, thin, sagging upper arms. fix() replaces the matrix of each shoulder bone: our shoulder point stays on the chest,
the elbow stays where the game has it, so forearm, hand and weapon do not move. The upper arm may grow or shrink by LIM only;
what is left moves the shoulder point (as a real shoulder does). runtime/src/hdmesh.c does the same sum.
"""
import numpy as np

LIM = (0.88, 1.12)
ARMS = (("L_SHOULD", "L_ELBO"), ("R_SHOULD", "R_ELBO"))


def pivots(v, w, names, joints):
    """v: rest positions, w: weights, joints: rest positions of the bones. {shoulder: our shoulder point (rest)}: the middle line
    of the arm's flesh, taken between 45 and 90 % of the upper arm, continued to the place beside the game's joint."""
    out = {}
    for s, e in ARMS:
        if s not in names or e not in names:
            continue
        S, E = joints[names.index(s)], joints[names.index(e)]
        d = E - S
        t = (v - S) @ d / (d @ d)
        r = np.linalg.norm(v - S - t[:, None] * d, axis=1) / np.linalg.norm(d)
        own = w[:, names.index(s)] + w[:, names.index(e)] > 0.6
        c, x = [], []
        for a in np.arange(0.45, 0.9, 0.05):
            m = own & (t > a) & (t < a + 0.05) & (r < 0.45)
            if m.sum() > 8:
                q = v[m]
                c.append((q.min(0) + q.max(0)) / 2)
                x.append(a)
        if len(c) < 5:
            continue
        c = np.array(c)
        k = np.polyfit(x, c, 1)
        a0, dr = k[1], k[0] / np.linalg.norm(k[0])
        p = a0 + ((S - a0) @ dr) * dr
        o = p - S
        out[s] = S + o * min(1.0, 0.45 * np.linalg.norm(d) / max(np.linalg.norm(o), 1e-9))
    return out


def turn(a, b):
    """rotation that takes direction a to direction b"""
    c = a @ b
    x = np.cross(a, b)
    k = np.array([[0, -x[2], x[1]], [x[2], 0, -x[0]], [-x[1], x[0], 0]])
    return np.eye(3) + k + k @ k / max(1 + c, 1e-3)


def fix(M, names, parents, joints, piv):
    """M: (bones, 4, 4) matrices rest position -> posed position. Returns a copy with new shoulder matrices."""
    M = np.array(M, np.float64)
    for s, e in ARMS:
        if s not in piv:
            continue
        i, p, E = names.index(s), piv[s], joints[names.index(e)]
        c = parents[i]
        A, B = M[i].copy(), M[c]
        e1 = A[:3, :3] @ E + A[:3, 3]
        p1 = B[:3, :3] @ p + B[:3, 3]
        u0, u1 = E - p, e1 - p1
        l0, l1 = np.linalg.norm(u0), np.linalg.norm(u1)
        d1 = u1 / l1
        k = float(np.clip(l1 / l0, *LIM))
        R = turn(A[:3, :3] @ u0 / l0, d1) @ A[:3, :3]
        G = (np.eye(3) + (k - 1) * np.outer(d1, d1)) @ R
        M[i, :3, :3] = G
        M[i, :3, 3] = e1 - G @ E
    return M
