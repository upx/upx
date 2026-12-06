#! /usr/bin/env bash
## vim:set ts=4 sw=4 et:
set -e; set -o pipefail

# Throughput of the zstd stub decoder, in-process (no exec, no page faults).
#
# Compares
#   1. the prebuilt amd64 stub blobs src/stub/src/arch/amd64/zstd_d_c{s,f}.S
#      (exact stub code: the amd64-linux.elf stub links cs for files up to
#      512 KiB or with --small, cf otherwise)
#   2. src/stub/src/c/zstd_d_c.c built with the host cc, -Os small / -O2 fast
#   3. the system libzstd as a reference
#
# usage: misc/benchmark/zstd/decoder.sh [binary...]
# needs: cc, zstd (command line), libzstd-dev

top_srcdir=$(cd "$(dirname "$0")/../../.." && pwd)
here=$top_srcdir/misc/benchmark/zstd
blobs=$top_srcdir/src/stub/src/arch/amd64
csrc=$top_srcdir/src/stub/src/c/zstd_d_c.c

binaries=("$@")
[[ ${#binaries[@]} -gt 0 ]] || binaries=(cmake python3)

W=$(mktemp -d "${TMPDIR:-/tmp}/upx-zstd-decoder.XXXXXX")
trap 'rm -rf "$W"' EXIT

# 1. prebuilt stub blobs: wrap the .byte lines in a global function
for v in cs cf; do
    { echo "  .text"; echo "  .globl blob_$v"; echo "  .balign 64"; echo "blob_$v:"; cat "$blobs/zstd_d_$v.S"; } > "$W/blob_$v.S"
done
cat > "$W/glue_blob.c" <<'EOF'
int blob_cs(const unsigned char *, unsigned, unsigned char *, unsigned *);
int blob_cf(const unsigned char *, unsigned, unsigned char *, unsigned *);
int dec_a(const unsigned char *s, unsigned sl, unsigned char *d, unsigned *dl) { return blob_cs(s, sl, d, dl); }
int dec_b(const unsigned char *s, unsigned sl, unsigned char *d, unsigned *dl) { return blob_cf(s, sl, d, dl); }
EOF
cc -O2 -o "$W/bench_blob" \
    -DNAME_A='"stub blob zstd_d_cs (-Os, small)"' -DNAME_B='"stub blob zstd_d_cf (-O2, fast)"' \
    "$here/bench_decoder.c" "$W/glue_blob.c" "$W/blob_cs.S" "$W/blob_cf.S" -lzstd

# 2. same C source, host compiler, same -D flags as the stub build
zflags="-fno-strict-aliasing -fwrapv -DUPX_ZSTD_CHECKSUM=0 -DUPX_ZSTD_CONTENT_SIZE=0"
cc -c -Os $zflags -DUPX_ZSTD_FAST=0 -Dupx_zstd_decompress=dec_a -Dupx_zstd_decompress_wrk=dec_a_wrk -o "$W/src_s.o" "$csrc"
cc -c -O2 $zflags -DUPX_ZSTD_FAST=1 -Dupx_zstd_decompress=dec_b -Dupx_zstd_decompress_wrk=dec_b_wrk -o "$W/src_f.o" "$csrc"
cc -O2 -o "$W/bench_src" \
    -DNAME_A="\"host cc -Os FAST=0 ($(size "$W/src_s.o" | awk 'NR==2{print $1}') B)\"" \
    -DNAME_B="\"host cc -O2 FAST=1 ($(size "$W/src_f.o" | awk 'NR==2{print $1}') B)\"" \
    "$here/bench_decoder.c" "$W/src_s.o" "$W/src_f.o" -lzstd

echo "host cc: $(cc --version | head -1)"
for b in "${binaries[@]}"; do
    p=$(command -v "$b") || { echo "skip $b: not found" >&2; continue; }
    p=$(readlink -f "$p")
    n=$(stat -c%s "$p")
    zstd -q -f -15 --no-check -o "$W/$b.zst" "$p"
    echo
    echo "== $b: $n -> $(stat -c%s "$W/$b.zst") bytes (zstd -15 --no-check)"
    # run each decoder in its own process: a crashing blob must not hide the rest
    for i in 0 1 2; do
        "$W/bench_blob" "$W/$b.zst" "$n" "$i" || echo "stub blob #$i: crashed (exit $?)"
    done
    for i in 0 1; do
        "$W/bench_src" "$W/$b.zst" "$n" "$i" || echo "host build #$i: crashed (exit $?)"
    done
done
