"""fit_align.py <render_color.png> <raw.png> [--full]: moves a painted view so that its outline lies on the render's outline.

ChatGPT / Gemini sometimes return the picture slightly smaller or shifted. The outline masks of both pictures (background =
what is connected to the picture border) are matched with an affine move (scale, shift, slight shear; no local bending),
the raw picture is replaced and the original kept as <raw>_noalign.png. Nothing is written when the match does not improve."""
import sys, os
import cv2, numpy as np

def mask(im):
    bg = min((im[y, x].astype(int) for y, x in ((4, 4), (4, -5), (-5, 4), (-5, -5))), key=lambda c: c.max() - c.min())     # greyest corner: a hand may lie in one
    near = (np.abs(im.astype(int) - bg).sum(2) <= 40).astype(np.uint8)
    _, lab = cv2.connectedComponents(near, connectivity=4)
    e = np.unique(np.concatenate([lab[0], lab[:, 0], lab[:, -1]]))
    return (~np.isin(lab, e[e > 0])).astype(np.float32)

o, g = cv2.imread(sys.argv[1]), cv2.imread(sys.argv[2]); R = o.shape[0]
G = cv2.resize(g, (R, R), interpolation=cv2.INTER_AREA if g.shape[0] >= R else cv2.INTER_CUBIC)
S = 512; f = R / S; mo, mg = mask(o), mask(G)
a = cv2.GaussianBlur(cv2.resize(mo, (S, S), interpolation=cv2.INTER_AREA), (0, 0), 3)
b = cv2.GaussianBlur(cv2.resize(mg, (S, S), interpolation=cv2.INTER_AREA), (0, 0), 3)
W = np.eye(2, 3, dtype=np.float32)
_, W = cv2.findTransformECC(a, b, W, cv2.MOTION_AFFINE, (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 300, 1e-7), None, 5)
W[:, 2] *= f
A = cv2.warpAffine(G, W, (R, R), flags=cv2.INTER_CUBIC | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_REPLICATE)
d0, d1 = (np.abs(mo - mg).sum() / mo.sum() * 100, np.abs(mo - mask(A)).sum() / mo.sum() * 100)
print("ALIGN: outline %.2f %% -> %.2f %%, matrix %s" % (d0, d1, np.round(W, 3).tolist()))
if d1 < d0:
    k = sys.argv[2].replace(".png", "_noalign.png")
    if not os.path.exists(k): cv2.imwrite(k, g)
    cv2.imwrite(sys.argv[2], A)
