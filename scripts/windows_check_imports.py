#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Finds "entry point not found" problems in a packaged Windows folder before a user does.

Usage (MSYS2 shell): windows_check_imports.py <bin dir>

For every program and DLL in the folder (not the plugin sub folders) and every DLL it imports that is also in
the folder, checks with objdump that the imported function names exist in that DLL's export table.
"""
import os
import re
import subprocess
import sys


def objdump(path):
    return subprocess.run(["objdump", "-p", path], capture_output=True, text=True, errors="replace").stdout


def exports(path, cache={}):
    if path in cache:
        return cache[path]
    names = set()
    inside = False
    for line in objdump(path).splitlines():
        if "[Ordinal/Name Pointer] Table" in line:
            inside = True
            continue
        if inside:
            m = re.match(r"\s*\[\s*\d+\]\s+\+base\[\s*\d+\]\s+[0-9a-f]+\s+(\S+)", line)
            if m:
                names.add(m.group(1))
            elif line.strip() == "" and names:
                break
    cache[path] = names
    return names


def imports(path):
    result = {}
    current = None
    for line in objdump(path).splitlines():
        m = re.match(r"\s*DLL Name: (\S+)", line)
        if m:
            current = m.group(1)
            result.setdefault(current, [])
            continue
        m = re.match(r"\s+[0-9a-f]+\s+[0-9a-f]+\s+\s*(\S+)\s*$", line) or re.match(r"\s+[0-9a-f]+\s+(\d+)\s+(\S+)\s*$", line)
        if current and m:
            result[current].append(m.group(m.lastindex))
    return result


def main():
    bin_dir = sys.argv[1]
    local = {f.lower(): os.path.join(bin_dir, f) for f in os.listdir(bin_dir) if f.lower().endswith(".dll")}
    bad = 0
    for f in sorted(os.listdir(bin_dir)):
        if not f.lower().endswith((".exe", ".dll")):
            continue
        for dll, funcs in imports(os.path.join(bin_dir, f)).items():
            target = local.get(dll.lower())
            if not target:
                continue
            have = exports(target)
            for fn in funcs:
                if fn not in have and not fn.startswith("0x"):
                    print(f"{f}: needs {fn} from {dll}, which does not export it")
                    bad += 1
                    break
    print(f"import check: {bad} problems")
    return 0


if __name__ == "__main__":
    sys.exit(main())
