#!/usr/bin/env python3
# vim:set ts=4 sw=4 et:
#
# Resolve Debian/Ubuntu package dependencies from Packages.xz indexes.
#   usage: qemu_arm64_resolve_debs.py INDEX_DIR PACKAGE...
# INDEX_DIR holds files named Packages-*.xz; the newest version of a package
# wins. The pseudo-package "libgcc-dev" means the newest libgcc-NN-dev.
# Prints one "Filename SHA256" line per package of the dependency closure.
# Used by qemu_arm64_setup_root.sh.
#

import lzma
import os
import re
import sys

SKIP = {"base-files", "debconf", "debconf-2.0", "debianutils", "dpkg", "install-info", "perl-base"}


def vkey(v):
    # crude, but good enough to prefer -updates/-security over the release
    return [(0, int(x)) if x.isdigit() else (1, x) for x in re.split(r"(\d+)", v)]


def load(index_dir):
    pkgs, provides = {}, {}
    for fn in sorted(os.listdir(index_dir)):
        if not (fn.startswith("Packages-") and fn.endswith(".xz")):
            continue
        with lzma.open(os.path.join(index_dir, fn), "rt", encoding="utf-8") as f:
            for stanza in f.read().split("\n\n"):
                d = {}
                for line in stanza.splitlines():
                    if line[:1] in (" ", "\t") or ":" not in line:
                        continue
                    k, v = line.split(":", 1)
                    d[k] = v.strip()
                if "Package" not in d:
                    continue
                old = pkgs.get(d["Package"])
                if old is None or vkey(d["Version"]) > vkey(old["Version"]):
                    pkgs[d["Package"]] = d
                for p in d.get("Provides", "").split(","):
                    p = p.strip().split(" ")[0]
                    if p:
                        provides.setdefault(p, d["Package"])
    return pkgs, provides


def main():
    if len(sys.argv) < 3:
        sys.exit("usage: qemu_arm64_resolve_debs.py INDEX_DIR PACKAGE...")
    pkgs, provides = load(sys.argv[1])
    roots = []
    for name in sys.argv[2:]:
        if name == "libgcc-dev":
            cands = [p for p in pkgs if re.fullmatch(r"libgcc-\d+-dev", p)]
            if not cands:
                sys.exit("no libgcc-NN-dev package found")
            name = max(cands, key=lambda p: int(p.split("-")[1]))
        roots.append(name)
    seen, todo, missing = set(), list(roots), []
    while todo:
        name = todo.pop().split(":")[0]
        if name in SKIP or name in seen:
            continue
        if name not in pkgs:
            if name in provides:
                todo.append(provides[name])
            else:
                missing.append(name)
            continue
        seen.add(name)
        for field in ("Pre-Depends", "Depends"):
            for alt in pkgs[name].get(field, "").split(","):
                choice = [a.strip().split(" ")[0] for a in alt.split("|") if a.strip()]
                if choice:
                    todo.append(next((c for c in choice if c.split(":")[0] in pkgs), choice[0]))
    for name in missing:
        print("warning: package not found: " + name, file=sys.stderr)
    for name in sorted(seen):
        print(pkgs[name]["Filename"], pkgs[name]["SHA256"])


if __name__ == "__main__":
    main()
