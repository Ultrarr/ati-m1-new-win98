#!/usr/bin/env bash
# 86box-deps.sh run|build: Ubuntu 24.04 packages to run or to build the emulator
set -euo pipefail
run=(mtools libopenal1 libsdl2-2.0-0 libfreetype6 libpng16-16t64 libslirp0 libsndfile1 libserialport0
     libarchive13t64 libzstd1 liblzma5 libflac12t64 libvorbisfile3 libopusfile0 libevdev2 python3-pil)
build=(cmake libopenal-dev ninja-build pkg-config g++ libsdl2-dev libfreetype-dev libpng-dev libslirp-dev
       libsndfile1-dev libserialport-dev libarchive-dev libzstd-dev liblzma-dev libflac-dev
       libvorbis-dev libopusfile-dev libevdev-dev zlib1g-dev)
sudo apt-get update -q
case $1 in
run)   sudo apt-get install -yq --no-install-recommends "${run[@]}" ;;
build) sudo apt-get install -yq --no-install-recommends "${build[@]}" ;;
esac
