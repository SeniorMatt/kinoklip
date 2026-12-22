#!/usr/bin/env python3
"""Build the website (GitHub Pages) with Sphinx, the tool behind the Kdenlive, Krita and Blender manuals.

The articles are the files of docs/guide, the site's own pages are in website/pages. This script copies
them to _site_src, points their links at the right places, adds the contents pages and runs Sphinx.

    pip install -r website/requirements.txt
    python3 scripts/build_website.py [--check] [--out _site]
"""
import argparse
import html
import json
import os
import re
import shutil
import subprocess
import sys
from html.parser import HTMLParser

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(REPO, "website")
GUIDE = os.path.join(REPO, "docs", "guide")
RELEASES = os.path.join(REPO, "docs", "releases")
SHOTS = os.path.join(REPO, "docs", "images", "readme")  # the readme's screenshots, also used on the site
GITHUB = "https://github.com/SeniorMatt/kinoklip"
SITE_URL = "https://seniormatt.github.io/kinoklip/"

# The guide's contents, in reading order. An article that is not listed ends up under "More", with a warning.
START = ["install-kinoklip", "getting-started", "import-your-clips", "use-free-stock-media", "cut-and-arrange-clips", "colour-correct-a-clip",
         "export-for-youtube"]
GROUPS = [
    ("Start here", START),
    ("Editing", ["transitions", "fade-to-black", "change-clip-speed", "freeze-a-frame", "keyframe-animation",
                 "zoom-crop-and-picture-in-picture", "vertical-video", "stabilize-a-shaky-clip",
                 "line-up-clips-by-sound", "edit-by-text", "change-the-frame-rate-of-a-timeline"]),
    ("Titles and subtitles", ["add-a-title", "animate-a-title", "add-layers-to-a-title",
                              "type-text-on-with-write-on",
                              "emoji-in-titles-and-captions", "add-subtitles"]),
    ("Color", ["color-page-in-detail", "change-the-colour-of-one-object", "use-a-lut", "use-agx"]),
    ("Compositing and effects", ["compositing-page", "compositing-page-in-detail", "remove-a-green-screen", "remove-a-background",
                                 "follow-a-person-with-magic-mask", "hide-part-of-the-picture",
                                 "track-and-warp-a-picture", "track-the-camera", "camera-and-screen-looks",
                                 "sharpen-repair-and-damage-effects", "effects-that-use-other-frames",
                                 "test-patterns-and-looks", "use-shadertoy-shaders"]),
    ("Audio", ["record-a-voice-over", "fade-audio-and-add-music", "even-out-clip-volumes", "automate-volume-over-time",
               "lower-music-under-a-voice-ducking", "remove-noise-from-a-clip", "change-pitch-and-equalize-a-clip",
               "add-effects-to-an-audio-track", "separate-audio-from-video",
               "send-tracks-to-a-bus-flip-phase-and-eq-presets", "check-your-mix-spectrum-phase-and-monitor",
               "make-your-audio-loud-enough-for-youtube"]),
    ("Keyboard", ["use-the-shortcuts-of-your-old-editor", "vim-quick-start", "vim-cheat-sheet", "edit-with-vim-keys"]),
    ("Other programs", ["move-a-timeline-to-another-editor", "install-and-write-plugins",
                        "control-kinoklip-from-the-command-line", "control-kinoklip-from-an-ai-assistant"]),
    ("Problems and settings", ["change-the-interface", "use-two-monitors", "relink-missing-files", "smooth-playback", "send-a-log-file-with-a-bug-report",
                               "move-your-settings-to-another-computer"]),
]
# Pages that moved keep an address that sends the reader on: {old path: new path}. "guide/readme" is the
# guide's start page in the app's index.
REDIRECTS = {"guide/readme": "guide/", "features": ""}
# The screenshots the site's own pages use (from docs/images/readme).
SITE_SHOTS = ["edit.png"]
# The site's own pages: {page: (file in website/pages, description)}
PAGES = {
    "index": ("home", "Kinoklip is a free, open source video editor for Linux with the layout and shortcuts of DaVinci Resolve."),
    "download": ("download", "Download Kinoklip for Linux (AppImage, Flatpak) or Windows, and what your computer needs."),
    "about": ("about", "Who makes Kinoklip, privacy, and picture credits."),
    "report-a-bug": ("report", "How to report a Kinoklip bug."),
}
VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr", "path",
        "circle", "rect", "line", "stop", "polyline", "polygon", "ellipse"}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def version():
    m = re.search(r"project\([^)]*VERSION\s+(\d+\.\d+\.\d+)", read(os.path.join(REPO, "CMakeLists.txt")))
    if not m:
        sys.exit("No VERSION in CMakeLists.txt")
    return m.group(1)


