#!/usr/bin/env bash
# Build the release zip: dist/kenshi-cam-<version>.zip (dinput8.dll, README.txt, LICENSE.txt).
set -euo pipefail
cd "$(dirname "$0")"
V=$(grep -oP 'KC_VERSION "\K[^"]+' src/kenshicam.h)
./build.sh
rm -rf dist && mkdir -p dist/stage
cp build/dinput8.dll dist/stage/
sed "s/@VERSION@/$V/" packaging/README.txt | sed 's/$/\r/' > dist/stage/README.txt
sed 's/$/\r/' LICENSE > dist/stage/LICENSE.txt
(cd dist/stage && python3 -m zipfile -c "../kenshi-cam-$V.zip" dinput8.dll README.txt LICENSE.txt)
rm -rf dist/stage
echo "dist/kenshi-cam-$V.zip"
