#!/usr/bin/env bash
# Puts Sakuya for this checkout's version in bin/: the published build, or one made from the source when there
# is none for this version or system, or with --build. Does nothing when bin/ is up to date.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/../.."

version=$(sed -n 's/^  "version": "\(.*\)",/\1/p' package.json)
case "$(uname -s)-$(uname -m)" in
  Linux-x86_64) platform=linux-x64 ;;
  Linux-aarch64) platform=linux-arm64 ;;
  Darwin-arm64) platform=darwin-arm64 ;;
  *) echo "Sakuya has no build for $(uname -s) on $(uname -m)."; exit 1 ;;
esac

build_it() {
  for tool in bun cmake ninja c++; do
    command -v "$tool" >/dev/null || { echo "Building Sakuya needs $tool. See cpp/README.md."; exit 1; }
  done
  bun install --frozen-lockfile
  bun run build
  cpp/package.sh "$platform"
  rm -rf bin
  cp -r "cpp/dist/Sakuya-server-$version-$platform" bin
  echo "source" > bin/.from
}

if [ "${1:-}" = --build ]; then build_it; exit; fi
[ "$(cat bin/.from 2>/dev/null)" = "$version" ] && exit
name=Sakuya-server-$version-$platform
echo "Downloading Sakuya $version..."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
if curl --fail --location --silent --show-error --output "$tmp/sakuya.tar.gz" \
    "https://github.com/rene-roid/sakuya/releases/download/v$version/$name.tar.gz"; then
  tar -xzf "$tmp/sakuya.tar.gz" -C "$tmp"
  rm -rf bin
  mv "$tmp/$name" bin
  echo "$version" > bin/.from
else
  echo "There is no published build of $version for $platform. Building it, which takes a while."
  build_it
fi
