"""armless_obj.py <character folder> <gtm file> <obj out>: work/lod0_apose.obj without the faces of the arms
(vertices and UVs keep their numbers, so a bake onto this obj paints the same texture). Prints the body's middle
and the hands' height: 'CENTRE x,y,z'."""
import os, sys
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from armless_views import arm_columns
d, gtm, out = sys.argv[1:4]
W = np.load(os.path.join(d, "work", "weights.npy")); arm = W[:, arm_columns(gtm)].sum(1) > 0.5
L = open(os.path.join(d, "work", "lod0_apose.obj")).read().splitlines()
keep = [l for l in L if not (l.startswith("f ") and any(arm[int(q.split("/")[0]) - 1] for q in l.split()[1:4]))]
os.makedirs(os.path.dirname(out), exist_ok=True); open(out, "w").write("\n".join(keep) + "\n")
v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
hz = float(v[arm][:, 2].min()) + 0.25
print("CENTRE %.3f,%.3f,%.3f" % (np.median(v[~arm][:, 0]), np.median(v[~arm][:, 1]), hz))
