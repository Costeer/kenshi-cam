#!/usr/bin/env bash
# Build build/dinput8.dll (needs zig; on NixOS this pulls it in with nix-shell).
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
cmd='zig cc -target x86_64-windows-gnu -O2 -Wall -Wno-unused-function -Wno-unused-const-variable -shared -o build/dinput8.dll src/kenshicam.c src/overlay.c src/menu.c -luser32 -lshell32 -ldxguid'
if command -v zig >/dev/null; then eval "$cmd"; else nix-shell -p zig --run "$cmd"; fi
rm -f build/*.pdb build/*.lib
echo "built build/dinput8.dll"
