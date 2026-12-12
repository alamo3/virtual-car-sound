#!/bin/sh
# Refresh the legacy fallback clips from Open Blue. The native player prefers
# cabin_*.wav from tools/cabin_drive.py when present.
#   ./sync_effects.sh [path/to/open-blue-android]
set -e
src="${1:-../../open-blue-android}/app/src/main/assets/effects"
dst="$(dirname "$0")/effects"
mkdir -p "$dst"
# Cabin chime and reverse are generated locally by tools/cabin_cues.py.
for n in launch_build launch_bang boom shift_cin_up shift_cin_down; do
    cp "$src/$n.wav" "$dst/"
done
echo "copied the effects from $src"
