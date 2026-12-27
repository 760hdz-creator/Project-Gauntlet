"""Texture layout for a triangle mesh with xatlas. Called by bl_hd_prepare.py --fine (runs in the 3d-gen venv).

    uv_atlas.py <in.npz: v (n,3), f (m,3)> <out.npy: uv per face corner (m,3,2), 0..1>
"""
import sys

import numpy as np
import xatlas

d = np.load(sys.argv[1])
f = d["f"].astype(np.uint32)
at = xatlas.Atlas()
at.add_mesh(d["v"].astype(np.float32), f)
c = xatlas.ChartOptions()
c.max_iterations = 3
c.max_cost = 6.0          # larger charts than the default 2.0: fewer seams through painted areas
p = xatlas.PackOptions()
p.resolution = 4096
p.padding = 6
p.bilinear = True
at.generate(c, p)
vm, ind, uv = at[0]
assert len(ind) == len(f)
order = np.asarray(vm)[np.asarray(ind)]
assert (order == f).all(), "xatlas changed the corner order"
np.save(sys.argv[2], np.asarray(uv)[np.asarray(ind)])
print("charts %d, atlas %d x %d, pages %d, filled %.1f %%" % (at.chart_count, at.width, at.height, at.atlas_count, at.utilization * 100 if np.isscalar(at.utilization) else 0))
