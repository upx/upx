#! /usr/bin/env bash
## vim:set ts=4 sw=4 et:
set -e; set -o pipefail

# Startup time of UPX-packed amd64-linux executables: none vs nrv2e vs lzma vs zstd.
#
# Startup of a packed program = stub decompression + normal exec, so the
# difference to "none" is the decompression cost as seen by users.
#
# usage: misc/benchmark/zstd/startup.sh [binary...]
#   env UPX=path/to/upx (default: build/release/upx)
# needs: hyperfine, python3

top_srcdir=$(cd "$(dirname "$0")/../../.." && pwd)
UPX=${UPX:-$top_srcdir/build/release/upx}
[[ -x $UPX ]] || { echo "ERROR: $UPX not found; run 'make' first" >&2; exit 1; }
command -v hyperfine >/dev/null || { echo "ERROR: hyperfine not found" >&2; exit 1; }

binaries=("$@")
[[ ${#binaries[@]} -gt 0 ]] || binaries=(cmake python3 git bash xz)
methods=(none nrv2e lzma zstd)

W=$(mktemp -d "${TMPDIR:-/tmp}/upx-zstd-startup.XXXXXX")
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/json"

for b in "${binaries[@]}"; do
    p=$(command -v "$b") || { echo "skip $b: not found" >&2; continue; }
    p=$(readlink -f "$p")
    for m in "${methods[@]}"; do
        mkdir -p "$W/$m"
        cp "$p" "$W/$m/$b"
        [[ $m == none ]] || "$UPX" -q -q "--$m" "$W/$m/$b" >/dev/null
    done
    args=()
    for m in "${methods[@]}"; do args+=(-n "$m" "$W/$m/$b --version"); done
    hyperfine -N --warmup 10 --min-runs 60 --export-json "$W/json/$b.json" "${args[@]}" >/dev/null
done

python3 -I - "$W" "${binaries[@]}" <<'EOF'
import json, os, sys
W, binaries = sys.argv[1], sys.argv[2:]
print(f"{'binary':8} {'size MB':>8} | {'method':6} {'packed MB':>9} {'start ms':>9} {'stddev':>6} {'decomp ms':>9} {'MB/s':>6}")
for b in binaries:
    fn = f"{W}/json/{b}.json"
    if not os.path.exists(fn):
        continue
    r = {x["command"]: x for x in json.load(open(fn))["results"]}
    base = r["none"]["median"]
    usz = os.path.getsize(f"{W}/none/{b}") / 1e6
    for m in ["none", "nrv2e", "lzma", "zstd"]:
        x = r[m]
        psz = os.path.getsize(f"{W}/{m}/{b}") / 1e6
        d = (x["median"] - base) * 1e3 if m != "none" else 0.0
        rate = f"{usz / (d / 1e3):6.0f}" if d > 0 else "     -"
        print(f"{b:8} {usz:8.2f} | {m:6} {psz:9.2f} {x['median']*1e3:9.2f} {x['stddev']*1e3:6.2f} {d:9.2f} {rate}")
    print()
EOF