def meta(description):
    return "---\nmyst:\n  html_meta:\n    description: %s\n---\n" % json.dumps(description, ensure_ascii=False)


def toctree(entries, caption="", hidden=False):
    return "```{toctree}\n%s%s:maxdepth: 1\n\n%s\n```\n" % (
        ":caption: %s\n" % caption if caption else "", ":hidden:\n" if hidden else "", "\n".join(entries))


def slug(name):
    return re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")


# ---------------------------------------------------------------- links

class Links:
    """Points the links of a Markdown file at the site: articles stay links to files, other repo files go to GitHub."""

    def __init__(self, src_dir, root, articles, warnings):
        self.src_dir, self.root, self.articles, self.warnings = src_dir, root, articles, warnings

    def fix(self, target):
        if re.match(r"^([a-z][a-z0-9+.-]*:|#|//)", target, re.I):
            return target
        path, _, frag = target.partition("#")
        frag = "#" + frag if frag else ""
        full = os.path.normpath(os.path.join(self.src_dir, path))
        if full in self.articles:
            return "%sguide/%s.md%s" % (self.root, self.articles[full], frag)
        if full == os.path.join(GUIDE, "readme.md"):
            return "%sguide/index.md%s" % (self.root, frag)
        images = os.path.join(GUIDE, "images") + os.sep
        if full.startswith(images):
            return "%sguide/images/%s" % (self.root, os.path.relpath(full, images))
        rel = os.path.relpath(full, REPO).replace(os.sep, "/")
        if rel.startswith("..") or not os.path.exists(full):
            self.warnings.append("missing file: %s (linked from %s)" % (target, os.path.relpath(self.src_dir, REPO)))
        return "%s/%s/main/%s%s" % (GITHUB, "tree" if os.path.isdir(full) else "blob", rel, frag)

    def apply(self, text):
        out, fence = [], False
        for line in text.split("\n"):
            if line.lstrip().startswith("```"):
                fence = not fence
            elif not fence:
                line = re.sub(r"(\]\()([^)\s]+)", lambda m: m.group(1) + self.fix(m.group(2)), line)
                line = re.sub(r"\b(href|src|srcset)=\"([^\"]+)\"", lambda m: '%s="%s"' % (m.group(1), self.fix(m.group(2))), line)
            out.append(line)
        return "\n".join(out)


# ---------------------------------------------------------------- pages

def stage_guide(stage, warnings):
    index = json.loads(read(os.path.join(GUIDE, "index.json")))
    by_id = {a["id"]: a for a in index["articles"]}
    for f in sorted(os.listdir(GUIDE)):
        if f.endswith(".md") and f not in ("readme.md", "topics.md") and f not in {a["file"] for a in by_id.values()}:
            sys.exit("docs/guide/%s is not in docs/guide/index.json" % f)
    articles = {os.path.join(GUIDE, a["file"]): i for i, a in by_id.items()}
    listed = [i for _, ids in GROUPS for i in ids]
    for i in listed:
        if i not in by_id:
            sys.exit("GROUPS names an unknown article: " + i)
    groups = [(name, ids) for name, ids in GROUPS]
    rest = [i for i in by_id if i not in listed]
    if rest:
        warnings.append("not in GROUPS, listed under More: " + ", ".join(rest))
        groups.append(("More", rest))

    shutil.copytree(os.path.join(GUIDE, "images"), os.path.join(stage, "guide", "images"))
    links = Links(GUIDE, "../", articles, warnings)
    for i, a in by_id.items():
        write(os.path.join(stage, "guide", i + ".md"), meta(a["summary"]) + links.apply(read(os.path.join(GUIDE, a["file"]))))

    topics = []
    for name, ids in groups:
        lines = "\n".join("- [%s](../guide/%s.md). %s" % (by_id[i]["title"], i, by_id[i]["summary"]) for i in ids)
        if ids is groups[0][1]:
            lines = re.sub(r"^- ", "1. ", lines, flags=re.M)
            lines = "Read in this order, these articles take you from the download to a finished video.\n\n" + lines
        write(os.path.join(stage, "topics", slug(name) + ".md"), meta("Kinoklip guide: %s." % name)
              + "# %s\n\n%s\n\n%s" % (name, lines, toctree(["../guide/" + i for i in ids], hidden=True)))
        topics.append("topics/" + slug(name))

    lists = "\n\n".join("## [%s](../topics/%s.md)\n\n%s" % (
        name, slug(name), "\n".join("- [%s](%s.md)" % (by_id[i]["title"], i) for i in ids)) for name, ids in groups)
    write(os.path.join(stage, "guide", "index.md"), meta("How to use Kinoklip: every article of the guide, by subject.")
          + """# All articles

Each article explains one job, step by step. Kinoklip has the layout and the shortcuts of DaVinci Resolve, so tutorials for Resolve's Edit page mostly work here too.

%s

## Reference

- [Keyboard shortcuts](%s/blob/main/docs/keymap-resolve-windows.md), and the [presets of other editors](%s/blob/main/docs/keymaps/readme.md)
- [Every menu entry](%s/blob/main/docs/menu-reference.md)
- [Every effect](%s/blob/main/docs/effects-library-status.md)
""" % (lists, GITHUB, GITHUB, GITHUB, GITHUB))
    return articles, topics


