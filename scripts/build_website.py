#!/usr/bin/env python3
"""Build the Kinoklip website (static, for GitHub Pages under /kinoklip/).

Uses only the Python standard library and the `markdown` module.

    python3 scripts/build_website.py              # writes _site/
    python3 scripts/build_website.py --out dir    # another output directory
    python3 scripts/build_website.py --check      # build, then check every link, image and tag
    python3 -m http.server -d _site               # look at it

Every link is relative, so the site works under any base path. Only 404.html needs an
absolute base (--base, default /kinoklip/).
"""
import argparse
import html
import json
import os
import re
import shutil
import sys
from html.parser import HTMLParser

try:
    import markdown
except ImportError:
    sys.exit("The 'markdown' module is missing: pip install markdown")

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(REPO, "website")
GUIDE = os.path.join(REPO, "docs", "guide")
RELEASES = os.path.join(REPO, "docs", "releases")
SHOTS = os.path.join(REPO, "docs", "images", "readme")  # the readme's screenshots, also used on the site
GITHUB = "https://github.com/SeniorMatt/kinoklip"

# The guide's contents, in reading order. An article that is not listed ends up under "More", with a warning.
START = ["install-kinoklip", "getting-started", "import-your-clips", "cut-and-arrange-clips", "colour-correct-a-clip",
         "export-for-youtube"]
