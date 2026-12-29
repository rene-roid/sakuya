#!/usr/bin/env bash
# Packs the desktop app that package.sh left in desktop/stage: an archive to install by hand, a .deb, an .rpm
# and an Arch package, all in desktop/dist. The AppImage is electron-builder's, see desktop/README.md.
#
#   cpp/tools/linux-packages.sh linux-x64|linux-arm64
set -euo pipefail
cd "$(dirname "$0")/../.."
platform=$1
export VERSION; VERSION=$(sed -n 's/^  "version": "\(.*\)",/\1/p' package.json)
export STAGE=desktop/stage/$platform
case $platform in
  linux-x64) export ARCH=amd64 ;;
  linux-arm64) export ARCH=arm64 ;;
  *) echo "No packages for $platform" >&2; exit 1 ;;
esac
mkdir -p desktop/dist
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

name=Sakuya-$VERSION-$platform
cp -r "$STAGE" "$work/$name"
cp cpp/packaging/install.sh cpp/packaging/sakuya.desktop "$work/$name/"
tar -C "$work" --owner=0 --group=0 -czf "desktop/dist/$name.tar.gz" "$name"

nfpm=${NFPM:-$work/nfpm}
if [ ! -x "$nfpm" ]; then
  case $(uname -m) in
    x86_64) build=x86_64 sum=494554fc9105c0bcea5c5e8e6cb9b4ac155ff5b22f27501c9e9e8d8803ca1c15 ;;
    *) build=arm64 sum=c8fbda66464c76d0dff238ac6edbca5d818c14b333a10611f7dd9a492b7cefde ;;
  esac
  curl --fail --location --silent --show-error --retry 3 --output "$work/nfpm.tar.gz" \
    "https://github.com/goreleaser/nfpm/releases/download/v2.49.2/nfpm_2.49.2_Linux_$build.tar.gz"
  echo "$sum  $work/nfpm.tar.gz" | sha256sum --check --quiet
  tar -C "$work" -xzf "$work/nfpm.tar.gz" nfpm
fi
"$nfpm" package --config cpp/packaging/nfpm.yaml --packager deb --target "desktop/dist/$name.deb"
"$nfpm" package --config cpp/packaging/nfpm.yaml --packager rpm --target "desktop/dist/$name.rpm"
"$nfpm" package --config cpp/packaging/nfpm.yaml --packager archlinux --target "desktop/dist/$name.pkg.tar.zst"
ls -l desktop/dist
