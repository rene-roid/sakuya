#!/usr/bin/env bash
set -e
cd "$(dirname "${BASH_SOURCE[0]}")"

if ! command -v bun &>/dev/null; then
    echo "Bun is not installed. Run ./setup.sh first."
    exit 1
fi

echo "Pulling latest changes..."
git pull

echo ""
echo "Updating Bun..."
# One that came from a package manager refuses; run.sh says so if it is too old for Sakuya.
bun upgrade || echo "Could not update Bun. Update it the way you installed it."

echo ""
echo "Updating dependencies..."
bun install

echo ""
echo "Update complete. Run ./run.sh to start the dev server."
