#! /usr/bin/env bash
## vim:set ts=4 sw=4 et:
set -e; set -o pipefail
argv0=$0; argv0abs=$(readlink -fn "$argv0"); argv0dir=$(dirname "$argv0abs")

#
# Set up an arm64 test environment on an x86-64 Debian/Ubuntu host,
# without root access:
#   $WORKDIR/root   Ubuntu arm64 root (libc6, libc6-dev, libgcc-NN-dev,
#                   bash, coreutils) for "qemu-aarch64 -L $WORKDIR/root"
#   $WORKDIR/xbin   host cross binutils (binutils-aarch64-linux-gnu)
#
# usage: qemu_arm64_setup_root.sh WORKDIR
# optional settings:
#   $UBUNTU_DIST    Ubuntu release codename (default: the host's, else "resolute")
#   $UBUNTU_MIRROR  default: http://ports.ubuntu.com/ubuntu-ports
#
# requires: curl, sha256sum, dpkg-deb, apt-get, python3
# Downloads about 35 packages (30 MB); every .deb is checked against the
# SHA256 in the index. Then run qemu_arm64_zstd_test.sh.
#

[[ $# == 1 ]] || { echo "usage: $argv0 WORKDIR" >&2; exit 1; }
mkdir -p "$1"; w=$(readlink -fn "$1")
dist=${UBUNTU_DIST:-}
if [[ -z $dist ]]; then
    dist=$(sed -n 's/^UBUNTU_CODENAME=//p' /etc/os-release 2>/dev/null || true)
    dist=${dist:-resolute}
fi
mirror=${UBUNTU_MIRROR:-http://ports.ubuntu.com/ubuntu-ports}
echo "Ubuntu $dist arm64 from $mirror into $w"

# package indexes
rm -rf "$w/index"; mkdir -p "$w/index"
for d in "$dist" "$dist-updates" "$dist-security"; do
    for c in main universe; do
        curl -sSfL -o "$w/index/Packages-$d-$c.xz" "$mirror/dists/$d/$c/binary-arm64/Packages.xz"
    done
done

# resolve, download and verify
python3 -I "$argv0dir/qemu_arm64_resolve_debs.py" "$w/index" \
    libc6 libc6-dev libgcc-s1 libgcc-dev bash coreutils > "$w/debs.txt"
mkdir -p "$w/debs"
while read -r fname sha; do
    f="$w/debs/${fname##*/}"
    [[ -f $f ]] || curl -sSfL -o "$f" "$mirror/$fname"
    if ! echo "$sha  $f" | sha256sum -c --quiet; then
        rm -f "$f"; echo "ERROR: checksum mismatch: $fname" >&2; exit 1
    fi
done < "$w/debs.txt"

# unpack; merged-/usr symlinks normally come from base-files
rm -rf "$w/root"; mkdir -p "$w/root"
while read -r fname sha; do
    dpkg-deb -x "$w/debs/${fname##*/}" "$w/root"
done < "$w/debs.txt"
for d in bin sbin lib; do
    [[ -e "$w/root/$d" ]] || ln -s "usr/$d" "$w/root/$d"
done

# host cross binutils (an amd64 package; needs no root)
rm -rf "$w/xbin" "$w/xdeb"; mkdir -p "$w/xbin" "$w/xdeb"
(cd "$w/xdeb" && apt-get download -q binutils-aarch64-linux-gnu)
dpkg-deb -x "$w"/xdeb/binutils-aarch64-linux-gnu_*.deb "$w/xbin"

LD_LIBRARY_PATH="$w/xbin/usr/lib/x86_64-linux-gnu" "$w/xbin/usr/bin/aarch64-linux-gnu-ld" --version | head -1
qemu-aarch64 -L "$w/root" "$w/root/usr/bin/bash" --version | head -1
echo "All done: $(wc -l < "$w/debs.txt") packages in $w/root"
