#!/usr/bin/env python3
"""Draws docs/images/readme/benchmark-{light,dark}.svg from docs/benchmarks/2026-12-07.csv."""
import csv, pathlib
root = pathlib.Path(__file__).resolve().parent.parent
rows = list(csv.DictReader(open(root / "docs/benchmarks/2026-12-07.csv")))
pick = [("startup", "", "Start the app"),
        ("edit_1080p", "DNxHR HQ 1080p25|ProRes 422 HQ", "Render a 60 s 1080p edit to ProRes HQ"),
        ("edit_4k", "ProRes 422 HQ 2160p25|ProRes 422 HQ", "Render a 30 s 4K ProRes edit to ProRes HQ"),
        ("edit_4k", "DNxHR HQX 2160p25|ProRes 422 HQ", "Render a 30 s 4K DNxHR edit to ProRes HQ"),
        ("edit_4k", "ProRes 422 HQ 2160p25|DNxHR HQ", "Render a 30 s 4K ProRes edit to DNxHR HQ")]
data = []
for test, key, label in pick:
    for r in rows:
        if r["test"] == test and (not key or f'{r["source"]}|{r["output"]}' == key):
            data.append((label, float(r["kinoklip_s"]), float(r["resolve_s"])))
            break
themes = {"light": dict(bg="#ffffff", ink="#1f2328", muted="#59636e", grid="#e6e9ed", kk="#2f6fa3", rv="#a3acb6"),
          "dark": dict(bg="#0d1117", ink="#e6edf3", muted="#9198a1", grid="#262c34", kk="#5ea2dc", rv="#5d6670")}
W, left, right, top, rowh, bar, gap = 900, 300, 70, 92, 58, 16, 4
H = top + rowh * len(data) + 44
vmax = 120.0
sx = lambda v: left + (W - left - right) * v / vmax
def svg(t):
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" font-family="Open Sans,Segoe UI,Helvetica,Arial,sans-serif">',
         f'<rect width="{W}" height="{H}" rx="8" fill="{t["bg"]}"/>',
         f'<text x="24" y="36" font-size="19" font-weight="600" fill="{t["ink"]}">Kinoklip vs DaVinci Resolve 21, seconds, lower is better</text>',
         f'<rect x="24" y="54" width="12" height="12" rx="2" fill="{t["kk"]}"/><text x="42" y="65" font-size="13" fill="{t["ink"]}">Kinoklip</text>',
         f'<rect x="118" y="54" width="12" height="12" rx="2" fill="{t["rv"]}"/><text x="136" y="65" font-size="13" fill="{t["ink"]}">DaVinci Resolve</text>']
    for v in range(0, int(vmax) + 1, 20):
        x = sx(v)
        o.append(f'<line x1="{x:.1f}" y1="{top-8}" x2="{x:.1f}" y2="{H-36}" stroke="{t["grid"]}" stroke-width="1"/>')
        o.append(f'<text x="{x:.1f}" y="{H-18}" font-size="12" fill="{t["muted"]}" text-anchor="middle">{v} s</text>')
    for i, (label, kk, rv) in enumerate(data):
        y = top + i * rowh
        o.append(f'<text x="{left-14}" y="{y+bar+gap/2+4}" font-size="13.5" fill="{t["ink"]}" text-anchor="end">{label}</text>')
        for j, (v, col) in enumerate(((kk, t["kk"]), (rv, t["rv"]))):
            by = y + j * (bar + gap)
            w = sx(v) - left
            o.append(f'<path d="M{left},{by} h{w-4:.1f} a4,4 0 0 1 4,4 v{bar-8} a4,4 0 0 1 -4,4 h-{w-4:.1f} z" fill="{col}"><title>{"Kinoklip" if j==0 else "DaVinci Resolve"}: {v:g} s</title></path>')
            o.append(f'<text x="{sx(v)+6:.1f}" y="{by+bar-3}" font-size="12.5" fill="{t["ink"] if j==0 else t["muted"]}" font-weight="{600 if j==0 else 400}">{v:g} s</text>')
    o.append("</svg>")
    return "\n".join(o)
out = root / "docs/images/readme"
for name, t in themes.items():
    (out / f"benchmark-{name}.svg").write_text(svg(t))
