#!/usr/bin/env python3
"""Draws the 1.16 speed charts (light and dark SVG) from docs/benchmarks/2026-12-08.csv:
docs/images/release/1.16/{old-vs-new,vs-resolve}-{light,dark}.svg, and the Resolve chart in the
website's Breeze Dark colours: website/static/charts/vs-resolve.svg"""
import csv, pathlib
root = pathlib.Path(__file__).resolve().parent.parent
rows = list(csv.DictReader(open(root / "docs/benchmarks/2026-12-08.csv")))
num = lambda s: float(s) if s else None

themes = {
    "light": dict(bg="#ffffff", card="#d0d7de", ink="#1f2328", muted="#59636e", grid="#eff2f5",
                  new0="#0969da", old="#afb8c1", rv="#bc4c00", pill="#1a7f37", pillink="#1a7f37",
                  dash="#afb8c1"),
    "dark": dict(bg="#0d1117", card="#3d444d", ink="#f0f6fc", muted="#9198a1", grid="#21262d",
                 new0="#4493f8", old="#3d444d", rv="#db6d28", pill="#3fb950", pillink="#3fb950",
                 dash="#3d444d"),
    "site": dict(bg="#202326", card="#33383d", ink="#fcfcfc", muted="#b4bbc2", grid="#2a2e32",
                 new0="#4493f8", old="#4d545b", rv="#db6d28", pill="#9ccc3c", pillink="#9ccc3c",
                 dash="#4d545b"),
}
W, LEFT, PILLW, RIGHT = 980, 300, 118, 28
BAR, GAP, ROWH, TOP = 18, 5, 76, 128


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def bar(x, y, w, h, fill):
    w = max(w, 6)
    r = min(3, h / 2)
    return (f'<path d="M{x},{y} h{w-r:.1f} a{r},{r} 0 0 1 {r},{r} v{h-2*r} a{r},{r} 0 0 1 -{r},{r} '
            f'h-{w-r:.1f} z" fill="{fill}"/>')


def chart(t, title, sub, legend, items, vmax, step):
    H = TOP + ROWH * len(items) + 56
    x1 = W - RIGHT - PILLW - 20
    sx = lambda v: LEFT + (x1 - LEFT) * v / vmax
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" '
         f'font-family="-apple-system,BlinkMacSystemFont,Segoe UI,Noto Sans,Helvetica,Arial,sans-serif">',
         '<defs>'
         '<pattern id="h" width="7" height="7" patternUnits="userSpaceOnUse" patternTransform="rotate(45)">'
         '<line x1="0" y1="0" x2="0" y2="7" stroke="%s" stroke-width="2"/></pattern></defs>' % (t["dash"],),
         f'<rect x="0.5" y="0.5" width="{W-1}" height="{H-1}" rx="6" fill="{t["bg"]}" stroke="{t["card"]}"/>',
         f'<text x="32" y="50" font-size="24" font-weight="600" fill="{t["ink"]}">{esc(title)}</text>',
         f'<text x="32" y="78" font-size="14.5" fill="{t["muted"]}">{esc(sub)}</text>']
    lx = 32
    for name, fill in legend:
        o.append(f'<rect x="{lx}" y="96" width="14" height="14" rx="3" fill="{fill}"/>')
        o.append(f'<text x="{lx+21}" y="108" font-size="13.5" fill="{t["ink"]}">{esc(name)}</text>')
        lx += 34 + 7.6 * len(name)
    for v in range(0, int(vmax) + 1, step):
        x = sx(v)
        o.append(f'<line x1="{x:.1f}" y1="{TOP-6}" x2="{x:.1f}" y2="{H-44}" stroke="{t["grid"]}"/>')
        o.append(f'<text x="{x:.1f}" y="{H-24}" font-size="12" fill="{t["muted"]}" text-anchor="middle">{v} s</text>')
    for i, it in enumerate(items):
        y = TOP + i * ROWH
        if i:
            o.append(f'<line x1="32" y1="{y-12}" x2="{W-32}" y2="{y-12}" stroke="{t["grid"]}"/>')
        o.append(f'<text x="32" y="{y+16}" font-size="15" font-weight="600" fill="{t["ink"]}">{esc(it["name"])}</text>')
        o.append(f'<text x="32" y="{y+37}" font-size="12.5" fill="{t["muted"]}">{esc(it["detail"])}</text>')
        for j, (v, fill, strong) in enumerate(it["bars"]):
            by = y + j * (BAR + GAP) + 4
            if v is None:
                w = sx(vmax * 0.30) - LEFT
                o.append(f'<rect x="{LEFT}" y="{by}" width="{w:.1f}" height="{BAR}" rx="3" fill="url(#h)" opacity="0.9"/>')
                o.append(f'<text x="{LEFT+w+8:.1f}" y="{by+BAR-4}" font-size="12.5" font-style="italic" fill="{t["muted"]}">Resolve can\'t do this</text>')
                continue
            o.append(bar(LEFT, by, sx(v) - LEFT, BAR, fill))
            o.append(f'<text x="{sx(v)+8:.1f}" y="{by+BAR-4}" font-size="13" font-weight="{600 if strong else 400}" '
                     f'fill="{t["ink"] if strong else t["muted"]}">{v:g} s</text>')
        if it.get("pill"):
            px, py = W - RIGHT - PILLW, y + 6
            o.append(f'<rect x="{px+0.5}" y="{py+3.5}" width="{PILLW-1}" height="23" rx="11.5" fill="none" stroke="{t["pill"]}"/>')
            o.append(f'<text x="{px+PILLW/2}" y="{py+19.5}" font-size="12.5" font-weight="500" fill="{t["pillink"]}" text-anchor="middle">{esc(it["pill"])}</text>')
    o.append(f'<text x="{W-32}" y="{H-24}" font-size="12" fill="{t["muted"]}" text-anchor="end">lower is better</text>')
    o.append("</svg>")
    return "\n".join(o)


