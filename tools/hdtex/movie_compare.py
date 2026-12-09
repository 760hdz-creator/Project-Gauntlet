"""Side-by-side picture of an original movie frame and its HD version (.gtm), with a zoomed yellow box on the most
detailed area. For reviews and the README.

usage: python movie_compare.py <ffmpeg bin dir> <game MOVIES dir> <hdmovies dir> <out.jpg> <name> <frame>
"""
import io, struct, subprocess, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont


def gtm_frame(path, k):
    with open(path, 'rb') as f:
        _, _, w, h, cnt = struct.unpack('<4sIIII', f.read(20))
        f.seek(20 + 8 * k); off, sz = struct.unpack('<II', f.read(8)); f.seek(off)
        return Image.open(io.BytesIO(f.read(sz))).convert('RGB')


def wmv_frame(ff, path, k):
    r = subprocess.run([ff + '/ffmpeg', '-v', 'error', '-i', path, '-vf', 'select=eq(n\\,%d)' % k, '-fps_mode', 'passthrough',
                        '-frames:v', '1', '-f', 'image2pipe', '-vcodec', 'png', '-'], capture_output=True)
    return Image.open(io.BytesIO(r.stdout)).convert('RGB')


def best_box(img, bw, bh):
    g = np.asarray(img.convert('L').filter(ImageFilter.FIND_EDGES), np.float32)
    ii = g.cumsum(0).cumsum(1)
    best, at = -1, (0, 0)
    for y in range(0, img.height - bh, 16):
        for x in range(0, img.width - bw, 16):
            s = ii[y + bh - 1, x + bw - 1] - ii[y, x + bw - 1] - ii[y + bh - 1, x] + ii[y, x]
            if s > best: best, at = s, (x, y)
    return at


def main():
    ff, mdir, hdir, out, name, k = sys.argv[1:7]
    k = int(k)
    import os
    wmv = next(os.path.join(mdir, f) for f in os.listdir(mdir) if f.lower() == name.lower() + '.wmv')
    a = wmv_frame(ff, wmv, k).resize((1280, 960), Image.BICUBIC)
    b = gtm_frame(os.path.join(hdir, name.lower() + '.gtm'), k)
    W, H, bw, bh = 960, 720, 320, 240
    x0, y0 = best_box(b, bw, bh)
    try:
        font = ImageFont.truetype('C:/Windows/Fonts/segoeuib.ttf', 30); small = ImageFont.truetype('C:/Windows/Fonts/segoeui.ttf', 24)
    except OSError:
        font = small = ImageFont.load_default()
    s = Image.new('RGB', (2 * W + 30, 2 * H + 110), (18, 18, 22)); d = ImageDraw.Draw(s)
    s.paste(a.resize((W, H), Image.LANCZOS), (10, 60)); s.paste(b.resize((W, H), Image.LANCZOS), (W + 20, 60))
    s.paste(a.crop((x0, y0, x0 + bw, y0 + bh)).resize((W, H), Image.LANCZOS), (10, H + 100))
    s.paste(b.crop((x0, y0, x0 + bw, y0 + bh)).resize((W, H), Image.LANCZOS), (W + 20, H + 100))
    k2 = W / 1280
    for ox in (10, W + 20):
        d.rectangle((ox + x0 * k2, 60 + y0 * k2, ox + (x0 + bw) * k2, 60 + (y0 + bh) * k2), outline=(255, 215, 0), width=4)
    d.text((14, 14), 'Original movie (320 x 240)', font=font, fill=(235, 235, 235))
    d.text((W + 24, 14), 'HD movie (1280 x 960, AI upscaled)', font=font, fill=(255, 215, 0))
    d.text((14, H + 66), 'Yellow box, zoomed: original', font=small, fill=(200, 200, 200))
    d.text((W + 24, H + 66), 'Yellow box, zoomed: HD', font=small, fill=(255, 215, 0))
    s.save(out, quality=88)


if __name__ == '__main__':
    main()
