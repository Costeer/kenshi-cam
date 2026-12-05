# Kenshi Cam

A free-roaming orbit camera for *Workers & Resources: Soviet Republic*, inspired by the camera in *Kenshi*. Pan with WASD, orbit with the middle mouse button around a point on the ground, look up from street level, and tune everything in an in-game settings menu (F10) drawn with the game's own window art.

It is a single `dinput8.dll` that sits next to the game. No game files are changed, and no launcher is needed: the game starts through Steam as usual.

## Download and install

Get the zip from [Releases](../../releases).

**Windows:** copy `dinput8.dll` into the game folder, next to `SOVIET64.exe` (`...\steamapps\common\SovietRepublic\`). Start the game through Steam.

**Linux / Steam Deck (Proton):** copy `dinput8.dll` into the game folder, then set the game's Steam launch options to:

```
WINEDLLOVERRIDES="dinput8=n,b" %command%
```

**Uninstall:** delete `dinput8.dll` (and `kenshicam.ini` / `kenshicam.log`) from the game folder, and remove the launch option on Proton.

Tested with the Steam version of the game, build 26953348 (November 2026), under Proton. Game updates can break hooks; the camera then switches itself off and `kenshicam.log` says why.

## Controls (defaults)

| Action | Keys |
| --- | --- |
| Pan, relative to where the camera faces | WASD or the arrow keys; hold Left Shift to go faster. Speed follows the zoom |
| Orbit around the focus point: sideways turns, up/down tilts | hold Middle Mouse and move the mouse |
| Drag the map | hold Right Mouse and move the mouse, like the game. While a building or build tool is selected, right-drag orbits instead. In road and rail tools, holding the right button still without moving goes to the game (hold to flatten terrain) |
| Look up | keep tilting past the lowest orbit angle: the camera stays above the ground and tilts its view up |
| Zoom | mouse wheel, Home / End. While a mouse button orbits, the wheel always zooms. While a building is selected, the wheel turns the building, not the camera |
| Settings menu | F10 (Esc also closes it) |
| Lock the follow camera behind the vehicle (it turns with the vehicle) | L while following a vehicle, with the ground-level camera on |
| Free-flight mode on/off | F8 (R / F up and down, Z / C roll) |
| Edge scrolling | off by default |
| Keyboard turning | off by default (Q/E raise and lower bridges in the game); bind `rotate_left` / `rotate_right` in the ini |

While you turn, a small ring with two arrows marks the point the camera turns around: Krasnyy red by default, or Classic, the sage green of Kenshi's own camera marker (F10 > Marker). It sits in the world, lit by the game's sun, and parts hidden behind buildings or terrain are drawn dimmer.

Jumping to a notification or a minimap location still works: the camera follows the game's jump.

Following a vehicle (the eye button in its window) uses the game's own follow camera. Kenshi Cam steps aside while it runs and takes over again from wherever it ends; pan or drag to stop following, as in the unmodded game.

## Settings

Press **F10** in game. Three tabs:

- **Camera:** pan speed, Shift multiplier, how much the speed follows the zoom, zoom speed and limits, angle limits, looking up, and the **ground-level camera** (off by default): zoom in to about a metre and fly as low as 0.5–20 m above the terrain (1.5 m by default); it also lets the vehicle-follow camera zoom in to 6 m instead of the game's 25 m (2–25 m), and as it zooms in the follow camera comes down level with the vehicle.
- **Mouse & build:** orbit sensitivity and inversion, what right-drag does, orbiting while building, wheel behaviour.
- **Marker:** when to show it, size, colour, how hidden parts look; turning the whole mod off.

Changes apply immediately and are saved to `kenshicam.ini` in the game folder. The file is created on the first start, is re-read while the game runs, and also holds the key bindings (two keys per action).

## Compatibility

- Kenshi Cam replaces the game's camera, so don't combine it with other camera mods.
- Only one mod can be the game's `dinput8.dll`.
- Mods loaded by other means (Workshop content, script loaders) are not affected by it, but combinations are untested.

## Building

Needs [Zig](https://ziglang.org/) (used as a cross C compiler); on NixOS `build.sh` pulls it in through `nix-shell`.

```sh
./build.sh      # build/dinput8.dll
./package.sh    # dist/kenshi-cam-<version>.zip
./install.sh    # Linux/Proton: copy into the Steam game folder and add the Wine override (game closed)
```

Pushing a `v*` tag makes GitHub Actions build the zip and attach it to a release.

## How it works

- The engine (`C3DDLL64.dll`) loads `dinput8.dll` for input, so the proxy DLL runs inside the game and forwards everything to the real DirectInput.
- `SOVIET64.exe` sets its main camera through the engine's `C3D_CAMERA::ViewSetPosition/ViewSetRotation/ViewSetLookAt` imports. Kenshi Cam redirects those imports and writes its own pose for the main camera. Rendering, mouse picking, culling and sound all use that camera, so they stay consistent.
- The game's camera controller eases the camera toward its own target every frame. That steady pull is ignored; only sudden changes are used (a jump-to, or a wheel zoom the game accepted).
- The main camera and the build-tool state are found by byte patterns, not fixed addresses. If a pattern isn't found, the affected feature switches off and `kenshicam.log` says so.
- Terrain height comes from the engine's `C3D_TERRAIN::CollisionTerrainHeightOverPoint`.
- The pivot marker is drawn right after the game finishes the 3D scene (`C3D_POSTEFFECT::RenderFinal`), so the game's windows and cursor stay on top. It is tested against the scene's depth buffer (found by watching which depth buffers the game binds) and lit with the sun direction from `C3D_LIGHTING::GetSunDirection`.
- The settings menu is drawn in a `Present` hook with the game's PNGs and bitmap fonts. While the pointer is over it, the game is told the pointer is off-screen and doesn't see the clicks.

## Files

- `src/kenshicam.c`: proxy, hooks, camera rig, input.
- `src/overlay.c`: pivot marker, depth test.
- `src/menu.c`: the F10 settings menu.
- `src/config.h`, `src/keys.h`: ini parsing and key names.
- `src/third_party/stb_image.h`: PNG decoder (public domain).
- `tools/probe.c`: the diagnostic build used to find the hooks (not part of the mod).
- `packaging/README.txt`: the readme that goes into the release zip.

## Support

If you enjoy the mod, you can support it on [Ko-fi](https://ko-fi.com/costeer) (there's a button in the F10 menu too).

## License

MIT, see `LICENSE`.
