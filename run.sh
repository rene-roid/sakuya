#!/usr/bin/env bash
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"

# Port, bind address, login and resource limits all come from sakuya.config.json (created with the
# defaults on first run). The address to open is printed below.
[ -x bin/sakuya ] || cpp/tools/get.sh
exec bin/sakuya