out = root / "docs/images/release/1.16"
out.mkdir(parents=True, exist_ok=True)
for name, t in themes.items():
    old_items, rv_items = [], []
    for r in rows:
        old, new, rv = num(r["v115_s"]), num(r["new_s"]), num(r["resolve_s"])
        old_items.append(dict(name=r["test"], detail=r["detail"], pill=f"{old/new:.1f}× faster",
                              bars=[(old, t["old"], False), (new, t["new0"], True)]))
        if r["id"] != "startup" or rv:
            rv_items.append(dict(name=r["test"], detail=r["detail"],
                                 pill=f"{rv/new:.1f}× faster" if rv else "only Kinoklip",
                                 bars=[(new, t["new0"], True), (rv, t["rv"], False)]))
    if name == "site":
        site = root / "website/static/charts"
        site.mkdir(parents=True, exist_ok=True)
        (site / "vs-resolve.svg").write_text(chart(
            t, "Kinoklip 1.16 vs DaVinci Resolve 21",
            "Seconds to start the app or render each edit. Resolve 21 free on Linux, same laptop and files.",
            [("Kinoklip 1.16", t["new0"]), ("DaVinci Resolve 21", t["rv"])], rv_items, 120, 20))
        continue
    (out / f"old-vs-new-{name}.svg").write_text(chart(
        t, "Kinoklip 1.16 vs 1.15: up to 8× faster",
        "Seconds to start the app or render each edit. Same laptop (GTX 1650), same files, average of 2 runs.",
        [("Kinoklip 1.15", t["old"]), ("Kinoklip 1.16", t["new0"])], old_items, 320, 40))
    (out / f"vs-resolve-{name}.svg").write_text(chart(
        t, "Kinoklip 1.16 vs DaVinci Resolve 21",
        "Seconds to start the app or render each edit. Resolve 21 free on Linux, same laptop and files.",
        [("Kinoklip 1.16", t["new0"]), ("DaVinci Resolve 21", t["rv"])], rv_items, 120, 20))
