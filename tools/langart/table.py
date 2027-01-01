"""runtime/src/langart_tab.h: which textures of the game get which part of which patch. usage: table.py <work dir>
work dir: maps.json (maps of the disc: the HD file names of the four tiles) and banners.json (banner number: HD file name)."""
import sys, os, json
W = sys.argv[1]; m = json.load(open(W + '/maps.json')); b = json.load(open(W + '/banners.json')); L = []
def line(f, name, x, y):
    t, _, bits = f[:-4].split('-'); L.append('    { 0x%sull, 0x%04X, "%s", %d, %d },' % (t.rjust(16, '0'), int(bits, 16) & 0x3FFF, name, x, y))
for k in sorted(m):
    for f, (x, y) in zip(m[k]['files'], ((0, 0), (1024, 0), (0, 1024), (1024, 1024))): line(f, 'map_' + k[0], x, y)
for k in sorted(b, key=int): line(b[k], 'ban_' + k, 0, 0)
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../runtime/src/langart_tab.h')
open(out, 'w', newline='\n').write('/* Made by tools/langart/table.py: textures with English words in them (the realm maps, the pick-up banners), the patch with the\n'
  ' * translated words (HUDs/<fr|de>/<file>.png, at 4 times the texture\'s size) and the corner of its part. */\n'
  'typedef struct { uint64_t tex0; uint32_t bits; const char *file; uint16_t x, y; } LangArt;\nstatic const LangArt kLangArt[] = {\n' + '\n'.join(L) + '\n};\n'); print(len(L))
