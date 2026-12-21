#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes the annotated screenshots of the user guide (docs/guide/images/<article>/).

Reproducible from the real app:
  1. generates the demo media with ffmpeg (a sky, a presenter on a pure green screen and in
     front of a wall and a dark, cold copy of it, three clips with sound, a music bed, a small
     .cube LUT of our own) into <work>/media, once;
  2. builds the guide projects with the test_guidedemo test (tests/timeline/test_guidedemo.cpp);
  3. runs `kinoklip --screenshot <target> <png> <project>` for every shot, with
     KK_SCREENSHOT_GEOMETRY so the app reports where its widgets are (src/app/ScreenshotGeometry);
  4. draws red boxes, numbered circles and arrows on those rectangles with Pillow (no hand-tuned
     pixels: the marks follow the layout), crops, scales and writes palette PNGs.

Usage (from the repository root, after building into build/):
  scripts/guide_screenshots.py [--app build/kinoklip] [--tests build] [--work build/guide]
                               [--only <article>[/<shot>]] [--keep]

Graphical runs happen under xvfb-run (1920x1080x24) with a clean environment and a temporary
HOME, so the owner's settings and desktop are never touched. Needs ffmpeg, xvfb-run, Pillow
(`pip install --user pillow`).
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:  # pragma: no cover
    sys.exit("guide_screenshots.py: needs Pillow (pip install --user pillow)")

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "docs" / "guide" / "images"

RED = (229, 57, 53)
WHITE = (255, 255, 255)
LINE = 4          # px at full size
MARGIN = 24       # px around a crop
DELAY_MS = 3000   # settle time per shot (--delay: longer on a busy machine)
FONT_FILES = ["/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
              "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf"]

# ---------------------------------------------------------------------------------------------
# Demo media

FF = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-nostdin", "-y"]
X264 = ["-c:v", "libx264", "-preset", "veryfast", "-crf", "24", "-pix_fmt", "yuv420p"]
AAC = ["-c:a", "aac", "-b:a", "128k"]
PHOTOS = ROOT / "scripts" / "readme-media"
# A sound track that looks like speech in a waveform (syllables and pauses); {} = seconds.
SPEECH = ("aevalsrc='0.5*(sin(2*PI*130*t)+0.5*sin(2*PI*260*t)+0.25*sin(2*PI*390*t))"
          "*(0.35+0.65*abs(sin(2*PI*2.7*t)))*(0.6+0.4*sin(2*PI*0.9*t))"
          "*gt(sin(2*PI*0.23*t)+sin(2*PI*0.71*t)+0.9,0)':s=48000:d={},"
          "aformat=channel_layouts=stereo")


