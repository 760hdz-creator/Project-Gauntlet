# front_clamp.py <obj in> <obj out> <zlo> <zhi> <half width> [slack 0.006]
# A spike standing out of the face (Jester: teeth 5 cm proud) is laid back: in the band zlo..zhi, |x - cx| < half width,
# no vertex may stand further forward (-y) than the straight profile between the band's lower and upper edge, which falls
# back to the sides as the face does there. Vertex count, faces and UVs stay.
import sys, numpy as np
src, dst = sys.argv[1:3]; zl, zh, hw = map(float, sys.argv[3:6]); slack = float(sys.argv[6]) if len(sys.argv) > 6 else 0.006
L = open(src).read().splitlines(); v = np.array([[float(q) for q in l.split()[1:4]] for l in L if l.startswith("v ")])
fr = v[:, 1] < np.percentile(v[(v[:, 2] > zl) & (v[:, 2] < zh), 1], 50)
head = fr & (v[:, 2] > zl - .05) & (v[:, 2] < zh + .1); cx = 0.5 * (v[head, 0].min() + v[head, 0].max())
def edge(z, x):                                   # foremost y of the face at height z near |x|
    q = fr & (np.abs(v[:, 2] - z) < 0.02) & (np.abs(np.abs(v[:, 0] - cx) - x) < 0.03)
    return v[q, 1].min() if q.any() else np.inf
xs = np.linspace(0, hw, 6); lo = np.array([edge(zl, x) for x in xs]); hi = np.array([edge(zh, x) for x in xs]); print("cx %.3f" % cx, lo.round(3), hi.round(3))
n = 0; most = 0.
for i in np.where(fr & (v[:, 2] > zl) & (v[:, 2] < zh) & (np.abs(v[:, 0] - cx) < hw))[0]:
    x = abs(v[i, 0] - cx); t = (v[i, 2] - zl) / (zh - zl); lim = (1 - t) * np.interp(x, xs, lo) + t * np.interp(x, xs, hi) - slack
    if v[i, 1] < lim: most = max(most, lim - v[i, 1]); v[i, 1] = lim; n += 1
print("laid back %d vertices, most %.3f" % (n, most)); it = iter(v)
open(dst, "w").write("\n".join("v %.6f %.6f %.6f" % tuple(next(it)) if l.startswith("v ") else l for l in L) + "\n")
