<img src="../assets/headers/how-it-works.png" alt="How Kenshi Cam works" width="640">

This folder holds the mod's source. Build instructions are in the [main README](../README.md#building).

## Overview

- The engine (`C3DDLL64.dll`) loads `dinput8.dll` for input, so the proxy DLL runs inside the game and forwards everything to the real DirectInput.
- `SOVIET64.exe` sets its main camera through the engine's `C3D_CAMERA::ViewSetPosition/ViewSetRotation/ViewSetLookAt` imports. Kenshi Cam redirects those imports and writes its own pose for the main camera. Rendering, mouse picking, culling and sound all use that camera, so they stay consistent.
- The game's camera controller eases the camera toward its own target every frame. That steady pull is ignored; only sudden changes are used (a jump-to, or a wheel zoom the game accepted).
- Everything in the game's code is found by byte patterns, not fixed addresses. If a pattern isn't found, the affected feature switches off and `kenshicam.log` says so.
- Terrain height comes from the engine's `C3D_TERRAIN::CollisionTerrainHeightOverPoint`.

## Input

- Keyboard and mouse state are read in the DirectInput `GetDeviceState` hook, which the game calls once per frame. The camera rig updates there.
- Keys and buttons bound to the camera are cleared before the game sees them, so it doesn't also pan or turn.
- With a build tool selected, the right button is held back until it's clear what it's for. If the mouse moves, it orbits and the game never sees the button. A quick click is replayed to the game. A still hold is handed to the game after a moment (roads: hold to flatten terrain).
- While the settings menu is open and the pointer is over it, the game's `GetCursorPos` calls report the pointer as off-screen, so the game doesn't highlight or click anything under the menu.

## Following a vehicle

- The game's camera routine first runs a follow controller (a pointer in the game-state object) and skips its map camera while that controller is active.
- Kenshi Cam reads the controller's "active" flag every frame and whenever the game sets the camera. While it is set, the game drives the camera and sees the input.
- When it clears, the rig takes over from the last pose the follow camera set. In that same frame the game's map camera would otherwise put back the angle it had before the follow.
- With the ground-level camera on:
  - Two loads of a shared constant (25 m, the closest follow zoom) and one more (5 m, the follow camera's terrain clearance) are pointed at floats in a page allocated within reach of the game's code.
  - The controller's height above the vehicle is lowered as the follow distance shrinks.
  - The L lock reads the vehicle's node matrix (`C3D_NODE::GetMatrix`) and turns the pose the follow camera sets by the vehicle's heading change.

## Wheel zoom

The game only takes a wheel notch as a zoom in while the camera is more than 20 m above the terrain. Kenshi Cam's camera is often lower, and Kenshi Cam notices a wheel zoom by the game's move. The constant in that one check is repointed so the wheel zooms both ways at any height. The game still keeps its own camera 20 m up.

## Drawing

- The pivot marker is drawn right after the game finishes the 3D scene (`C3D_POSTEFFECT::RenderFinal`), so the game's windows and cursor stay on top.
- The marker is tested against the scene's depth buffer, found by watching which depth buffers the game binds. It is lit with the sun direction from `C3D_LIGHTING::GetSunDirection`.
- The settings menu is drawn in a `Present` hook with the game's own PNGs and bitmap fonts.

## Files

- `kenshicam.c`: proxy, hooks, camera rig, input, follow-camera handling.
- `kenshicam.h`: state shared between the files, version number.
- `overlay.c`: Direct3D 11 hooks, pivot marker, depth test.
- `menu.c`: the F10 settings menu.
- `config.h`: `kenshicam.ini` defaults, parsing and the default file's text.
- `keys.h`: key names for the ini.
- `third_party/stb_image.h`: PNG decoder (public domain).
- `../tools/probe.c`: the diagnostic build used to find the hooks (not part of the mod).
- `../packaging/README.txt`: the readme that goes into the release zip.