GROUPS = [
    ("Start here", START),
    ("Editing", ["transitions", "fade-to-black", "change-clip-speed", "freeze-a-frame", "keyframe-animation",
                 "zoom-crop-and-picture-in-picture", "vertical-video", "stabilize-a-shaky-clip",
                 "line-up-clips-by-sound", "change-the-frame-rate-of-a-timeline"]),
    ("Titles and subtitles", ["add-a-title", "add-layers-to-a-title", "type-text-on-with-write-on",
                              "emoji-in-titles-and-captions", "add-subtitles"]),
    ("Color", ["color-page-in-detail", "change-the-colour-of-one-object", "use-a-lut", "use-agx"]),
    ("Compositing and effects", ["compositing-page", "compositing-page-in-detail", "remove-a-green-screen", "remove-a-background",
                                 "follow-a-person-with-magic-mask", "hide-part-of-the-picture",
                                 "track-and-warp-a-picture", "camera-and-screen-looks",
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
    ("Problems and settings", ["change-the-interface", "relink-missing-files", "smooth-playback", "send-a-log-file-with-a-bug-report",
                               "move-your-settings-to-another-computer"]),
]
# Pages that moved keep an address that sends the reader on: {old path: new path}. "guide/readme" is the
# guide's start page in the app's index.
REDIRECTS = {"guide/readme": "guide/", "features": ""}
# The screenshots the site's own pages use (from docs/images/readme).
SITE_SHOTS = ["edit.png"]

VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "source", "track", "wbr", "path", "circle", "rect", "line", "stop"}


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


# ---------------------------------------------------------------- templates

def version_info():
    m = re.search(r"project\([^)]*VERSION\s+(\d+)\.(\d+)\.(\d+)", read(os.path.join(REPO, "CMakeLists.txt")))
    if not m:
        sys.exit("No VERSION in CMakeLists.txt")
    a, b, c = m.groups()
    full = "%s.%s.%s" % (a, b, c)
    short = "%s.%s" % (a, b) if c == "0" else full
    return full, short


class Site:
    def __init__(self, out, base):
        self.out = out
        self.base = base
        self.version, self.version_short = version_info()
        self.sidebar = None  # set by build_guide(): function(root, rel) -> html
        self.partials = {}
        pdir = os.path.join(SRC, "partials")
        for name in os.listdir(pdir):
            self.partials[os.path.splitext(name)[0]] = read(os.path.join(pdir, name)).rstrip("\n")
        self.layout = read(os.path.join(SRC, "layout.html"))

    def expand(self, text, depth=0):
        def sub(m):
            name = m.group(1)
            if name not in self.partials:
                sys.exit("Unknown partial: " + name)
            return self.expand(self.partials[name], depth + 1) if depth < 5 else ""
        return re.sub(r"\{\{>\s*([\w-]+)\s*\}\}", sub, text)

    def fill(self, text, ctx):
        text = self.expand(text)

        def sub(m):
            if m.group(1) not in ctx:
                sys.exit("Unknown placeholder: " + m.group(0))
            return ctx[m.group(1)]
        return re.sub(r"\{\{(\w+)\}\}", sub, text)

    def md_page(self, rel, name, title, description, nav=None):
        """A page written in Markdown (website/pages/<name>.md). Its links are written as seen from one folder down."""
        text = read(os.path.join(SRC, "pages", name + ".md"))
        text = text.replace("{{dl}}", GITHUB + "/releases/latest/download")
        content = render_md(text)[0]
        if "/" not in rel:
            content = content.replace('href="../', 'href="')
        self.page(rel, title, description, content, nav=nav, body_is_template=True)

    def page(self, rel, title, description, body, nav=None, root=None, body_is_template=False, extra=None):
        """Write one page. rel is the output path like 'features/index.html'."""
        depth = rel.count("/")
        root = root if root is not None else "../" * depth
        ctx = {"root": root, "version": self.version, "version_short": self.version_short}
        for k in ("guide", "download", "releases"):
            ctx["cur_" + k] = ' aria-current="page"' if nav == k else ""
        ctx.update(extra or {})
        if body_is_template:
            body = self.fill(body, ctx)
        header = self.fill(self.partials["header"], ctx)
        footer = self.fill(self.partials["footer"], ctx)
        sidebar = self.sidebar(root, rel) if self.sidebar else ""
        page = self.layout
        for k, v in (("title", html.escape(title)), ("description", html.escape(description, quote=True)), ("root", root),
                     ("header", header), ("sidebar", sidebar), ("footer", footer)):
            page = page.replace("{{%s}}" % k, v)
        page = page.replace("{{body}}", body)
        write(os.path.join(self.out, rel), page)


# ---------------------------------------------------------------- markdown

def gh_slug(value, sep="-"):
    value = re.sub(r"<[^>]+>", "", value).lower().strip()
    value = re.sub(r"[^\w\- ]", "", value, flags=re.UNICODE)
    return value.replace(" ", sep)


LIST_RE = re.compile(r"^(\s*)([-*+]|\d+[.)])\s+")


def normalize_md(text):
    """GitHub accepts 2 and 3 space list indents and lists right after a paragraph; Python-Markdown wants 4 and a blank line."""
    lines = text.split("\n")
    out = []
    stack = [0]
    fence = None  # (old_indent, new_indent)
    prev = ""
    for line in lines:
        stripped = line.strip()
        indent = len(line) - len(line.lstrip(" "))
        if fence is not None:
            if stripped.startswith("```"):
                out.append(" " * fence[1] + stripped)
                fence = None
            else:
                out.append(" " * fence[1] + line[min(indent, fence[0]):] if stripped else "")
            prev = line
            continue
        if not stripped:
            out.append("")
            prev = ""
            continue
        while stack[-1] > indent:
            stack.pop()
        if indent > stack[-1]:
            stack.append(indent)
        new = 4 * (len(stack) - 1) + (indent - stack[-1])
        if indent == 0:
            stack = [0]
        is_list = bool(LIST_RE.match(line))
        is_table = stripped.startswith("|")
        if prev.strip() and (is_list or is_table) and not LIST_RE.match(prev) and not prev.lstrip().startswith("|") \
                and (len(prev) - len(prev.lstrip(" "))) == 0 and indent == 0 and out and out[-1] != "":
            out.append("")
        if is_list and prev.strip() and (len(prev) - len(prev.lstrip(" "))) > indent and out and out[-1] != "":
            out.append("")
        if stripped.startswith("```"):
            fence = (indent, new)
            out.append(" " * new + stripped)
        else:
            out.append(" " * new + line.lstrip(" "))
        prev = line
    return "\n".join(out)


def render_md(text):
    md = markdown.Markdown(extensions=["tables", "fenced_code", "toc", "sane_lists", "attr_list"],
                           extension_configs={"toc": {"slugify": gh_slug, "permalink": False}})
    out = md.convert(normalize_md(text))
    toc = []
    for t in md.toc_tokens:
        if t["level"] == 1:
            for c in t["children"]:
                toc.append((c["id"], c["name"], c["level"]))
            continue
        toc.append((t["id"], t["name"], t["level"]))
        for c in t.get("children", []):
            if c["level"] == 3:
                toc.append((c["id"], c["name"], c["level"]))
    md.reset()
    return out, toc


class LinkFixer:
    """Rewrites links in rendered markdown: guide articles to site pages, images to copied files, other repo files to GitHub."""

    def __init__(self, src_dir, root, article_files, warnings):
        self.src_dir = src_dir
        self.root = root
        self.article_files = article_files  # abs path -> id
        self.warnings = warnings

    def fix(self, target, is_img):
        if re.match(r"^([a-z][a-z0-9+.-]*:|#|//)", target, re.I):
            return target
        path, _, frag = target.partition("#")
        frag = "#" + frag if frag else ""
        if not path:
            return target
        full = os.path.normpath(os.path.join(self.src_dir, html.unescape(path)))
        if full in self.article_files:
            return "%sguide/%s/%s" % (self.root, self.article_files[full], frag)
        if full == os.path.join(GUIDE, "readme.md"):
            return "%sguide/%s" % (self.root, frag)
        gi = os.path.join(GUIDE, "images") + os.sep
        if is_img and full.startswith(gi):
            return "%sguide/images/%s" % (self.root, os.path.relpath(full, gi))
        rel = os.path.relpath(full, REPO)
        if rel.startswith(".."):
            self.warnings.append("link leaves the repo: " + target)
            return target
        if not os.path.exists(full):
            self.warnings.append("missing repo file: %s (from %s)" % (rel, self.src_dir))
        kind = "tree" if os.path.isdir(full) else "blob"
        return "%s/%s/main/%s%s" % (GITHUB, kind, rel.replace(os.sep, "/"), frag)

    def apply(self, htmltext):
        def sub(m):
            attr, q, val = m.group(1), m.group(2), m.group(3)
            return '%s=%s%s%s' % (attr, q, self.fix(val, attr == "src"), q)
        return re.sub(r'\b(href|src)=(["\'])(.*?)\2', sub, htmltext)


# ---------------------------------------------------------------- guide

def plain_text(htmltext):
    t = re.sub(r"<(script|style)[^>]*>.*?</\1>", " ", htmltext, flags=re.S)
    t = re.sub(r"<[^>]+>", " ", t)
    return re.sub(r"\s+", " ", html.unescape(t)).strip()


def build_guide(site, warnings):
    index = json.loads(read(os.path.join(GUIDE, "index.json")))
    articles = index["articles"]
    # An article that is not in index.json yet still gets a page (title and summary taken from the file).
    known = {a["file"] for a in articles}
    for f in sorted(os.listdir(GUIDE)):
        if f.endswith(".md") and f not in known and f not in ("readme.md", "topics.md"):
            text = read(os.path.join(GUIDE, f))
            title = re.match(r"\s*# (.+)", text)
            para = re.search(r"^(?!#)(\S.*(?:\n\S.*)*)", text.split("\n", 1)[1].lstrip(), re.M)
            summary = re.sub(r"\s+", " ", para.group(1)).split(". ")[0].rstrip(".") + "." if para else ""
            summary = re.sub(r"\[([^\]]+)\]\([^)]*\)", r"\1", summary).replace("**", "")
            articles.append({"id": f[:-3], "title": title.group(1) if title else f[:-3], "file": f, "summary": summary, "keywords": []})
            warnings.append("%s is not in index.json; using its first paragraph as summary" % f)
    by_id = {a["id"]: a for a in articles}
    article_files = {os.path.join(GUIDE, a["file"]): a["id"] for a in articles}
    groups = []
    seen = set()
    for name, ids in GROUPS:
        for i in ids:
            if i not in by_id:
                warnings.append("guide group names unknown article: " + i)
        ids = [i for i in ids if i in by_id]
        groups.append((name, ids))
        seen.update(ids)
    rest = [a["id"] for a in articles if a["id"] not in seen]
    if rest:
        groups.append(("More", rest))
    start = [i for i in START if i in by_id]

    shutil.copytree(os.path.join(GUIDE, "images"), os.path.join(site.out, "guide", "images"), dirs_exist_ok=True)

    # the page of every article, rendered first so the search index can use the text
    pages = {}
    for aid, a in by_id.items():
        src = read(os.path.join(GUIDE, a["file"]))
        src = re.sub(r"\A\s*# .*\n", "", src, count=1)
        fixer = LinkFixer(GUIDE, "../../", article_files, warnings)
        content, toc = render_md(src)
        pages[aid] = (fixer.apply(content), toc)

    # search index
    data = []
    for aid, a in by_id.items():
        content, toc = pages[aid]
        data.append({"id": aid, "title": a["title"], "summary": a["summary"], "keywords": a.get("keywords", []),
                     "headings": [{"t": re.sub(r"<[^>]+>", "", n), "a": i} for i, n, lv in toc],
                     "text": plain_text(content)})
    write(os.path.join(site.out, "guide", "search.json"), json.dumps(data, ensure_ascii=False, separators=(",", ":")))

    def sidebar(root, rel):
        current = rel.split("/")[1] if rel.startswith("guide/") and rel.count("/") == 2 else ""
        out = ['<aside class="side"><details open><summary>Contents</summary><nav aria-label="Contents">']
        for name, ids in groups:
            opened = " open" if current in ids or (not current and ids is groups[0][1]) else ""
            out.append("<details%s><summary>%s</summary>" % (opened, html.escape(name)))
            for i in ids:
                cur = ' aria-current="page"' if i == current else ""
                out.append('<a href="%sguide/%s/"%s>%s</a>' % (root, i, cur, html.escape(by_id[i]["title"])))
            out.append("</details>")
        out.append('<a href="%s/blob/main/docs/keymap-resolve-windows.md">All shortcuts</a>' % GITHUB)
        out.append('<a href="%s/blob/main/docs/menu-reference.md">All menus</a>' % GITHUB)
        out.append('<a href="%sreport-a-bug/">Report a bug</a>' % root)
        out.append("</nav></details></aside>")
        return "\n".join(out)
    site.sidebar = sidebar

    # the guide's front page: the six first steps with a line each, then every article by subject
    steps = "\n".join('<li><a href="%s/">%s</a>. %s</li>' % (i, html.escape(by_id[i]["title"]), html.escape(by_id[i]["summary"]))
                      for i in start)
    lists = "\n".join('<section><h3>%s</h3><ul>\n%s\n</ul></section>' % (
        html.escape(name), "\n".join('<li><a href="%s/">%s</a></li>' % (i, html.escape(by_id[i]["title"])) for i in ids))
        for name, ids in groups[1:])
    body = """<h1>Guide</h1>
<p>Each article explains one job, step by step. Kinoklip has the layout and the shortcuts of DaVinci Resolve, so tutorials for Resolve's Edit page mostly work here too.</p>
<h2 id="start-here">Start here</h2>
<p>Read in this order, these six articles take you from the download to a finished video.</p>
<ol>
%s
</ol>
<h2 id="by-subject">By subject</h2>
<div class="columns">
%s
</div>
<h2 id="reference">Reference</h2>
<ul>
<li><a href="%s/blob/main/docs/keymap-resolve-windows.md">Keyboard shortcuts</a>, and the <a href="%s/blob/main/docs/keymaps/readme.md">presets of other editors</a></li>
<li><a href="%s/blob/main/docs/menu-reference.md">Every menu entry</a></li>
<li><a href="%s/blob/main/docs/effects-library-status.md">Every effect</a></li>
</ul>""" % (steps, lists, GITHUB, GITHUB, GITHUB, GITHUB)
    site.page("guide/index.html", "Guide - Kinoklip", "How to use Kinoklip: from install to export, and articles by subject.", body, nav="guide")

    for aid, a in by_id.items():
        content, toc = pages[aid]
        pager = ""
        if aid in start:
            n = start.index(aid)
            links = []
            if n > 0:
                links.append('<a href="../%s/">Previous: %s</a>' % (start[n - 1], html.escape(by_id[start[n - 1]]["title"])))
            if n + 1 < len(start):
                links.append('<a href="../%s/">Next: %s</a>' % (start[n + 1], html.escape(by_id[start[n + 1]]["title"])))
            pager = '<nav class="pager" aria-label="Previous and next article">%s</nav>' % "".join(links)
        heads = [(i, nme) for i, nme, lv in toc if lv == 2]
        contents = ""
        if len(heads) >= 3:
            contents = '<nav class="contents" aria-label="On this page"><b>On this page</b><ol>%s</ol></nav>' % "".join(
                '<li><a href="#%s">%s</a></li>' % (i, re.sub(r"<[^>]+>", "", nme)) for i, nme in heads)
        # As in most wikis: the introduction first, then the contents, then the sections.
        cut = content.find("<h2")
        content = content[:cut] + contents + content[cut:] if contents and cut >= 0 else contents + content
        body = """<h1>%s</h1>
%s
%s
<p class="edit">Found a mistake? <a href="%s/edit/main/docs/guide/%s">Edit this article</a>.</p>""" % (
            html.escape(a["title"]), content, pager, GITHUB, a["file"])
        site.page("guide/%s/index.html" % aid, "%s - Kinoklip guide" % a["title"], a["summary"], body, nav="guide")

    for old, new in REDIRECTS.items():
        target = "../" * (old.count("/") + 1) + new
        site.page(old + "/index.html", "Moved - Kinoklip", "This page has moved.",
                  '<h1>This page has moved</h1>\n<p>It is now <a href="%s">here</a>.</p>' % target)
        redirect_head(site, old + "/index.html", target)
    return by_id


def redirect_head(site, rel, target):
    path = os.path.join(site.out, rel)
    text = read(path)
    text = text.replace("<title>", '<meta http-equiv="refresh" content="0; url=%s">\n<link rel="canonical" href="%s">\n<title>' % (target, target), 1)
    write(path, text)


# ---------------------------------------------------------------- releases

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


def build_releases(site, article_files, warnings):
    items = release_list()
    parts, older = [], []
    for n, (key, base, path) in enumerate(items):
        text = read(path)
        fixer = LinkFixer(RELEASES, "../", article_files, warnings)
        content = fixer.apply(render_md(text)[0])
        content = re.sub(r'(</?h)([345])\b', lambda m: m.group(1) + str(min(int(m.group(2)) + 1, 6)), content)
        content = re.sub(r' id="[^"]*"', "", content)
        if n < 5:
            parts.append('<h2 id="%s">%s</h2>\n%s' % (base, html.escape(base[1:]), content))
        else:
            older.append('<li id="%s"><a href="%s/releases/tag/%s">%s</a></li>' % (base, GITHUB, base, html.escape(base[1:])))
    body = """<h1>Release notes</h1>
<p>What changed, newest first. To install a version, go to <a href="../download/">Download</a>.</p>
%s
<h2 id="older">Older versions</h2>
<ul class="columns">
%s
</ul>""" % ("\n".join(parts), "\n".join(older))
    site.page("releases/index.html", "Release notes - Kinoklip", "What changed in each Kinoklip release.", body, nav="releases")
    return items


# ---------------------------------------------------------------- build

def build(out, base):
    warnings = []
    if os.path.exists(out):
        shutil.rmtree(out)
    os.makedirs(out)
    site = Site(out, base)
    for d in ("css", "js", "static"):
        shutil.copytree(os.path.join(SRC, d), os.path.join(out, d))
    shots = os.path.join(out, "static", "shots")
    os.makedirs(shots)
    for f in SITE_SHOTS:
        shutil.copy(os.path.join(SHOTS, f), os.path.join(shots, f))
    write(os.path.join(out, ".nojekyll"), "")

    by_id = build_guide(site, warnings)
    article_files = {os.path.join(GUIDE, a["file"]): a["id"] for a in by_id.values()}
    items = build_releases(site, article_files, warnings)

    site.md_page("index.html", "home", "Kinoklip, a free video editor for Linux",
                 "Kinoklip is a free, open source video editor for Linux with the layout and shortcuts of DaVinci Resolve.")
    site.md_page("download/index.html", "download", "Download Kinoklip",
                 "Download Kinoklip for Linux (AppImage, Flatpak) or Windows, and what your computer needs.", nav="download")
    site.md_page("about/index.html", "about", "About Kinoklip", "Who makes Kinoklip, privacy, and picture credits.")
    site.md_page("report-a-bug/index.html", "report", "Report a bug - Kinoklip", "How to report a Kinoklip bug.")
    notfound = """<h1>Page not found</h1>
<p>It may have moved. Search above, or go to the <a href="{{root}}guide/">guide</a>.</p>"""
    site.page("404.html", "Page not found - Kinoklip", "Page not found.", notfound, root=base, body_is_template=True)

    for w in sorted(set(warnings)):
        print("warning:", w)
    print("Built %s (Kinoklip %s): %d guide articles, %d releases" % (out, site.version, len(by_id), len(items)))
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
                path = link[len(base):].partition("#")[0]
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
    build(args.out, args.base)
    if args.check and check(args.out, args.base):
        sys.exit(1)


if __name__ == "__main__":
    main()