def make_media(media: Path) -> None:
    media.mkdir(parents=True, exist_ok=True)
    stamp = media / ".complete-v5"
    if stamp.exists():
        return
    size = "1920x1080"

    def photo_clip(name, photo, seconds, zoom, xs, ys, band, sound=False, grade=""):
        """A GUADEC 2017 photo (scripts/readme-media, credits in attribution.md) cropped to 16:9
        and slowly zoomed or panned; @p sound adds a speech-like track."""
        if (media / name).exists():
            return
        print("  media:", name)
        n = seconds * 25 - 1
        z = f"{zoom[0]}+({zoom[1]}-{zoom[0]})*on/{n}"
        x = f"(iw-iw/zoom)*({xs[0]}+({xs[1]}-{xs[0]})*on/{n})"
        y = f"(ih-ih/zoom)*({ys[0]}+({ys[1]}-{ys[0]})*on/{n})"
        vf = (f"crop=iw:iw*9/16:0:(ih-iw*9/16)*{band},scale=3840:2160,"
              f"zoompan=z='{z}':x='{x}':y='{y}':d=1:s=1920x1080:fps=25,{grade}format=yuv420p")
        cmd = FF + ["-loop", "1", "-framerate", "25", "-i", str(PHOTOS / photo)]
        if sound:
            cmd += ["-f", "lavfi", "-i", SPEECH.format(seconds)] + AAC
        cmd += ["-vf", vf] + X264 + ["-r", "25", "-t", str(seconds), str(media / name)]
        subprocess.run(cmd, check=True)

    def video(name, vsrc, asrc=None, seconds=30):
        if (media / name).exists():
            return
        cmd = FF + ["-f", "lavfi", "-i", vsrc]
        if asrc:
            cmd += ["-f", "lavfi", "-i", asrc]
        cmd += X264 + (AAC if asrc else []) + ["-t", str(seconds), str(media / name)]
        print("  media:", name)
        subprocess.run(cmd, check=True)

    grad = "gradients=s={}:rate=25:duration={}:speed={}:c0={}:c1={}:x0=0:y0=0:x1=1920:y1=1080"
    # A bridge and sky (a GUADEC 2017 photo): the background for the green screen article.
    photo_clip("background.mp4", "arch-bridge.jpg", 12, (1.0, 1.08), (0.5, 0.5), (0.3, 0.3), 0.6)
    # A presenter (head and shoulders) on a pure green screen, swaying slowly.
    head = "lt(hypot(X-960-60*sin(T),Y-400),140)"
    body = "lt(hypot((X-960-60*sin(T))/300,(Y-1080)/470),1)"
    geq = ("geq=r='if({h},232,if({b},45,0))':g='if({h},186,if({b},80,177))'"
           ":b='if({h},150,if({b},170,64))'").format(h=head, b=body)
    video("greenscreen.mp4", "color=c=0x00b140:s={}:r=25:d=10,format=rgb24,{},format=yuv420p"
          .format(size, geq), None, 10)
    # A person (picture-in-picture, vertical video, hiding a face, freeze frame, keyframes, the
    # Compositing page) and the same shot too dark and too blue (the Color page articles fix it).
    photo_clip("presenter.mp4", "info-desk.jpg", 12, (1.6, 1.65), (0.66, 0.66), (0.25, 0.25), 0.7,
               sound=True)
    photo_clip("presenter-cold.mp4", "info-desk.jpg", 12, (1.6, 1.65), (0.66, 0.66), (0.25, 0.25),
               0.7, sound=True, grade="colorchannelmixer=rr=0.64:gg=0.70:bb=0.80,")
    write_lut(media / "luts" / "warm-look.cube")
    tone = "sine=f={}:sample_rate=48000:d=30,volume=0.15,aformat=channel_layouts=stereo"
    photo_clip("interview.mp4", "lecture-hall.jpg", 30, (1.0, 1.12), (0.4, 0.5), (0.5, 0.6), 0.8,
               sound=True)
    photo_clip("broll.mp4", "venue-exterior.jpg", 30, (1.12, 1.0), (0.3, 0.6), (0.4, 0.4), 0.6)
    photo_clip("texture.mp4", "sticker-table.jpg", 30, (1.25, 1.25), (0.1, 0.9), (0.3, 0.5), 0.4)
    chord = ("aevalsrc='(0.12*sin(2*PI*220*t)+0.08*sin(2*PI*277.18*t)+0.08*sin(2*PI*329.63*t))"
             "*(0.7+0.3*sin(2*PI*0.5*t))':s=48000:d=40")
    if not (media / "music.wav").exists():
        print("  media: music.wav")
        subprocess.run(FF + ["-f", "lavfi", "-i", chord, "-ac", "2", str(media / "music.wav")],
                       check=True)
    stamp.touch()


def write_lut(path: Path, size: int = 17) -> None:
    """A gentle "warm look" 3D LUT of our own: a soft S-curve, warmer highlights, slightly
    cooler shadows and a little less saturation (the LUT article loads it)."""
    if path.exists():
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = ['TITLE "Warm look (Kinoklip guide demo)"', f"LUT_3D_SIZE {size}"]

    for b in range(size):          # .cube order: red changes fastest
        for g in range(size):
            for r in range(size):
                rgb = [r / (size - 1), g / (size - 1), b / (size - 1)]
                luma = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]
                out = []
                for i, c in enumerate(rgb):
                    c = luma + (c - luma) * 0.9                      # a little less colour
                    c = c - 0.12 * c * (1 - c) * (1 - 2 * c)         # soft S-curve
                    warm = (0.05 * luma, 0.015 * luma, -0.04 * luma)[i]
                    cool = (-0.02, 0.0, 0.02)[i] * (1 - luma)
                    out.append(min(1.0, max(0.0, c + warm + cool)))
                lines.append(" ".join(f"{v:.6f}" for v in out))
    path.write_text("\n".join(lines) + "\n")


