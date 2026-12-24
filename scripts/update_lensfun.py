#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Makes resources/lensfun/database.qz, the lens profiles of the Lens Correction effect.

The data is the database of the lensfun project (https://github.com/lensfun/lensfun, data/db,
CC BY-SA 3.0), taken from one pinned commit. Its XML files are joined, comments and indentation
removed, and compressed the way qUncompress() reads it. The SHA-256 of the joined XML is
checked, so the same commit always gives the same data.

Usage: scripts/update_lensfun.py            fetch the pinned commit and write the file
To move to newer data: change COMMIT, run with --print-sha and put the value in SHA256.
"""
import hashlib
import io
import pathlib
import re
import struct
import sys
import tarfile
import urllib.request
import zlib

COMMIT = "4305b30012fc9fff7fe167dafd140116837be698"
SHA256 = "ec2223f8056f2b0d12f7f8a52dd896cb1f9e5dc99694b954910dd2d139f60134"
URL = "https://github.com/lensfun/lensfun/archive/%s.tar.gz" % COMMIT
OUT = pathlib.Path(__file__).resolve().parent.parent / "resources" / "lensfun" / "database.qz"


def main():
    with urllib.request.urlopen(URL, timeout=120) as reply:
        archive = reply.read()
    files = {}
    with tarfile.open(fileobj=io.BytesIO(archive), mode="r:gz") as tar:
        for member in tar.getmembers():
            parts = member.name.split("/")
            if len(parts) == 4 and parts[1:3] == ["data", "db"] and parts[3].endswith(".xml"):
                files[parts[3]] = tar.extractfile(member).read().decode("utf-8")
    bodies = []
    for name in sorted(files):
        text = re.sub(r"<!--.*?-->", "", files[name], flags=re.S)
        body = re.search(r"<lensdatabase[^>]*>(.*)</lensdatabase>", text, flags=re.S)
        if body:
            bodies.append(re.sub(r">\s+<", "><", body.group(1).strip()))
    xml = ('<lensdatabase version="2">\n' + "\n".join(bodies) + "\n</lensdatabase>\n").encode()
    digest = hashlib.sha256(xml).hexdigest()
    if "--print-sha" in sys.argv:
        print(digest)
    elif digest != SHA256:
        sys.exit("lensfun data does not match the pinned SHA-256 (got %s)" % digest)
    OUT.write_bytes(struct.pack(">I", len(xml)) + zlib.compress(xml, 9))
    print("%s: %d files, %d bytes of XML, %d compressed" % (OUT, len(bodies), len(xml), OUT.stat().st_size))


if __name__ == "__main__":
    main()
