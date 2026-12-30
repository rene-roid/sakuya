#!/usr/bin/env bash
# Starts a packaged server and scans a picture and a video with it. Fails if a file it needs on this system was
# left out: tools/smoke.sh <folder>
set -euo pipefail
app=$(cd "$1" && pwd)
icon=$(cd "$(dirname "$0")/../.." && pwd)/apps/web/public/icon.png
work=$(mktemp -d)
base=http://127.0.0.1:38999
native() { if command -v cygpath >/dev/null; then cygpath -m "$1"; else echo "$1"; fi; }
exe=; [ -f "$app/sakuya-server.exe" ] && exe=.exe
server=$app/sakuya; [ -n "$exe" ] && server=$app/sakuya-server.exe

mkdir "$work/media"
cp "$icon" "$work/media/picture.png"
"$app/ffmpeg$exe" -v error -f lavfi -i testsrc=duration=2 -pix_fmt yuv420p "$(native "$work/media/video.mp4")"
echo "{\"server\":{\"dataDir\":\"$(native "$work/data")\",\"port\":38999,\"host\":\"127.0.0.1\"}}" > "$work/sakuya.config.json"

SAKUYA_CONFIG=$(native "$work/sakuya.config.json") "$server" & pid=$!
# On Windows it ends with the signal's code, which would become ours.
trap 'kill $pid 2>/dev/null || true; wait $pid 2>/dev/null || true; rm -rf "$work" || true' EXIT
get() { curl --fail --silent --show-error --max-time 10 "$base$1"; }
post() { curl --fail --silent --show-error --max-time 10 -H 'content-type: application/json' -d "$2" "$base$1"; }
until_ok() { # what, command
  for _ in $(seq 120); do eval "$2" 2>/dev/null && return; sleep 0.5; done
  echo "Timed out: $1" >&2; exit 1
}

until_ok "server start" 'get /api/health >/dev/null'
id=$(post /api/libraries '{"name":"Smoke","type":"mixed"}' | sed 's/^{"id":\([0-9]*\).*/\1/')
post "/api/libraries/$id/folders" "{\"path\":\"$(native "$work/media")\"}" >/dev/null
post "/api/libraries/$id/scan" '{}' >/dev/null
# The duration comes from ffprobe.
until_ok "scan" 'get "/api/media?limit=60" | grep -q "\"total\":2.*\"durationSeconds\":2\|\"durationSeconds\":2.*\"total\":2"'
# Into files: grep and head stop reading early, which curl reports as an error.
for media in 1 2; do get "/api/media/$media/thumbnail" > "$work/thumb" && [ "$(head -c 4 "$work/thumb")" = RIFF ] || { echo "No thumbnail of $media" >&2; exit 1; }; done
get / > "$work/page"
grep -qi '<!doctype html>' "$work/page"
echo "Smoke test passed"