# ---------------------------------------------------------------------------------------------
# Running the app

def clean_env(home: Path) -> dict:
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "HOME": str(home),
           "XDG_CONFIG_HOME": str(home / "config"), "XDG_CACHE_HOME": str(home / "cache"),
           "XDG_DATA_HOME": str(home / "data"), "XDG_RUNTIME_DIR": str(home / "runtime"),
           "LANG": "C.UTF-8", "KK_NO_AUDIO": "1",
           # No session bus: without one Qt would start its own through X11 autolaunch, and the
           # portals and gvfs it brings up keep mounts in the temporary home.
           "DBUS_SESSION_BUS_ADDRESS": "disabled:"}
    for key in ("DISPLAY", "XAUTHORITY"):
        if key in os.environ:
            env[key] = os.environ[key]
    for sub in ("config", "cache", "data", "runtime"):
        (home / sub).mkdir(parents=True, exist_ok=True)
    os.chmod(home / "runtime", 0o700)
    return env


def build_projects(tests: Path, media: Path, projects: Path) -> None:
    binary = tests / "test_guidedemo"
    if not binary.exists():
        sys.exit(f"guide_screenshots.py: {binary} is missing (build the tests)")
    with tempfile.TemporaryDirectory(prefix="kk-guide-home-") as home:
        env = clean_env(Path(home))
        env.update({"QT_QPA_PLATFORM": "offscreen", "KK_GUIDE_MEDIA": str(media),
                    "KK_GUIDE_DIR": str(projects)})
        run = subprocess.run([str(binary)], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True)
        if run.returncode != 0:
            # A failed check in one demo test still leaves the other projects; the shots that
            # need a missing project fail on their own. Show what failed.
            print("\n".join(line for line in run.stdout.splitlines()
                            if line.startswith(("FAIL", "   Loc", "Totals", "QWARN", "QFATAL"))),
                  file=sys.stderr)


def run_shot(app: Path, target: str, project: Path, png: Path, geometry: Path,
             extra_env: dict, luts=(), args=(), scale: int = 1) -> None:
    """Takes one shot. @p scale 2 runs the app in its own 2x-sized X screen with
    QT_SCALE_FACTOR=2: the layout of the 1x shot, twice the pixels."""
    with tempfile.TemporaryDirectory(prefix="kk-guide-home-") as home:
        env = clean_env(Path(home))
        env["KK_SCREENSHOT_GEOMETRY"] = str(geometry)
        env["KK_SCREENSHOT_DELAY_MS"] = str(DELAY_MS)  # thumbnails, waveforms and posters
        env["KK_SCREENSHOT_LOCATION"] = "/home/you/Videos"  # not the temporary folder
        env.update(extra_env)
        for lut in luts:  # the Color page's LUT folder (QStandardPaths::AppDataLocation/LUT)
            folder = Path(home) / "data" / "kinoklip" / "Kinoklip" / "LUT"
            folder.mkdir(parents=True, exist_ok=True)
            shutil.copy(lut, folder / lut.name)
        cmd = [str(app), "--screenshot", target, str(png)]
        if scale > 1:
            env["QT_SCALE_FACTOR"] = str(scale)
            cmd = ["xvfb-run", "-a", "-s", f"-screen 0 {1920 * scale}x{1080 * scale}x24"] + cmd
        if project:
            cmd.append(str(project))
        cmd += list(args)  # e.g. --color-scheme BreezeDark
        result = subprocess.run(cmd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, timeout=180)
        if result.returncode != 0 or not png.exists():
            sys.exit(f"screenshot {target} failed ({result.returncode}):\n{result.stdout[-3000:]}")


# ---------------------------------------------------------------------------------------------
# Geometry and drawing

