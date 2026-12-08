#!/bin/sh
# Bundle the project source next to the PKGBUILD so `makepkg` can build it locally.
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
pkg=$(sed -n 's/^pkgname=//p' "$here/PKGBUILD")
ver=$(sed -n 's/^pkgver=//p' "$here/PKGBUILD")
name=$pkg-$ver
tmp=$(mktemp)
tar -czf "$tmp" -C "$root" --exclude-vcs \
    --exclude='__pycache__' --exclude='*.pyc' --exclude='./dist' --exclude='*.egg-info' \
    --exclude='./build' --exclude='./build-*' --exclude='./compile_commands.json' \
    --exclude='./.venv' --exclude='./venv' --exclude='./node_modules' \
    --exclude='./packaging/arch/*.tar.gz' --exclude='./packaging/arch/*.pkg.tar.*' \
    --exclude='./packaging/arch/src' --exclude='./packaging/arch/pkg' \
    --transform "s,^\./,$name/," .
mv "$tmp" "$here/$name.tar.gz"
echo "wrote $here/$name.tar.gz"