def stage_pages(stage, topics):
    for page, (name, description) in PAGES.items():
        text = read(os.path.join(SRC, "pages", name + ".md"))
        text = text.replace("{{version}}", version()).replace("{{dl}}", GITHUB + "/releases/latest/download")
        if page == "index":
            text += "\n" + toctree(["guide/index"] + topics, "Guide", True)
            text += "\n" + toctree(["download", "releases", "report-a-bug", "about", "GitHub <%s>" % GITHUB], "Kinoklip", True)
        write(os.path.join(stage, page + ".md"), meta(description) + text)
    write(os.path.join(stage, "404.md"), "---\norphan: true\n---\n# Page not found\n\n"
          "It may have moved. Use the search, or go to the [guide](guide/index.md).\n")


def semver_key(name):
    m = re.match(r"v(\d+)\.(\d+)\.(\d+)(?:-([a-z]+)\.(\d+))?$", name)
    if not m:
        return None
    a, b, c, tag, num = m.groups()
    pre = 0 if tag else 1  # a pre-release sorts below its final release
    tagrank = {"alpha": 0, "beta": 1}.get(tag or "", 2)
    # 0.18.0 follows 1.17.x: the numbers went back below 1.0 there.
    era = 1 if int(a) >= 1 else 2 if int(b) >= 18 else 0
    return (era, int(a), int(b), int(c), pre, tagrank, int(num or 0))


def release_list():
    items = []
    for f in os.listdir(RELEASES):
        base = os.path.splitext(f)[0]
        key = semver_key(base)
        if key:
            items.append((key, base, os.path.join(RELEASES, f)))
    items.sort(reverse=True)
    return items


def stage_releases(stage, articles, warnings):
    items = release_list()
    links = Links(RELEASES, "", articles, warnings)
    parts, older = [], []
    for n, (_, base, path) in enumerate(items):
        if n >= 5:
            older.append('- <a id="%s"></a>[%s](%s/releases/tag/%s)' % (base, base[1:], GITHUB, base))
            continue
        text = re.sub(r"\A\s*# .*\n", "", links.apply(read(path)))
        # The notes' own headings go below the version's heading, whatever level a file starts at.
        levels = sorted({len(m) for m in re.findall(r"^(#{2,6}) ", text, re.M)})
        text = re.sub(r"^(#{2,6}) ", lambda m: "#" * (3 + levels.index(len(m.group(1)))) + " ", text, flags=re.M)
        parts.append('<a id="%s"></a>\n\n## %s\n\n%s' % (base, base[1:], text.strip()))
    write(os.path.join(stage, "releases.md"), meta("What changed in each Kinoklip release.")
          + "# Release notes\n\nWhat changed, newest first. To install a version, go to [Download](download.md).\n\n"
          + "\n\n".join(parts) + "\n\n## Older versions\n\n" + "\n".join(older) + "\n")
    return len(items)


# ---------------------------------------------------------------- build