class Geometry:
    def __init__(self, path: Path):
        self.entries = json.loads(path.read_text())["entries"]
        self.lenient = False

    def find(self, sel: dict) -> tuple:
        """Rectangle (x, y, w, h) of the entry matching every key of @p sel.

        Special keys: "nth" picks among several matches (default 0); "part" = left / right /
        top / bottom with "frac" keeps that fraction of the rectangle; "fx" / "fy" = (a, b)
        keep the horizontal / vertical span from fraction a to b; "pad" grows it."""
        keys = {k: v for k, v in sel.items()
                if k not in ("nth", "part", "frac", "pad", "fx", "fy")}
        hits = [e for e in self.entries
                if all(str(e.get(k)) == str(v) for k, v in keys.items())]
        nth = sel.get("nth", 0)
        if len(hits) <= nth:
            if self.lenient:  # a mark only: warn and leave it out, the picture still gets made
                print(f"guide_screenshots.py: WARNING: nothing matches {sel}", file=sys.stderr)
                return None
            sys.exit(f"guide_screenshots.py: nothing matches {sel}")
        x, y, w, h = hits[nth]["rect"]
        part, frac = sel.get("part"), sel.get("frac", 0.25)
        if part == "left":
            w = max(8, int(w * frac))
        elif part == "right":
            x, w = x + w - max(8, int(w * frac)), max(8, int(w * frac))
        elif part == "top":
            h = max(8, int(h * frac))
        elif part == "bottom":
            y, h = y + h - max(8, int(h * frac)), max(8, int(h * frac))
        if "fx" in sel:
            a, b = sel["fx"]
            x, w = x + int(w * a), max(8, int(w * (b - a)))
        if "fy" in sel:
            a, b = sel["fy"]
            y, h = y + int(h * a), max(8, int(h * (b - a)))
        pad = sel.get("pad", 3)
        return (x - pad, y - pad, w + 2 * pad, h + 2 * pad)


def union(rects):
    x0 = min(r[0] for r in rects)
    y0 = min(r[1] for r in rects)
    x1 = max(r[0] + r[2] for r in rects)
    y1 = max(r[1] + r[3] for r in rects)
    return (x0, y0, x1 - x0, y1 - y0)


def font(size: int):
    for f in FONT_FILES:
        if os.path.exists(f):
            return ImageFont.truetype(f, size)
    return ImageFont.load_default(size=size)


def draw_number(draw, x, y, n, scale):
    r = int(17 * scale)
    draw.ellipse((x - r, y - r, x + r, y + r), fill=RED, outline=WHITE, width=max(2, int(2 * scale)))
    draw.text((x, y), str(n), fill=WHITE, font=font(int(20 * scale)), anchor="mm")


def draw_arrow(draw, a, b, scale):
    import math
    (x0, y0), (x1, y1) = a, b
    width = max(3, int(LINE * scale))
    draw.line((x0, y0, x1, y1), fill=RED, width=width)
    angle = math.atan2(y1 - y0, x1 - x0)
    size = 22 * scale
    left = (x1 - size * math.cos(angle - 0.45), y1 - size * math.sin(angle - 0.45))
    right = (x1 - size * math.cos(angle + 0.45), y1 - size * math.sin(angle + 0.45))
    draw.polygon([(x1, y1), left, right], fill=RED)


def edge_point(rect, towards):
    """Point on the border of @p rect on the way to the point @p towards."""
    x, y, w, h = rect
    cx, cy = x + w / 2, y + h / 2
    dx, dy = towards[0] - cx, towards[1] - cy
    if dx == 0 and dy == 0:
        return cx, cy
    t = min(abs(w / 2 / dx) if dx else 1e9, abs(h / 2 / dy) if dy else 1e9)
    return cx + dx * t, cy + dy * t


