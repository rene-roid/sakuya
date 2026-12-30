#!/usr/bin/env bash
# Puts the programs Sakuya runs next to it: ffmpeg and ffprobe, and on Linux curl, which Windows and macOS
# have. The ffmpeg builds are the ones the ffmpeg-static package has always brought along.
#
#   tools/programs.sh linux-x64|linux-arm64|win32-x64|darwin-arm64 <folder>
set -euo pipefail
platform=$1 out=$2

ffmpeg_base=https://github.com/eugeneware/ffmpeg-static/releases/download/b6.1.1
curl_base=https://github.com/stunnel/static-curl/releases/download/8.24.0
case $platform in
  linux-x64)
    ffmpeg=bfe8a8fc511530457b528c48d77b5737527b504a3797a9bc4866aeca69c2dffa
    ffprobe=25d9b6ccb05e3d9de9e04e31e2506d8dd7f9f0418981965ac6df12e8d3afd067
    curl="x86_64-musl baedef270fcafd7aa5cbf45a53848ac50d8ad26478a205bc1eb5c0c79155b7a6" ;;
  linux-arm64)
    ffmpeg=754a678672298bc68156adff58aa7385a592c2b30b1d0ae8750c45c915c4bac0
    ffprobe=2ab6aba60ee84412dff9188720703376cb4e7aaf7e0b5e43aa8249f2acae5bf8
    curl="aarch64-musl 1ff775b469c890c308c60aa00ce4f1cd418540087ec505ddf3b918515b9c1fe0" ;;
  win32-x64)
    ffmpeg=8883a3dffbd0a16cf4ef95206ea05283f78908dbfb118f73c83f4951dcc06d77
    ffprobe=f309e6223ad89d2fe54bccd420a7709b66fd27540674e92309578ed491a43c8d ;;
  darwin-arm64)
    ffmpeg=8923876afa8db5585022d7860ec7e589af192f441c56793971276d450ed3bbfa
    ffprobe=d986a8ec7b030899fe66a8a288ed809a3543338705a3ce178cfb85869c5d80be ;;
  *) echo "No programs for $platform" >&2; exit 1 ;;
esac

mkdir -p "$out"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fetch() { # url sha256 file
  curl --fail --location --silent --show-error --retry 3 --output "$3" "$1"
  local sum
  sum=$( (sha256sum "$3" 2>/dev/null || shasum -a 256 "$3") | cut -d' ' -f1)
  [ "$sum" = "$2" ] || { echo "$1 has the checksum $sum, expected $2" >&2; exit 1; }
}

exe=; [ "$platform" = win32-x64 ] && exe=.exe
for name in ffmpeg ffprobe; do
  fetch "$ffmpeg_base/$name-$platform.gz" "${!name}" "$tmp/$name.gz"
  gunzip -c "$tmp/$name.gz" > "$out/$name$exe"
  chmod 755 "$out/$name$exe"
done
if [ -n "${curl:-}" ]; then
  read -r build sum <<< "$curl"
  fetch "$curl_base/curl-linux-$build-8.24.0.tar.xz" "$sum" "$tmp/curl.tar.xz"
  tar -xJf "$tmp/curl.tar.xz" -C "$tmp"
  install -m 755 "$(find "$tmp" -type f -name curl | head -1)" "$out/curl"
fi
