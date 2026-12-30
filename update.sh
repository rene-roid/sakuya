#!/usr/bin/env bash
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"

echo "Pulling latest changes..."
git pull

echo ""
if [ "$(cat bin/.from 2>/dev/null)" = source ]; then cpp/tools/get.sh --build; else cpp/tools/get.sh; fi

echo ""
echo "Update complete. Run ./run.sh to start Sakuya."
