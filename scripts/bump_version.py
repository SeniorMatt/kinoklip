#!/usr/bin/env python3
"""Keeps every version number in the repository the same.

CMakeLists.txt holds the version. The app, the packages, the AppStream file and the website read it
from there while they are built; this script writes it into the files that cannot.

  scripts/bump_version.py 0.18.0      set a new version, before the release
  scripts/bump_version.py --check     exit 1 if a file has another version (GitHub runs this)
  scripts/bump_version.py --packages  after the release: version and checksums of the AUR and Nix
                                      packages, from the release's SHA256SUMS.txt
"""
import base64
import os
import re
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CMAKE = "CMakeLists.txt"
CMAKE_RE = r"(project\(\$\{APP_NAME\} VERSION )(\d+\.\d+\.\d+)"
# file: pattern with the text before the version and the version
FOLLOWERS = {
    ".github/ISSUE_TEMPLATE/%s.yml" % form: r'(placeholder: ")(\d+\.\d+\.\d+)(?=, or nightly)'
    for form in ("bug_report", "feature_request", "resolve_difference")
}
DOWNLOADS = "https://github.com/SeniorMatt/kinoklip/releases/download/v%s/"
PKGBUILD = "packaging/aur/kinoklip-bin/PKGBUILD"
SRCINFO = "packaging/aur/kinoklip-bin/.SRCINFO"
NIX = "packaging/nix/appimage.nix"


def read(name):
    with open(os.path.join(ROOT, name), encoding="utf-8") as f:
        return f.read()


def write(name, text):
    with open(os.path.join(ROOT, name), "w", encoding="utf-8") as f:
        f.write(text)


def put(name, pattern, value, flags=re.M):
    """Replaces what follows group 1 of @p pattern; the pattern must be found."""
    text, n = re.subn(pattern, lambda m: m.group(1) + value, read(name), flags=flags)
    if not n:
        sys.exit("%s: no match for %s" % (name, pattern))
    write(name, text)


def current():
    return re.search(CMAKE_RE, read(CMAKE)).group(2)


def check():
    want, bad = current(), 0
    for name, pattern in FOLLOWERS.items():
        m = re.search(pattern, read(name))
        have = m.group(2) if m else "no version"
        if have != want:
            print("%s has %s, CMakeLists.txt has %s" % (name, have, want))
            bad += 1
    if not os.path.exists(os.path.join(ROOT, "docs/releases/v%s.md" % want)):
        print("docs/releases/v%s.md is missing" % want)
        bad += 1
    if bad:
        sys.exit("Run scripts/bump_version.py %s" % want)
    print("Version %s everywhere" % want)


def bump(version):
    put(CMAKE, CMAKE_RE, version)
    for name, pattern in FOLLOWERS.items():
        put(name, pattern, version)
    print("Set %s. Write docs/releases/v%s.md, and run --packages after the release." % (version, version))


def packages():
    version = current()
    with urllib.request.urlopen(DOWNLOADS % version + "SHA256SUMS.txt", timeout=30) as reply:
        sums = reply.read().decode()
    put(PKGBUILD, r"^(pkgver=).*", version)
    put(PKGBUILD, r"^(pkgrel=).*", "1")
    put(SRCINFO, r"^(\tpkgver = ).*", version)
    put(SRCINFO, r"^(\tpkgrel = ).*", "1")
    put(NIX, r'^(  version = )"[^"]*"', '"%s"' % version)
    if version.startswith("0.") and "\nepoch=" not in read(PKGBUILD):
        put(PKGBUILD, r"^(pkgrel=1)$", "\nepoch=1")
        put(SRCINFO, r"^(\tpkgrel = 1)$", "\n\tepoch = 1")
    for arch in ("x86_64", "aarch64"):
        m = re.search(r"^([0-9a-f]{64})\s+\*?Kinoklip-%s\.AppImage$" % arch, sums, re.M)
        if not m:
            sys.exit("SHA256SUMS.txt of %s has no Kinoklip-%s.AppImage" % (version, arch))
        digest = m.group(1)
        put(PKGBUILD, r"^(sha256sums_%s=).*" % arch, "('%s')" % digest)
        put(SRCINFO, r"^(\tsha256sums_%s = ).*" % arch, digest)
        put(SRCINFO, r"^(\tsource_%s = ).*" % arch, "kinoklip-%s-%s.AppImage::%sKinoklip-%s.AppImage"
            % (version, arch, DOWNLOADS % version, arch))
        sri = base64.b64encode(bytes.fromhex(digest)).decode()
        put(NIX, r'(name = "Kinoklip-%s\.AppImage";\s+hash = )"[^"]*"' % arch, '"sha256-%s"' % sri)
    print("AUR and Nix packages: %s" % version)


if __name__ == "__main__":
    arg = sys.argv[1] if len(sys.argv) == 2 else ""
    if arg == "--check":
        check()
    elif arg == "--packages":
        packages()
    elif re.fullmatch(r"\d+\.\d+\.\d+", arg):
        bump(arg)
    else:
        sys.exit(__doc__)
