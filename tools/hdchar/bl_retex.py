"""Copy an HD blend with other texture files and, for a rigid part, a stretched lower end.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_retex.py <in hd.blend> <out hd.blend> <texture folder>
        [--stretch z0,zfrom,zto]

Every image of the blend whose file name exists in <texture folder> is read from there instead (a tier's base
colour on the same body, hd_tierpaint.py). --stretch: vertices below height z0 are scaled in z about z0 so that
zfrom lands on zto (a longer loincloth flap in a higher tier, same mesh otherwise). Bind pose = object space.
"""
import os
import sys

import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    src, out, folder = args[:3]
    bpy.ops.wm.open_mainfile(filepath=src)
    n = 0
    for im in bpy.data.images:
        if not im.filepath:
            continue
        p = os.path.join(folder, os.path.basename(bpy.path.abspath(im.filepath)))
        if os.path.exists(p):
            im.filepath = p
            im.reload()
            n += 1
    st = C.opt(args, "--stretch")
    if st:
        z0, za, zb = (float(x) for x in st.split(","))
        k = (z0 - zb) / (z0 - za)
        for o in bpy.data.objects:
            if o.type == 'MESH' and o.name.startswith("HD_"):
                for v in o.data.vertices:
                    if v.co.z < z0:
                        v.co.z = z0 + (v.co.z - z0) * k
                o.data.update()
    bpy.ops.wm.save_as_mainfile(filepath=out)
    C.log("%d images now read from %s" % (n, folder))
    return "saved " + out


if "bl_retex.py" in " ".join(sys.argv):
    C.main(run)
