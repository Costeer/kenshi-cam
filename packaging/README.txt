Kenshi Cam @VERSION@ - a free-roaming orbit camera for Workers & Resources: Soviet Republic
https://github.com/Costeer/kenshi-cam

INSTALL (Windows)
  Copy dinput8.dll into the game folder, next to SOVIET64.exe:
    ...\steamapps\common\SovietRepublic\
  Start the game normally through Steam.

INSTALL (Linux / Steam Deck, Proton)
  1. Copy dinput8.dll into the game folder, next to SOVIET64.exe.
  2. In Steam: right-click the game > Properties > Launch Options, enter:
       WINEDLLOVERRIDES="dinput8=n,b" %command%
  3. Start the game normally through Steam.

CONTROLS (defaults)
  W A S D / arrow keys   pan (hold Left Shift to go faster)
  Middle mouse + move    orbit around the point you look at
  Right mouse + move     drag the map like the game; orbits while a building
                         or build tool is selected; in road/rail tools,
                         holding it still goes to the game (flatten terrain)
  Mouse wheel            zoom
  F10                    settings menu (Esc closes it)
  L                      while following a vehicle (ground-level camera on):
                         camera turns with the vehicle on/off
  F8                     free-flight camera on/off

SETTINGS
  Press F10 in game. Everything is saved to kenshicam.ini in the game folder,
  which is created on the first start.

SUPPORT
  https://ko-fi.com/costeer

UNINSTALL
  Delete dinput8.dll (and kenshicam.ini / kenshicam.log if you like) from the
  game folder. On Proton, also remove the launch option.

PROBLEMS
  The mod writes kenshicam.log in the game folder. If something doesn't work,
  open an issue on GitHub and attach that file.
  Kenshi Cam replaces the game's camera, so don't combine it with another
  camera mod. Other mods that also ship a dinput8.dll can't be used at the
  same time.
