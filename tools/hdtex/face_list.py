"""List of the HUD portrait faces (PLAYERS banks, 128x64, 16 colours) with a prompt per character class, for redraw.py.

    python tools/hdtex/face_list.py out/hdsrc faces.txt
    python tools/hdtex/redraw.py out/hdsrc out/hdpack --only faces.txt --force --strength 0.75 --cn 0.4 --blur 8 --correct 0.3
"""
import os
import sys
S = sys.argv[1]
SUB = {'ARC': 'a beautiful elf archer woman with long hair and large hoop earrings', 'DWF': 'a gruff dwarf with a big beard and bushy eyebrows',
       'FAL': 'a fierce falcon bird head with a sharp beak and feathers', 'HYE': 'a snarling hyena head with pointed ears',
       'JAC': 'a jackal head with tall pointed ears', 'JES': 'a jester wearing a mask and a fool cap',
       'KNI': 'a knight in a steel helmet with a visor', 'MED': 'a medusa woman with snakes for hair',
       'MIN': 'a minotaur bull head with horns', 'OGR': 'a brutish ogre with a heavy jaw',
       'SOR': 'a mysterious sorceress woman with long flowing hair', 'TIG': 'a tigress cat woman head with stripes',
       'UNI': 'a unicorn horse head with a single horn', 'VAL': 'a valkyrie woman in a winged helmet',
       'WAR': 'a fierce long-haired barbarian warrior', 'WIZ': 'an old wizard with a long beard', 'SUM': 'an old wizard with a long beard and a wide pointed hat'}
rows = [l.split('	') for l in open(os.path.join(S, 'manifest.tsv'), encoding='utf-8').read().splitlines()[1:]]
out = open(sys.argv[2], 'w', encoding='utf-8')
n = 0
for r in rows:
    if r[5].startswith('PLAYERS/') and r[1] == '128' and r[2] == '64' and r[3] in ('22', '10'):
        b = r[5].split(',')[0].split('/')
        c = 'SUM' if b[2:] == ['SUM'] else b[1]
        line = '%s\tghostly face of %s, faint pale green engraving on dark weathered stone, detailed realistic face, soft shading, fantasy game texture\n' % (r[0], SUB[c])
        out.write(line)
        n += 1
print(n, 'face textures')
