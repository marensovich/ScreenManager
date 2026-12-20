"""Renders assets/logo.svg into every icon the product ships.

  python tools/make-icons.py

SVG -> PNG goes through headless Microsoft Edge (present on every Windows 10/11), the rest through Pillow.
Outputs (all committed, so a normal build does not need this script):
  assets/logo-1024.png                      master raster
  pc/res/ScreenManager.ico                  exe / window icon, 16..256
  pc/res/tray_idle.ico, tray_ok.ico, tray_err.ico   tray icon with a status dot (grey / green / red)
  installer/wizard-small.bmp, wizard.bmp    Inno Setup wizard pictures
The Android launcher icon is a vector drawable drawn from the same shapes (res/drawable/ic_*.xml).
"""
import os
import subprocess
import sys
import tempfile

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EDGE = [r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe"]


def render_svg(svg: str, px: int) -> Image.Image:
    edge = next((e for e in EDGE if os.path.exists(e)), None)
    if not edge:
        sys.exit("Microsoft Edge not found")
    scale = 4
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "o.png")
        subprocess.run([edge, "--headless=new", "--disable-gpu", "--hide-scrollbars",
                        "--default-background-color=00000000", f"--window-size={px // scale},{px // scale}",
                        f"--force-device-scale-factor={scale}", f"--screenshot={out}",
                        "file:///" + svg.replace("\\", "/")], check=True, capture_output=True)
        im = Image.open(out).convert("RGBA")
        # the SVG is 256 CSS px: crop it and scale to the requested size
        return im.crop((0, 0, 256 * scale, 256 * scale)).resize((px, px), Image.LANCZOS)


def with_dot(im: Image.Image, color) -> Image.Image:
    s = im.size[0]
    out = im.copy()
    d = ImageDraw.Draw(out)
    r = max(3, round(s * 0.2))
    cx, cy = s - r - 1, s - r - 1
    rim = max(1, s // 16)
    d.ellipse((cx - r - rim, cy - r - rim, cx + r + rim, cy + r + rim), fill=(22, 25, 30, 255))
    d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=color)
    return out


def ico(master: Image.Image, path: str, sizes, dot=None):
    frames = []
    for s in sizes:
        f = master.resize((s, s), Image.LANCZOS)
        frames.append(with_dot(f, dot) if dot else f)
    frames[-1].save(path, format="ICO", sizes=[(s, s) for s in sizes], append_images=frames[:-1])


def flat(im: Image.Image, bg) -> Image.Image:
    b = Image.new("RGBA", im.size, bg)
    b.alpha_composite(im)
    return b.convert("RGB")


def main():
    master = render_svg(os.path.join(ROOT, "assets", "logo.svg"), 1024)
    master.save(os.path.join(ROOT, "assets", "logo-1024.png"))
    res = os.path.join(ROOT, "pc", "res")
    ico(master, os.path.join(res, "ScreenManager.ico"), [16, 20, 24, 32, 40, 48, 64, 128, 256])
    tray = [16, 20, 24, 32, 40, 48]
    ico(master, os.path.join(res, "tray_idle.ico"), tray, (140, 147, 160, 255))
    ico(master, os.path.join(res, "tray_ok.ico"), tray, (64, 196, 99, 255))
    ico(master, os.path.join(res, "tray_err.ico"), tray, (235, 87, 87, 255))

    inst = os.path.join(ROOT, "installer")
    flat(master.resize((55, 55), Image.LANCZOS), (255, 255, 255, 255)).save(os.path.join(inst, "wizard-small.bmp"))
    # left panel of the welcome page: dark, logo in the upper third
    w, h = 164, 314
    panel = Image.new("RGBA", (w, h))
    d = ImageDraw.Draw(panel)
    for y in range(h):
        t = y / (h - 1)
        c = tuple(round(a + (b - a) * t) for a, b in zip((44, 49, 58), (22, 25, 30)))
        d.line((0, y, w, y), fill=c + (255,))
    logo = master.resize((112, 112), Image.LANCZOS)
    panel.alpha_composite(logo, ((w - 112) // 2, 70))
    panel.convert("RGB").save(os.path.join(inst, "wizard.bmp"))
    print("icons written")


if __name__ == "__main__":
    main()
