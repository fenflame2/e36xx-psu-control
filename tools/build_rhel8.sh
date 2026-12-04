#!/bin/sh
# Builds dist/psu-control-rhel8.tar.gz: a prebuilt psu-control that runs on
# RHEL 8 (it needs glibc 2.17 or newer; RHEL 8 has 2.28), built on any newer
# x86_64 Linux with Zig's C cross compiler (https://ziglang.org/download/).
#
# Needs: zig on PATH, and the X11/Xft development headers and libraries of the
# build machine (Debian/Ubuntu: libx11-dev libxft-dev; Fedora/RHEL: libX11-devel
# libXft-devel). Only the library sonames are recorded in the binary; RHEL 8
# supplies the libraries themselves at run time.
set -e
cd "$(dirname "$0")/.."
command -v zig >/dev/null || { echo "zig is not on PATH" >&2; exit 1; }
libdir=/usr/lib/x86_64-linux-gnu
[ -e $libdir/libX11.so ] || libdir=/usr/lib64
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/inc" "$work/lib"
ln -s /usr/include/X11 /usr/include/fontconfig "$work/inc/"
for f in /usr/include/freetype2/*; do ln -s "$f" "$work/inc/"; done
for l in X11 Xft Xrender; do ln -s $libdir/lib$l.so "$work/lib/"; done

out=dist/psu-control-rhel8
rm -rf dist
mkdir -p $out
zig cc -target x86_64-linux-gnu.2.17 -O2 -s -std=gnu99 -I"$work/inc" \
    -o $out/psu-control src/*.c -L"$work/lib" -lXft -lXrender -lX11 -lpthread -lm
for m in e3631a e3632a e3640a e3644a; do ln -s psu-control $out/$m; done
cp packaging/README-rhel8.txt $out/README.txt
(cd dist && tar czf psu-control-rhel8.tar.gz psu-control-rhel8)
need=$(objdump -T $out/psu-control | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)
echo "dist/psu-control-rhel8.tar.gz ready (highest symbol version: $need)"
