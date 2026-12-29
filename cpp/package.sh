#!/usr/bin/env bash
# Builds what a release ships for one platform:
#
#   cpp/package.sh linux-x64|linux-arm64|win32-x64|darwin-arm64
#
#   cpp/dist/Sakuya-server-<version>-<platform>.tar.gz (.zip for Windows)   the server alone
#   desktop/stage/<platform>/                                               the desktop app, for electron-builder
#
# Needs the web UI built first (`bun run build`). Run it on the platform it is for, except Windows, which is
# compiled on Linux with MinGW. What it runs on is decided by the machine it is built on: a Linux build needs
# at least the glibc it was made with, which is why the release builds in a manylinux container.
set -euo pipefail
cd "$(dirname "$0")"
platform=$1
version=$(sed -n 's/^  "version": "\(.*\)",/\1/p' ../package.json)
build=${BUILD_DIR:-$PWD/build-release-$platform}
[ -f ../apps/web/dist/index.html ] || { echo "Build the web UI first: bun run build" >&2; exit 1; }

options=(-DCMAKE_BUILD_TYPE=Release)
[ "$platform" = win32-x64 ] && options+=("-DCMAKE_TOOLCHAIN_FILE=$PWD/cmake/mingw.cmake")
targets=(sakuya)
[ "$platform" = darwin-arm64 ] || targets+=(sakuya_desktop)
cmake -S . -B "$build" -G Ninja "${options[@]}"
ninja -C "$build" "${targets[@]}"

name=Sakuya-server-$version-$platform
rm -rf "dist/$name"
mkdir -p "dist/$name"
cmake --install "$build" --strip --component Unspecified --prefix "$PWD/dist/$name"
tools/programs.sh "$platform" "dist/$name"
cp ../LICENSE ../sakuya.config.example.json "dist/$name/"

if [ "$platform" != darwin-arm64 ]; then
  stage=../desktop/stage/$platform
  rm -rf "$stage"
  mkdir -p "$stage"
  cp -r "dist/$name/." "$stage/"
  cmake --install "$build" --strip --component desktop --prefix "$(cd "$stage" && pwd)"
fi

if [ "$platform" = win32-x64 ]; then
  rm -f "dist/$name.zip"
  (cd dist && cmake -E tar cf "$name.zip" --format=zip "$name")
else
  tar -C dist -czf "dist/$name.tar.gz" "$name"
fi
echo "cpp/dist/$name"
