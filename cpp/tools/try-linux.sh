#!/usr/bin/env bash
# Installs each Linux package in the distributions it is for, and starts the app there on a display of its own.
# Fails unless its window opens. Saves what it looks like in window-<distribution>.png. Needs Docker.
#
#   cpp/tools/try-linux.sh <folder with the packages> [distribution...]
set -euo pipefail
dist=$(cd "$1" && pwd); shift
here=$(cd "$(dirname "$0")" && pwd)
[ $# -gt 0 ] || set -- debian ubuntu fedora opensuse arch archive
[ "$(uname -m)" = x86_64 ] || set -- $(printf '%s\n' "$@" | grep -v arch$)  # there is no Arch for ARM
out=$PWD
failed=
for distro in "$@"; do
  case $distro in
    debian) image=debian:trixie ;;
    ubuntu | archive) image=ubuntu:24.04 ;;
    fedora) image=fedora:latest ;;
    opensuse) image=opensuse/tumbleweed ;;
    arch) image=archlinux ;;
  esac
  echo "== $distro"
  docker run --rm --shm-size 512m -v "$dist:/dist:ro" -v "$here:/tools:ro" -v "$out:/out" "$image" bash /tools/try-linux-inside.sh "$distro" ||
    { echo "FAIL $distro"; failed=1; }
done
[ -z "$failed" ]
