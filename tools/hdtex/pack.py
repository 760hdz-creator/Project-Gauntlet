"""Build the HD pack from its layers: one zip with a flat "textures" folder, and optionally one with the HD movies.

usage: python tools/hdtex/pack.py <out folder> --layers out/hdpack_fx out/hdpack_gen out/hdpack --hud <install>/HUDs [--movies out/hdmovies]
The HD HUD art (--hud: bar.png, bar_arc.png, bar_iron.png, font.png, font.txt) goes into the textures zip's hud/ folder:
tools/gt_hdget.py unpacks the bar to <install>/HUDs/Classic.
The first layer that has a texture wins, as with GT_HDTEX=a;b;c. Only texture files (hash names, *.png) are taken;
a file with PNG metadata stops the build. Zip entries carry a fixed date and no owner.
"""
import argparse
import os
import re
import zipfile

NAME = re.compile(r'^[0-9a-f]{1,16}(-[0-9a-f]{1,16})?-[0-9a-f]{1,8}\.png$')
HERE = os.path.dirname(os.path.abspath(__file__))
README = """Project Gauntlet HD textures

Put the "textures" folder next to the game's exe (the folder you installed Project Gauntlet to), or pick it in the
launcher under RECOMP SETTINGS > HD TEXTURES. The optional "movies" folder goes to the same place.

You need your own copy of Gauntlet Dark Legacy. See ATTRIBUTION.md for the models that were used.
"""


def add(z, src, name):
    zi = zipfile.ZipInfo(name, (2026, 1, 1, 0, 0, 0))
    zi.compress_type = zipfile.ZIP_STORED   # PNG and JPEG data does not shrink further
    with open(src, 'rb') as f, z.open(zi, 'w', force_zip64=True) as o:
        data = f.read()
        if name.endswith('.png'):
            for tag in (b'tEXt', b'iTXt', b'zTXt', b'eXIf'):
                if tag in data[:4096]:
                    raise SystemExit('metadata in ' + src)
        o.write(data)


def docs(z):
    z.writestr(zipfile.ZipInfo('README.txt', (2026, 1, 1, 0, 0, 0)), README)
    add(z, os.path.join(HERE, 'ATTRIBUTION.md'), 'ATTRIBUTION.md')


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--layers', nargs='+', required=True)
    ap.add_argument('--movies')
    ap.add_argument('--hud', required=True, help='folder with the HD HUD art')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    pick = {}
    for d in a.layers:
        n = 0
        for f in os.listdir(d):
            if NAME.match(f) and f not in pick:
                pick[f] = os.path.join(d, f)
                n += 1
        print('%s: %d textures' % (d, n))
    hud = [(next((p for p in (os.path.join(a.hud, 'Classic', f), os.path.join(a.hud, f)) if os.path.exists(p)), os.path.join(a.hud, f)), 'hud/' + f) for f in ('bar.png', 'bar_arc.png', 'bar_iron.png', 'font.png', 'font.txt')]
    jobs = [('ProjectGauntlet-HD-Textures.zip', [(p, 'textures/' + f) for f, p in sorted(pick.items())] + hud)]
    if a.movies:
        mv = sorted(f for f in os.listdir(a.movies) if f.endswith('.gtm') and not f.endswith('_old.gtm'))
        jobs.append(('ProjectGauntlet-HD-Movies.zip', [(os.path.join(a.movies, f), 'movies/' + f) for f in mv]))
    for name, files in jobs:
        dst = os.path.join(a.out, name)
        with zipfile.ZipFile(dst + '.tmp', 'w') as z:
            docs(z)
            for p, n in files:
                add(z, p, n)
        os.replace(dst + '.tmp', dst)
        print('%s: %d files, %.2f GB' % (name, len(files), os.path.getsize(dst) / 1e9))


if __name__ == '__main__':
    main()
