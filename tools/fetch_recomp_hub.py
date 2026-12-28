#!/usr/bin/env python3
"""Fetches the pinned Recomp Hub release (github.com/8bitninja64/recomp-hub, GPL-3.0-or-later) that the
packages ship as the game's launcher, checks its SHA-256 and unpacks it.

    python tools/fetch_recomp_hub.py windows|linux [out folder]

Prints the folder holding recomp-hub(.exe), LICENSE and THIRD_PARTY_NOTICES.txt: hand it to
tools/package.ps1 -RecompHub or to tools/package_linux.sh as RECOMP_HUB_DIR. To move to a newer Recomp
Hub, change VERSION and the two SHA-256 values (the release's SHA256SUMS)."""
import hashlib
import io
import os
import shutil
import sys
import tarfile
import urllib.request
import zipfile

VERSION = "0.3.0"
BASE = f"https://github.com/8bitninja64/recomp-hub/releases/download/v{VERSION}/"
ASSETS = {
    "windows": (f"recomp-hub-{VERSION}-windows-x64.zip",
                "be91b17fbde0f70ddf50256dcdb8ae13d34192996d311e30797884f90ea59e96", "recomp-hub.exe"),
    "linux": (f"recomp-hub-{VERSION}-linux-x64.tar.gz",
              "c445ccc9246e755b03dc754a68f2771ea668ee2714ccbf58ffbe173ac372c1ca", "recomp-hub"),
}
WANTED = ("LICENSE", "THIRD_PARTY_NOTICES.txt")


def main():
    if len(sys.argv) < 2 or sys.argv[1] not in ASSETS:
        sys.exit(__doc__)
    platform = sys.argv[1]
    name, digest, program = ASSETS[platform]
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(root, "build", "recomp-hub", f"{VERSION}-{platform}")
    stamp = os.path.join(out, ".source")
    if os.path.isfile(stamp) and open(stamp).read().strip() == digest and os.path.isfile(os.path.join(out, program)):
        print(out)
        return
    with urllib.request.urlopen(BASE + name, timeout=120) as response:
        data = response.read()
    got = hashlib.sha256(data).hexdigest()
    if got != digest:
        sys.exit(f"{name}: SHA-256 {got}, expected {digest}")
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(out)
    wanted = (program,) + WANTED
    found = set()
    # Only the three files are taken, by their base names, so no path in the archive is ever used.
    if name.endswith(".zip"):
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            for info in archive.infolist():
                base = info.filename.rstrip("/").split("/")[-1]
                if base in wanted and not info.is_dir():
                    with open(os.path.join(out, base), "wb") as f:
                        f.write(archive.read(info))
                    found.add(base)
    else:
        with tarfile.open(fileobj=io.BytesIO(data), mode="r:gz") as archive:
            for member in archive.getmembers():
                base = member.name.rstrip("/").split("/")[-1]
                if base in wanted and member.isfile():
                    with open(os.path.join(out, base), "wb") as f:
                        f.write(archive.extractfile(member).read())
                    found.add(base)
    missing = set(wanted) - found
    if missing:
        sys.exit(f"{name}: missing {', '.join(sorted(missing))}")
    os.chmod(os.path.join(out, program), 0o755)
    with open(stamp, "w", newline="\n") as f:
        f.write(digest + "\n")
    print(out)


if __name__ == "__main__":
    main()