def annotate(raw: Path, geometry: Path, shot: dict, out: Path) -> None:
    geo = Geometry(geometry)
    img = Image.open(raw).convert("RGB")
    # Crop first (in full-size pixels), then mark, then scale: marks keep their thickness.
    crop = shot.get("crop")
    if crop:
        x, y, w, h = union([geo.find(s) for s in crop])
        m = shot.get("margin", MARGIN)
        box = (max(0, x - m), max(0, y - m), min(img.width, x + w + m), min(img.height, y + h + m))
    else:
        box = (0, 0, img.width, img.height)
    img = img.crop(box)
    max_width = shot.get("width", 1280)
    scale = max_width / img.width if shot.get("upscale") else min(1.0, max_width / img.width)
    if scale != 1.0:
        img = img.resize((int(img.width * scale), int(img.height * scale)), Image.LANCZOS)

    mark = 1.0

    def place(rect):
        return ((rect[0] - box[0]) * scale, (rect[1] - box[1]) * scale,
                rect[2] * scale, rect[3] * scale)

    draw = ImageDraw.Draw(img)
    numbers = []
    for item in shot.get("marks", []):
        kind = item[0]
        if kind in ("box", "num"):
            geo.lenient = True
            found = geo.find(item[1])
            geo.lenient = False
            if found is None:
                continue
            x, y, w, h = place(found)
            draw.rectangle((x, y, x + w, y + h), outline=RED, width=LINE)
            if kind == "num":
                numbers.append((x, y, w, h, item[2], item[3] if len(item) > 3 else "tl"))
        elif kind == "arrow":
            a, b = place(geo.find(item[1])), place(geo.find(item[2]))
            ca = (a[0] + a[2] / 2, a[1] + a[3] / 2)
            cb = (b[0] + b[2] / 2, b[1] + b[3] / 2)
            draw_arrow(draw, edge_point(a, cb), edge_point(b, ca), mark)
    r = 17 * mark + 3
    for x, y, w, h, n, corner in numbers:  # on top of every box
        # Corners (tl, tr, bl, br) sit on the box corner; t, b, l, r just outside that side;
        # c in the middle of the box.
        if corner == "c":
            px, py = x + w / 2, y + h / 2
        elif corner in ("t", "b"):
            px, py = x + w / 2, (y - r if corner == "t" else y + h + r)
        elif corner in ("l", "r"):
            px, py = (x - r if corner == "l" else x + w + r), y + h / 2
        else:
            px = x + w if "r" in corner else x
            py = y + h if "b" in corner else y
        px = min(max(px, 20), img.width - 20)
        py = min(max(py, 20), img.height - 20)
        draw_number(draw, px, py, n, mark)
    out.parent.mkdir(parents=True, exist_ok=True)
    # A 256-colour palette keeps UI pictures small and sharp (no dithering on flat colours).
    img.quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE).save(
        out, optimize=True)
    kb = out.stat().st_size // 1024
    print(f"  {out.relative_to(ROOT)}  {img.width}x{img.height}  {kb} KB")


# ---------------------------------------------------------------------------------------------
# The shots. Selectors match entries of the geometry sidecar (see ScreenshotGeometry.h).

def W(**kw):
    return dict(kind="widget", **kw)


PAGES = ["view.page_media", "view.page_cut", "view.page_edit", "view.page_compositing",
         "view.page_color", "view.page_audio", "view.page_deliver"]
DELIVER = [W(name="PresetTile_youtube_1080p"), W(name="RenderFileName"),
           W(name="RenderLocation"), W(name="RenderRange"), W(text="Add to Render Queue")]

