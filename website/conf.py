# Sphinx settings of the website. scripts/build_website.py prepares the pages and runs Sphinx.
import os

project = "Kinoklip"
author = "SeniorMatt"
copyright = "SeniorMatt and contributors"
version = release = os.environ.get("KK_SITE_VERSION", "")

extensions = ["myst_parser"]
myst_enable_extensions = ["html_image"]
myst_heading_anchors = 4
source_suffix = {".md": "markdown"}
exclude_patterns = ["_build"]
nitpicky = True

html_theme = "furo"
html_title = "Kinoklip"
html_logo = "_static/kinoklip-icon.png"
html_favicon = "_static/kinoklip-icon.png"
html_static_path = ["_static"]
html_css_files = ["site.css"]
html_baseurl = "https://seniormatt.github.io/kinoklip/"
html_copy_source = False
html_show_sphinx = False
html_theme_options = {
    "source_repository": "https://github.com/SeniorMatt/kinoklip/",
    "source_branch": "main",
    "source_directory": "docs/",
    "top_of_page_buttons": ["edit"],
    "footer_icons": [],
    # KDE's Breeze colours, light and dark.
    "light_css_variables": {
        "color-brand-primary": "#1b6ca8", "color-brand-content": "#1b6ca8", "color-brand-visited": "#7d4a96",
        "color-background-secondary": "#f4f5f6", "color-sidebar-background-border": "#c9ccce",
    },
    "dark_css_variables": {
        "color-brand-primary": "#62b8f2", "color-brand-content": "#62b8f2", "color-brand-visited": "#c39bd8",
        "color-background-primary": "#1b1e20", "color-background-secondary": "#232629",
        "color-sidebar-background-border": "#454a50",
    },
}

WRITTEN = {"index": "home", "download": "download", "about": "about", "report-a-bug": "report"}


def edit_link(app, pagename, templatename, context, doctree):
    """Articles are edited in docs/guide, the site's own pages in website/pages; generated pages have no link."""
    if pagename in WRITTEN:
        context["theme_source_edit_link"] = (
            "https://github.com/SeniorMatt/kinoklip/edit/main/website/pages/%s.md" % WRITTEN[pagename])
    elif not pagename.startswith("guide/") or pagename == "guide/index":
        context["theme_top_of_page_buttons"] = []


def setup(app):
    app.connect("html-page-context", edit_link)
