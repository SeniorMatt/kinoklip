#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Copies the MSYS2 DLLs a packaged Windows folder needs next to its programs, and checks the result.

Usage (MSYS2 UCRT64 shell, called by scripts/package_windows.sh):
    windows_collect_dlls.py <bin dir> <MSYS2 prefix, e.g. /ucrt64>

ntldd -R lists every DLL a program loads, with the path found through PATH. Every one that lives under the
MSYS2 prefix is copied into <bin dir>; the programs, the Qt plugins and libheif's plugins are the roots.
Afterwards ntldd runs again with a PATH of only <bin dir> and the Windows folders: anything still "not found"
(other than Windows' own api-ms-* / system DLLs) is printed and the exit status is 1.
"""
import os
import shutil
import subprocess
import sys

SYSTEM_OK = ("api-ms-", "ext-ms-")


def ntldd(path, env):
    out = subprocess.run(["ntldd", "-R", path], env=env, capture_output=True, text=True).stdout
    found, missing = [], []
    for line in out.splitlines():
        if "=>" not in line:
            continue
        name, rest = line.strip().split("=>", 1)
        rest = rest.strip()
        if rest.startswith("not found"):
            missing.append(name.strip())
        else:
            found.append(rest.rsplit(" (", 1)[0].strip())
    return found, missing


def roots(bin_dir):
    for dirpath, _, files in os.walk(bin_dir):
        for f in files:
            if f.lower().endswith((".exe", ".dll")):
                yield os.path.join(dirpath, f)


def main():
    bin_dir = os.path.abspath(sys.argv[1])
    prefix = sys.argv[2]
    # ntldd prints Windows paths: compare in that form
    cyg = subprocess.run(["cygpath", "-m", prefix], capture_output=True, text=True).stdout.strip().lower()
    env = dict(os.environ)
    copied = set(f.lower() for f in os.listdir(bin_dir))
    todo = [r for r in roots(bin_dir)]
    done = set()
    while todo:
        root = todo.pop()
        if root in done:
            continue
        done.add(root)
        found, _ = ntldd(root, env)
        for f in found:
            norm = f.replace("\\", "/")
            if not norm.lower().startswith(cyg + "/"):
                continue
            base = os.path.basename(norm)
            if base.lower() in copied:
                continue
            unix = subprocess.run(["cygpath", "-u", norm], capture_output=True, text=True).stdout.strip()
            if os.path.isfile(unix):
                shutil.copy(unix, os.path.join(bin_dir, base))
                copied.add(base.lower())
    # The compiler runtime: always shipped (every C++ DLL and the programs need it)
    for name in ("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll"):
        src = os.path.join(prefix, "bin", name)
        if os.path.isfile(src) and name.lower() not in copied:
            shutil.copy(src, os.path.join(bin_dir, name))
            copied.add(name.lower())
            print(f"added {name} (ntldd did not list it)")
    # check with a clean PATH
    win = os.environ.get("SystemRoot") or os.environ.get("SYSTEMROOT") or r"C:\Windows"
    bin_win = subprocess.run(["cygpath", "-w", bin_dir], capture_output=True, text=True).stdout.strip()
    clean = dict(os.environ)
    clean["PATH"] = ";".join([bin_win, win + r"\System32", win])
    bad = {}
    for root in roots(bin_dir):
        found, missing = ntldd(root, clean)
        for f in found:
            low = f.lower().replace("\\", "/")
            if not low.startswith(bin_win.lower().replace("\\", "/")) and "/windows/" not in low:
                print(f"OUTSIDE {f} (for {os.path.basename(root)})")
        for m in missing:
            # ntldd also lists odd Windows delay-load names (AzureAttest*.dll, wtdccm.dll) for every Qt DLL;
            # an MSYS2 DLL is "lib*", "Qt6*" or lives in the prefix.
            real = m.lower().startswith(("lib", "qt6")) or os.path.exists(os.path.join(prefix, "bin", m))
            if real and not m.lower().startswith(SYSTEM_OK):
                bad.setdefault(m, []).append(os.path.basename(root))
    for m, who in sorted(bad.items()):
        print(f"MISSING {m} (needed by {', '.join(sorted(set(who))[:4])})")
    print(f"collected {len(copied)} DLLs; {len(bad)} still missing")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
