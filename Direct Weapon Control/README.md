Direct Weapon Control (Door Kickers 2 Mod)

Standalone native `dk2ml` (API v3) mod for Door Kickers 2 (v1.14) that adds real-time manual trigger, aim control, and tactical reload while the mission clock is running.

* Features
- Hold Right-Click Aim + Tap/Hold Left-Click Fire: While holding Right-Click to steer a trooper's aim in real time, tap Left-Click for a single round or hold Left-Click for continuous fire at the weapon's real cyclic fire rate (works on rifles, SMGs, pistols, shotguns, LMGs, etc.). Accidental LMB unit-selection and LookAt-mode cycling are suppressed while firing.
- Customizable Direct-Aim Toggle Keybind with Modifiers (default `F`): Configure any main key plus any combination of Ctrl, Shift, and Alt (none, one, two, or all three — e.g. `F`, `Shift+F`, `Ctrl+Alt+F`, `Ctrl+Shift+Alt+X`) under Main Menu -> Modloader -> Direct Fire Control (with a one-click reset button). Press the keybind to lock manual mouse aiming onto the selected friendly trooper without holding Right-Click; steer freely with your mouse and tap/hold Left-Click to fire (works both standing still and moving along a path). Press the keybind again or `Esc` to exit; pausing yields Left-Click back to normal planning.
- Mounted DShK Tilt-Arc Slider Firing: While holding Left-Click on a mounted DShK's white tilt-arc arrow (`#waypoint_camera_slider`) to sweep left and right, tap or hold Right-Click to fire single 12.7mm rounds or sustained bursts straight down the barrel.
- Selectable Aim Modes (Modloader settings):
  - Aim at Cursor (Free Fire): Fires straight toward your mouse cursor immediately (works at walls/cover/blind corners) while swinging the trooper's muzzle onto target.
  - Wait for Muzzle Alignment: Waits until the trooper finishes turning and fires strictly along their actual muzzle vector.
- Tactical Reload on the Move (default `R`, customizable with Ctrl/Shift/Alt modifiers): Press the reload keybind on the selected or directly controlled trooper to reload their weapon without stopping movement, crouching, or losing Look-At / aiming control (they keep moving smoothly along their path and freely obey Look-At waypoints, Right-Click drag, and Direct-Aim steering during the reload).
- Unit Ring Tactical Indicator: Displays a crisp golden-amber diamond reticle on the 10-o'clock rim of the controlled trooper's selection circle (matching the exact size, zoom scaling, bevel, and aesthetic of the native unit ring badges; highlights crimson-orange while firing, dims subtly if toggle-locked while paused; toggleable in Modloader settings).
- Mod-Friendly: Routes every shot through native `Human_Server::CmdFirearmShoot` -> `Firearm::Fire` with zero XML overrides, so Wall Penetrating, Stray Rounds, Euphoria Ragdolls, QOL Tweaks / Rake5000 Gameplay Tweaks, era's Free Camera, era's UI Enhancements, and Helmet Cam all work seamlessly.

* Installation
1. Install [Door Kickers 2 Modloader (`dk2ml` 2.0.2+)](https://github.com/gabrweu/doorkickers-modloader).
2. Copy the `Direct_Fire_Control` folder to:
   `%LOCALAPPDATA%\KillHouseGames\DoorKickers2\mods_upload\Direct_Fire_Control`
3. Enable Direct Fire Control in the in-game Mods menu and restart the game.
* Building from Source
Requires [Zig](https://ziglang.org/) (tested with Zig 0.17.1):
```powershell
powershell -ExecutionPolicy Bypass -File .\source\build.ps1
```
This compiles `source/direct_fire_control.c` (using the unmodified `source/dk2ml/dk2ml.h` header) into `Direct_Fire_Control/native/direct_fire_control.dll`.

* Credits
- [Door Kickers 2 Modloader (`dk2ml`)](https://github.com/gabrweu/doorkickers-modloader) by gabrweu — required native plugin loader (API v3) and unmodified `dk2ml.h` header.
- [Triview Assault: Turns DK2 into FPS/TPS/Top-Down shooter game] by Aemaeth — inspired heavily by this mod.

- Designed for native compatibility with:
  - [QOL Tweaks](https://github.com/rake5000/qol-tweaks) & Rake5000 Gameplay Tweaks by Rake5000
  - Wall Penetrating by Monaka213
  - Stray Rounds by Petellius
  - Euphoria Ragdolls by bananaDevMan
  - era's Free Camera & era's UI Enhancements by era
  - Helmet Cam by Petellius
  - Bascially most of any other mods.

*(All plugin code in `source/direct_weapon_control.c` is original; no code was copied from the gameplay/UI mods listed above.)*
*(Developed with the full assistance of Gemini 4 Neon.)*
