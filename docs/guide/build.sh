#!/bin/sh
# Rebuilds the guide's data from the engine, then the PDF (docs/Sound_Studio_Guide.pdf).
# Needs soundcore built (soundcore/build), the studio built (studio/build), matplotlib and google-chrome.
set -e
cd "$(dirname "$0")/../.."
T=$(mktemp -d)
g++ -O2 -std=c++17 -Isoundcore/src docs/guide/tools/catalogue.cpp soundcore/build/libsoundcore.a -lpthread -o $T/catalogue
g++ -O2 -std=c++17 -Isoundcore/src docs/guide/tools/taps.cpp soundcore/build/libsoundcore.a -lpthread -o $T/taps
$T/catalogue > docs/guide/catalogue.json
F=docs/guide/fig
$T/taps soundcore/patches/inline5.json 3000 1 0 $F/taps_on.csv firings fire body rasp exhaust
$T/taps soundcore/patches/inline5.json 3000 0 1 $F/taps_off.csv firings fire body rasp exhaust
sed 's|"attack": {"div": \[{"src": "load", "range": \[0.002, 0.05\]}, {"src": "fireHz", "clamp": \[10, 1000\]}\], "clamp": \[0.00002, 0.0012\]}}|"attack": {"div": [0.002, {"src": "fireHz", "clamp": [10, 1000]}], "clamp": [0.00002, 0.0012]}}|' \
    soundcore/patches/inline5.json > $T/inline5_fixed.json
$T/taps $T/inline5_fixed.json 3000 1 0 $F/taps_fixed.csv exhaust
python3 docs/guide/figures.py
python3 docs/guide/build.py
rm -rf $T