def build(out, base):
    warnings = []
    stage = out.rstrip("/") + "_src"
    for d in (stage, out):
        shutil.rmtree(d, ignore_errors=True)
    os.makedirs(stage)
    shutil.copy(os.path.join(SRC, "conf.py"), stage)
    shutil.copytree(os.path.join(SRC, "_static"), os.path.join(stage, "_static"))
    for f in SITE_SHOTS:
        os.makedirs(os.path.join(stage, "_static", "shots"), exist_ok=True)
        shutil.copy(os.path.join(SHOTS, f), os.path.join(stage, "_static", "shots", f))
    articles, topics = stage_guide(stage, warnings)
    releases = stage_releases(stage, articles, warnings)
    stage_pages(stage, topics)
    for w in sorted(set(warnings)):
        print("warning:", w)

    subprocess.run([sys.executable, "-m", "sphinx", "-q", "-W", "--keep-going", "-b", "dirhtml", stage, out],
                   check=True, env={**os.environ, "KK_SITE_VERSION": version()})

    # GitHub Pages shows 404.html at any depth, so its links have to start at the root.
    lost = read(os.path.join(out, "404", "index.html")).replace('"../', '"' + base)
    shutil.rmtree(os.path.join(out, "404"))
    write(os.path.join(out, "404.html"), lost)
    for old, new in REDIRECTS.items():
        target = "../" * (old.count("/") + 1) + new
        write(os.path.join(out, old, "index.html"), '<!doctype html>\n<html lang="en"><head><meta charset="utf-8"><title>Moved</title>'
              '<meta http-equiv="refresh" content="0; url=%s"><link rel="canonical" href="%s"></head>'
              '<body><p>This page is now <a href="%s">here</a>.</p></body></html>\n' % (target, SITE_URL + new, target))
    write(os.path.join(out, ".nojekyll"), "")
    shutil.rmtree(os.path.join(out, ".doctrees"), ignore_errors=True)
    shutil.rmtree(stage)
    print("Built %s (Kinoklip %s): %d articles, %d releases" % (out, version(), len(articles), releases))
    return warnings


# ---------------------------------------------------------------- check

class Scan(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.links = []
        self.ids = set()
        self.stack = []
        self.errors = []

    def handle_starttag(self, tag, attrs):
        a = dict(attrs)
        if "id" in a:
            self.ids.add(a["id"])
        for k in ("href", "src"):
            if k in a and a[k] is not None:
                self.links.append((k, a[k], self.getpos()[0]))
        if tag not in VOID:
            self.stack.append((tag, self.getpos()[0]))

    def handle_startendtag(self, tag, attrs):
        a = dict(attrs)
        if "id" in a:
            self.ids.add(a["id"])
        for k in ("href", "src"):
            if k in a and a[k] is not None:
                self.links.append((k, a[k], self.getpos()[0]))

    def handle_endtag(self, tag):
        if tag in VOID:
            return
        if not self.stack or self.stack[-1][0] != tag:
            self.errors.append("line %d: unexpected </%s> (open: %s)" % (self.getpos()[0], tag, self.stack[-1] if self.stack else None))
            for i in range(len(self.stack) - 1, -1, -1):
                if self.stack[i][0] == tag:
                    del self.stack[i:]
                    break
        else:
            self.stack.pop()


def check(out, base):
    pages = {}
    for dp, _, files in os.walk(out):
        for f in files:
            if f.endswith(".html"):
                p = os.path.join(dp, f)
                s = Scan()
                s.feed(read(p))
                s.close()
                for tag, line in s.stack:
                    s.errors.append("line %d: <%s> never closed" % (line, tag))
                pages[p] = s
    bad = 0
    for p, s in sorted(pages.items()):
        rel = os.path.relpath(p, out)
        for e in s.errors:
            print("%s: %s" % (rel, e))
            bad += 1
        for kind, link, line in s.links:
            if re.match(r"^([a-z][a-z0-9+.-]*:|//)", link, re.I):
                continue
            path, _, frag = link.partition("#")
            if link.startswith("/"):
                if rel != "404.html" or not link.startswith(base):
                    print("%s:%d: absolute link %s" % (rel, line, link))
                    bad += 1
                    continue
                path = re.split(r"[?#]", link[len(base):])[0]
                target = os.path.join(out, path)
            elif not path:
                target = p
            else:
                target = os.path.normpath(os.path.join(os.path.dirname(p), path.split("?")[0]))
            if os.path.isdir(target):
                target = os.path.join(target, "index.html")
            if not os.path.exists(target):
                print("%s:%d: broken %s %s" % (rel, line, kind, link))
                bad += 1
                continue
            if frag and target in pages and frag not in pages[target].ids:
                print("%s:%d: no anchor #%s in %s" % (rel, line, frag, os.path.relpath(target, out)))
                bad += 1
    print("Checked %d pages: %s" % (len(pages), "all fine" if not bad else "%d problems" % bad))
    return bad


def main():
    ap = argparse.ArgumentParser(description="Build the Kinoklip website")
    ap.add_argument("--out", default=os.path.join(REPO, "_site"))
    ap.add_argument("--base", default="/kinoklip/", help="absolute base path, used only by 404.html")
    ap.add_argument("--check", action="store_true", help="check links, images, anchors and tags after the build")
    args = ap.parse_args()
    warnings = build(args.out, args.base)
    if args.check and (check(args.out, args.base) or warnings):
        sys.exit(1)


if __name__ == "__main__":
    main()
