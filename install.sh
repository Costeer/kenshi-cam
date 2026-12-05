#!/usr/bin/env bash
# Install or remove KenshiCam for the Steam (Proton) version of Workers & Resources.
#   ./install.sh            install build/dinput8.dll
#   ./install.sh --remove   remove it again
# Run it with the game closed.
set -euo pipefail
cd "$(dirname "$0")"
APPID=784150

find_library() {
    local vdf
    for vdf in "$HOME/.local/share/Steam/steamapps/libraryfolders.vdf" "$HOME/.steam/steam/steamapps/libraryfolders.vdf"; do
        [ -f "$vdf" ] || continue
        grep -oP '"path"\s+"\K[^"]+' "$vdf" | while read -r lib; do
            [ -f "$lib/steamapps/appmanifest_$APPID.acf" ] && { echo "$lib"; break; }
        done
    done | head -1
}

LIB=${KENSHICAM_STEAM_LIBRARY:-$(find_library)}
[ -n "$LIB" ] || { echo "Could not find the game's Steam library. Set KENSHICAM_STEAM_LIBRARY=/path/to/SteamLibrary." >&2; exit 1; }
GAME="$LIB/steamapps/common/SovietRepublic"
PFX="$LIB/steamapps/compatdata/$APPID/pfx"
[ -d "$GAME" ] || { echo "Game folder not found: $GAME" >&2; exit 1; }
if pgrep -x SOVIET64.exe >/dev/null; then echo "Close the game first." >&2; exit 1; fi

SECTION='[Software\\Wine\\AppDefaults\\SOVIET64.exe\\DllOverrides]'

if [ "${1:-}" = "--remove" ]; then
    rm -f "$GAME/dinput8.dll"
    echo "Removed $GAME/dinput8.dll (kenshicam.ini and kenshicam.log were left in place)."
    exit 0
fi

[ -f build/dinput8.dll ] || ./build.sh
cp build/dinput8.dll "$GAME/dinput8.dll"
echo "Copied dinput8.dll to $GAME"

# Wine only loads a game-folder dinput8.dll when told to prefer the native one.
# This applies to SOVIET64.exe only.
if [ -f "$PFX/user.reg" ]; then
    if grep -qF 'AppDefaults\\SOVIET64.exe\\DllOverrides]' "$PFX/user.reg"; then
        echo "Wine override already present."
    else
        cp "$PFX/user.reg" "$PFX/user.reg.bak-kenshicam"
        printf '\n%s %s\n"dinput8"="native,builtin"\n' "$SECTION" "$(date +%s)" >> "$PFX/user.reg"
        echo "Added the Wine dinput8 override for SOVIET64.exe (backup: user.reg.bak-kenshicam)."
    fi
else
    echo "No Proton prefix yet: start the game once, quit, and run this again." >&2
    echo "Alternatively add this to the game's Steam launch options:  WINEDLLOVERRIDES=\"dinput8=n,b\" %command%" >&2
fi
echo "Done. Settings: $GAME/kenshicam.ini (created on first start, reloaded while the game runs)."
