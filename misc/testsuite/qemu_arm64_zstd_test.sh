#! /usr/bin/env bash
## vim:set ts=4 sw=4 et:
set -e; set -o pipefail
argv0=$0; argv0abs=$(readlink -fn "$argv0"); argv0dir=$(dirname "$argv0abs")

#
# Test packing of arm64-linux.elf files (--zstd, --misa77 and, for
# comparison, --nrv2e and --lzma) under qemu-aarch64 on an x86-64 host:
#   - static programs of 100 KB (small zstd/misa77 decoder) and 3 MB (fast)
#   - dynamic PIE programs from the arm64 root: bash, ls
#   - shared libraries of 100 KB and 3 MB loaded by a test program
# Each packed file must run with the same output and exit code as the
# original, pass "upx -t", and unpack byte-identical with "upx -d".
#
# usage: qemu_arm64_zstd_test.sh UPX_EXE WORKDIR
#   WORKDIR as set up by qemu_arm64_setup_root.sh
# requires: clang (with the AArch64 target), qemu-aarch64, python3
#

[[ $# == 2 ]] || { echo "usage: $argv0 UPX_EXE WORKDIR" >&2; exit 1; }
upx=$(readlink -fn "$1"); w=$(readlink -fn "$2")
root=$w/root
[[ -x "$root/usr/bin/bash" && -d "$w/xbin" ]] || { echo "run qemu_arm64_setup_root.sh $2 first" >&2; exit 1; }
t=$w/test; rm -rf "$t"; mkdir -p "$t/build"

methods=("--zstd" "--zstd --small" "--zstd -1" "--zstd -9" "--zstd --best"
         "--misa77" "--misa77 --small" "--misa77 -9" "--nrv2e" "--lzma")
pass=0; fail=0
ok()  { printf "ok    %-26s %-15s %9d -> %9d\n" "$1" "$2" "$3" "$4"; pass=$((pass+1)); }
bad() { echo "FAIL  $*"; fail=$((fail+1)); }
tag() { echo "$1" | tr -d ' -'; }
q()   { qemu-aarch64 -L "$root" "$@"; }

# build: clang with the arm64 root as sysroot and the unpacked cross binutils
export LD_LIBRARY_PATH="$w/xbin/usr/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
xld=$w/xbin/usr/bin/aarch64-linux-gnu-ld
cc() { clang -Wno-unused-command-line-argument --target=aarch64-linux-gnu --sysroot="$root" --ld-path="$xld" -B"$w/xbin/usr/bin" "$@"; }
gen() { python3 -I "$argv0dir/qemu_arm64_gen_c.py" "$@"; }
b=$t/build
freestanding=(-O2 -ffreestanding -fno-builtin -nostdlib -fno-stack-protector -fno-asynchronous-unwind-tables -fno-pic)
gen prog "$b/small.c" 100000 1
gen prog "$b/large.c" 3000000 2
for p in small large; do
    cc "${freestanding[@]}" -c "$b/$p.c" -o "$b/$p.o"
    "$xld" -static -o "$b/static_$p" "$b/$p.o"
done
gen lib "$b/libsmall.c" 100000 11 small
gen lib "$b/libbig.c" 3000000 12 big
cat > "$b/uselib.c" <<'EOF'
#include <stdio.h>
int small_check(void);
int big_check(void);
int main(void) {
    int s = small_check(), b = big_check();
    printf("small=%d big=%d\n", s, b);
    return s && b ? 0 : 1;
}
EOF
cc -O2 -fPIC -shared -o "$b/libsmall.so" "$b/libsmall.c"
cc -O2 -fPIC -shared -o "$b/libbig.so" "$b/libbig.c"
cc -O2 -o "$b/uselib" "$b/uselib.c" -L"$b" -lsmall -lbig -Wl,-rpath,'$ORIGIN'
chmod +x "$b"/*.so

# pack_check FILE OPTS OUT: pack, "upx -t", unpack and compare
pack_check() {
    if ! "$upx" -q -q $2 -o "$3" "$1" > /dev/null 2> "$3.err"; then bad "pack $1 $2: $(grep upx: "$3.err")"; return 1; fi
    if ! "$upx" -q -q -t "$3" > /dev/null 2>&1; then bad "upx -t $3"; return 1; fi
    "$upx" -q -q -d -o "$3.unp" "$3" > /dev/null 2>&1 || true
    if ! cmp -s "$1" "$3.unp"; then bad "unpack differs $3"; return 1; fi
}

# run_check NAME FILE ARGS...: programs, compare with the original;
# the packed file keeps its file name (multi-call binaries look at argv[0])
run_check() {
    local name=$1 f=$2; shift 2
    local exp rc1 got rc2 opts o
    rc1=0; exp=$(q "$f" "$@" 2>&1) || rc1=$?
    for opts in "${methods[@]}"; do
        o=$t/$name.$(tag "$opts")/${f##*/}; mkdir -p "${o%/*}"
        pack_check "$f" "$opts" "$o" || continue
        rc2=0; got=$(q "$o" "$@" 2>&1) || rc2=$?
        if [[ "$exp" != "$got" || $rc1 != "$rc2" ]]; then bad "run $name $opts (exit $rc1 vs $rc2)"; continue; fi
        ok "$name" "$opts" "$(stat -c%s "$f")" "$(stat -c%s "$o")"
    done
}

run_check static_small "$b/static_small" x
run_check static_large "$b/static_large" x
run_check bash "$root/usr/bin/bash" -c 'echo $((6*7)); for i in a b c; do printf %s $i; done; echo; exit 3'
for ls in "$root/usr/bin/gnuls" "$root/usr/lib/cargo/bin/coreutils/ls" "$root/usr/bin/ls"; do
    [[ -f $ls && ! -L $ls ]] || continue
    run_check "${ls##*/}" "$ls" -la --time-style=+%s "$root/usr/include/linux/netfilter"
done

# shared libraries: pack both, run the unpacked test program
for opts in "${methods[@]}"; do
    d=$t/uselib.$(tag "$opts"); mkdir -p "$d"; cp "$b/uselib" "$d/"
    pack_check "$b/libsmall.so" "$opts" "$d/libsmall.so" || continue
    pack_check "$b/libbig.so" "$opts" "$d/libbig.so" || continue
    rc=0; got=$(q "$d/uselib" 2>&1) || rc=$?
    if [[ "$got" != "small=1 big=1" || $rc != 0 ]]; then bad "run uselib $opts: exit $rc, '$got'"; continue; fi
    ok "libsmall.so+libbig.so" "$opts" "$(stat -c%s "$b/libbig.so")" "$(stat -c%s "$d/libbig.so")"
done

echo "pass=$pass fail=$fail"
[[ $fail == 0 ]]
