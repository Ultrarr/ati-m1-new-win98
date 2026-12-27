#!/usr/bin/env bash
# 86box.sh DIR: the pinned 86Box (SDL, no window needed) and the ROMs of
# the test machines into DIR. Takes about 2 minutes on four cores.
set -euo pipefail
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$here/versions.env"
mkdir -p "$1"
out=$(cd -- "$1" && pwd)
src=$(mktemp -d)
trap 'rm -rf "$src"' EXIT

git -C "$src" init -q
git -C "$src" fetch -q --depth 1 https://github.com/86Box/86Box "$BOX_COMMIT"
git -C "$src" checkout -q FETCH_HEAD
git -C "$src" apply "$here/86box-e9.patch"
cmake -S "$src" -B "$src/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DQT=OFF -DSDL2=ON -DAUTOMATION=ON -DFLUIDSYNTH=OFF -DMUNT=OFF -DSOUNDCANVAS=OFF \
    -DVDE=OFF -DOPENAL=OFF -DRTMIDI=OFF -DDISCORD=OFF -DDISASM=OFF
ninja -C "$src/build"
install -s "$src/build/src/86Box" "$out/86Box"

for f in machines/56a5/54p5b6b.bin video/mach64/ragepro_pci_113-41901-104.bin \
    video/mach64/ragexl_pci_113-72301-101.bin; do
    mkdir -p "$out/roms/$(dirname "$f")"
    curl -fsSL --retry 3 -o "$out/roms/$f" "https://raw.githubusercontent.com/86Box/roms/$ROMS_COMMIT/$f"
done
