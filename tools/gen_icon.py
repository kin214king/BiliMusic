#!/usr/bin/env python3
"""Generate an original BiliMusic home-screen icon (pink glossy music note).

No third-party logo/artwork is used: the tile, gradient and beamed music note
are drawn from scratch. Output: 112x112 RGBA PNG (and, when requested, the
NanoApps icon.bin via ipodhax.silverdb.pack_silverdb).

Examples:
  python tools/gen_icon.py --png assets/icon.png
  python tools/gen_icon.py --png assets/icon.png --icon-bin dist/BiliMusic.nanoapp/icon.bin \
      --nanoapps ../NanoApps
"""
import argparse
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

S = 4            # supersampling
SIZE = 112


def draw_note(mask_size):
    """Return an 'L' mask with a beamed double eighth-note, supersampled."""
    w, h = mask_size
    m = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(m)

    def sc(v):
        return int(round(v * S))

    # stems
    d.rectangle([sc(42.5), sc(36), sc(48.0), sc(79)], fill=255)
    d.rectangle([sc(73.5), sc(29), sc(79.0), sc(71)], fill=255)
    # beam
    d.polygon([(sc(42.5), sc(36)), (sc(79.0), sc(29)),
               (sc(79.0), sc(38)), (sc(42.5), sc(45.5))], fill=255)

    # note heads: rotated ellipses
    for cx, cy in ((38.5, 79.5), (69.5, 71.5)):
        ew, eh = 27, 19
        head = Image.new("L", (sc(ew), sc(eh)), 0)
        hd = ImageDraw.Draw(head)
        hd.ellipse([0, 0, sc(ew) - 1, sc(eh) - 1], fill=255)
        head = head.rotate(24, resample=Image.Resampling.BICUBIC, expand=True)
        m.paste(255, (sc(cx) - head.width // 2, sc(cy) - head.height // 2), head)
    return m


def render(SIZE=112):
    SS = S
    canvas = SIZE * SS
    img = Image.new("RGBA", (canvas, canvas), (0, 0, 0, 0))

    # rounded-square mask
    tile = Image.new("L", (canvas, canvas), 0)
    td = ImageDraw.Draw(tile)
    x0, y0, x1, y1 = 6, 4, 106, 108
    td.rounded_rectangle([x0 * SS, y0 * SS, x1 * SS, y1 * SS],
                         radius=24 * SS, fill=255)

    # vertical gradient (top: warm pink, bottom: deep magenta)
    top = (255, 112, 156)
    bot = (206, 28, 92)
    grad = Image.new("RGB", (1, canvas))
    gp = grad.load()
    ty, by = y0 * SS, y1 * SS
    for yy in range(canvas):
        t = (yy - ty) / max(1, by - ty)
        t = min(1.0, max(0.0, t))
        gp[0, yy] = tuple(int(round(top[i] + (bot[i] - top[i]) * t)) for i in range(3))
    grad = grad.resize((canvas, canvas), Image.Resampling.BILINEAR).convert("RGBA")
    img.paste(grad, (0, 0), tile)

    # soft top-left sheen
    sheen = Image.new("L", (canvas, canvas), 0)
    sd = ImageDraw.Draw(sheen)
    sd.ellipse([-30 * SS, -60 * SS, 120 * SS, 74 * SS], fill=70)
    sheen = sheen.filter(ImageFilter.GaussianBlur(12 * SS))
    sheen = Image.composite(sheen, Image.new("L", (canvas, canvas), 0), tile)
    # apply sheen manually (alpha 0..~28)
    sh = Image.new("RGBA", (canvas, canvas), (255, 255, 255, 0))
    sh.putalpha(sheen.point(lambda v: int(v * 0.38)))
    img = Image.alpha_composite(img, sh)

    # subtle bottom shade
    shade = Image.new("L", (canvas, canvas), 0)
    ImageDraw.Draw(shade).rectangle([0, 80 * SS, canvas, canvas], fill=1)
    shade = shade.filter(ImageFilter.GaussianBlur(8 * SS)).point(lambda v: int(v * 40))
    shd = Image.new("RGBA", (canvas, canvas), (40, 0, 22, 0))
    shd.putalpha(shade)
    img = Image.alpha_composite(img, shd)

    # note with a tiny soft shadow, clipped to the tile
    note = draw_note((canvas, canvas))
    shadow = note.filter(ImageFilter.GaussianBlur(1.2 * SS)).point(lambda v: int(v * 0.30))
    sh_layer = Image.new("RGBA", (canvas, canvas), (70, 0, 30, 0))
    sh_layer.putalpha(Image.composite(shadow, Image.new("L", (canvas, canvas), 0), tile))
    img = Image.alpha_composite(img, sh_layer.transform(
        (canvas, canvas), Image.Transform.AFFINE, (1, 0, 0, 0, 1, -1 * SS)))

    white_layer = Image.new("RGBA", (canvas, canvas), (255, 255, 255, 0))
    white_layer.putalpha(Image.composite(note, Image.new("L", (canvas, canvas), 0), tile))
    img = Image.alpha_composite(img, white_layer)

    # crisp 1px-ish inner top highlight
    hl = Image.new("L", (canvas, canvas), 0)
    ImageDraw.Draw(hl).rounded_rectangle(
        [x0 * SS + SS, y0 * SS + SS, x1 * SS - SS, y1 * SS - SS],
        radius=23 * SS, outline=60, width=max(1, SS // 2))
    hl = Image.composite(hl, Image.new("L", (canvas, canvas), 0), tile)
    hlay = Image.new("RGBA", (canvas, canvas), (255, 255, 255, 0))
    hlay.putalpha(hl)
    img = Image.alpha_composite(img, hlay)

    out = img.resize((SIZE, SIZE), Image.Resampling.LANCZOS)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--png", default="assets/icon.png")
    ap.add_argument("--icon-bin", default=None,
                    help="write a 112x112 NanoApps icon.bin via ipodhax.pack_silverdb")
    ap.add_argument("--nanoapps", default="../NanoApps")
    a = ap.parse_args()

    icon = render()
    png = Path(a.png)
    png.parent.mkdir(parents=True, exist_ok=True)
    icon.save(png)
    print("wrote", png)

    if a.icon_bin:
        import shutil
        sys.path.insert(0, str((Path(a.nanoapps) / "tools/dependencies/ipodhax").resolve()))
        from ipodhax.silverdb import pack_silverdb
        base_id = 229441873          # same placeholder id as NanoApps build_apps
        fmt = 0x1888
        td = Path("build/iconpack")
        if td.exists():
            shutil.rmtree(td, ignore_errors=True)
        td.mkdir(parents=True, exist_ok=True)
        (td / f"{base_id}_{fmt:04x}.png").write_bytes(png.read_bytes())
        db = td / "icons.bin"
        with open(db, "wb") as f:
            pack_silverdb(f, td)
        data = db.read_bytes()
        ds = struct.unpack_from("<I", data, 4)[0]
        cnt = struct.unpack_from("<I", data, 16)[0]
        blob = None
        for k in range(cnt):
            off = struct.unpack_from("<I", data, 28 + k * 12 + 4)[0]
            ln = struct.unpack_from("<I", data, 28 + k * 12 + 8)[0]
            blob = data[ds + off:ds + off + ln]
        assert blob and len(blob) == 112 * 112 * 4 + 32, len(blob or b"")
        Path(a.icon_bin).parent.mkdir(parents=True, exist_ok=True)
        Path(a.icon_bin).write_bytes(blob)
        print("wrote", a.icon_bin, len(blob), "bytes")


if __name__ == "__main__":
    main()