SHOTS = {
    "getting-started": [
        dict(name="4-edit-page", target="clip:V3:title", project="edit.kkproj",
             marks=[("num", W(**{"class": "kk::MediaPoolPanel"}), 1, "c"),
                    ("num", W(name="TimelineViewer"), 2, "c"),
                    ("num", W(**{"class": "kk::InspectorPanel"}), 3, "c"),
                    ("num", W(**{"class": "kk::TimelinePanel"}), 4, "c")]),
        dict(name="5-timeline-tools", target="timeline", project="edit.kkproj",
             crop=[W(action="tool.select"), W(action="mark.add_marker")], margin=40, width=760,
             upscale=True,
             marks=[("num", W(action="tool.select", pad=1), 1, "b"),
                    ("num", W(action="tool.trim", pad=1), 2, "b"),
                    ("num", W(action="tool.blade", pad=1), 3, "b"),
                    ("box", W(action="edit.insert", pad=1)), ("box", W(action="edit.overwrite", pad=1)),
                    ("box", W(action="edit.place_on_top", pad=1)),
                    ("box", W(action="edit.replace", pad=1)),
                    ("num", W(action="edit.insert", pad=1), 4, "t"),
                    ("num", W(action="edit.split", pad=1), 5, "b")]),
    ],
    "export-for-youtube": [
        dict(name="1-deliver-page", target="deliver:inout", project="edit.kkproj",
             env={"KK_SCREENSHOT_FRAME": "250"},
             marks=[("num", W(action="view.page_deliver"), 1, "tr"),
                    ("num", W(name="RenderPresetComboBox"), 2, "r"),
                    ("num", W(name="RenderFileName"), 3, "r"),
                    ("box", W(name="RenderLocation"))]),
    ],
    "colour-correct-a-clip": [
        dict(name="1-color-page", target="color:primaries", project="color.kkproj",
             marks=[("num", W(action="view.page_color"), 1, "t"),
                    ("num", W(name="ColorGalleryPanel"), 2, "c"),
                    ("num", W(name="ColorViewerOverlay"), 3, "c"),
                    ("num", W(name="ColorNodeEditor"), 4, "c"),
                    ("num", W(name="ColorClipStrip"), 5, "l"),
                    ("num", W(name="ColorPalettes"), 6, "c"),
                    ("num", W(**{"class": "kk::ScopesPanel"}), 7, "c")]),
        dict(name="2-primaries", target="color:primaries", project="color-graded.kkproj",
             crop=[W(name="Primaries_temperature"), W(name="ColorWheel_Lift"),
                   W(name="ColorWheel_Offset")], margin=40, width=1000,
             marks=[("num", W(name="ColorWheel_Lift", fx=(0.38, 0.62), fy=(0, 0.09)), 1, "r"),
                    ("num", W(name="ColorWheel_Gamma", fx=(0.33, 0.67), fy=(0, 0.09)), 2, "r"),
                    ("num", W(name="ColorWheel_Gain", fx=(0.38, 0.62), fy=(0, 0.09)), 3, "r"),
                    ("num", W(name="Primaries_temperature"), 4, "r"),
                    ("num", W(name="Primaries_tint"), 5, "r")]),
    ],
}


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--app", default=str(ROOT / "build" / "kinoklip"))
    parser.add_argument("--tests", default=str(ROOT / "build"))
    parser.add_argument("--work", default=str(ROOT / "build" / "guide"))
    parser.add_argument("--only", help="article or article/shot")
    parser.add_argument("--keep", action="store_true", help="reuse raw shots from --work")
    parser.add_argument("--delay", type=int, default=DELAY_MS,
                        help="ms to wait for thumbnails and posters before each shot")
    args = parser.parse_args()
    globals()["DELAY_MS"] = args.delay

    if "KK_GUIDE_UNDER_XVFB" not in os.environ:
        if not shutil.which("xvfb-run"):
            sys.exit("guide_screenshots.py: needs xvfb-run")
        env = dict(os.environ, KK_GUIDE_UNDER_XVFB="1")
        sys.exit(subprocess.run(["xvfb-run", "-a", "-s", "-screen 0 1920x1080x24",
                                 sys.executable, __file__] + sys.argv[1:], env=env).returncode)

    app, work = Path(args.app).resolve(), Path(args.work).resolve()
    media, projects, raw = work / "media", work / "projects", work / "raw"
    library = work / "library"
    raw.mkdir(parents=True, exist_ok=True)
    print("demo media")
    make_media(media)
    print("demo projects")
    build_projects(Path(args.tests).resolve(), media, projects)
    # A small Project Manager library: copies of the demo project under friendly names.
    if library.exists():
        shutil.rmtree(library)
    library.mkdir(parents=True)
    for name in ("My First Video", "Holiday 2026", "Green Screen Test"):
        shutil.copy(projects / ("greenscreen.kkproj" if "Green" in name else "edit.kkproj"),
                    library / f"{name}.kkproj")

    for article, shots in SHOTS.items():
        for shot in shots:
            key = f"{article}/{shot['name']}"
            if args.only and args.only not in (article, key):
                continue
            png, geo = raw / f"{article}-{shot['name']}.png", raw / f"{article}-{shot['name']}.json"
            if not (args.keep and png.exists() and geo.exists()):
                env = {k: v.format(library=library) for k, v in shot.get("env", {}).items()}
                project = projects / shot["project"] if shot.get("project") else None
                luts = sorted((media / "luts").glob("*.cube")) if shot.get("luts") else []
                run_shot(app, shot["target"], project, png, geo, env, luts)
            annotate(png, geo, shot, OUT / article / f"{shot['name']}.png")


if __name__ == "__main__":
    main()
