"""armless_views.py <character folder> <gtm file> <out picture> [texture name]
The body WITHOUT its arms, seen from front, left, back and right (one row): shows paint that a limb's picture left on
the body behind it (a fist on the hip, a bracer on the cloak). Arm bones are found by name in the .gtm file, whose
bone order is that of work/weights.npy."""
import os, re, struct, subprocess, sys, tempfile
import cv2, numpy as np
d, gtm, out = sys.argv[1:4]
texn = sys.argv[4] if len(sys.argv) > 4 else "basecolor.png"
ARM = re.compile(r"^(L_SHOULD|L_ELBO|L_WRIST|R_SHOULD|R_ELBO|R_WRIST|LEFTU#0|LEFTL#0|LEFTHAND|RIGHT#0|RIGHT#2|RIGHTHAN|RHEND)$")
def arm_columns(gtm):
    b = open(gtm, "rb").read(); n = struct.unpack_from("<I", b, 4)[0]
    names = [b[16 + i * 56:32 + i * 56].split(b"\0")[0].decode() for i in range(n)]
    return [i for i, x in enumerate(names) if ARM.match(x)]
if __name__ == "__main__":
    obj = os.path.join(d, "work", "lod0_apose.obj")
    W = np.load(os.path.join(d, "work", "weights.npy")); arm = W[:, arm_columns(gtm)].sum(1) > 0.5
    L = open(obj).read().splitlines(); keep = []
    for l in L:
        if l.startswith("f "):
            if any(arm[int(q.split("/")[0]) - 1] for q in l.split()[1:4]):
                continue
        keep.append(l)
    v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
    body = v[~arm]; top = body[:, 2].max(); cx = float(np.median(body[:, 0])); cy = float(np.median(body[:, 1]))
    tmp = tempfile.mkdtemp(); o2 = os.path.join(tmp, "armless.obj"); open(o2, "w").write("\n".join(keep))
    size = top * 0.62; cz = top * 0.52
    subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), "hd_headviews.py"), "render", o2,
                    os.path.join(d, "work", texn), tmp, "--headz", "%.2f" % (top * 0.8), "--res", "900", "--size", "%.3f" % size,
                    "--centre=%.3f,%.3f,%.3f" % (cx, cy, cz), "--views", "front,left,back,right"], check=True, stdout=subprocess.DEVNULL)
    row = np.hstack([cv2.imread(os.path.join(tmp, n + "_color.png")) for n in ("front", "left", "back", "right")])
    cv2.putText(row, os.path.basename(d.rstrip("/\\")), (12, 34), cv2.FONT_HERSHEY_SIMPLEX, 1.0, (0, 0, 0), 2, cv2.LINE_AA)
    cv2.imwrite(out, row, [cv2.IMWRITE_JPEG_QUALITY, 88])
    print(os.path.basename(d), "arm vertices", int(arm.sum()))
