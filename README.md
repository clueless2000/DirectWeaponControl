# Direct Weapon Control

A standalone native plugin (`dk2ml` API v3) for **Door Kickers 2** (v1.15) that adds real-time manual aim, trigger control, tactical reload on the move, crouch toggle, mounted DShK direct/suppressive fire, and full multi-player Co-op support while the mission clock is running.

> **DK2 v1.15 Compatibility Update:**
> - Updated manifest (`gameVersion="115"` / `MOD_GAME_VERSION 115u`) and replaced functions MSVC-inlined in DK2 v1.15 (`GameClient::IsPaused` → `GameServer::IsGamePaused` / `GameRenderer::WillRenderPauseEffect`, `Firearm::ReadyAim` → `Human_Server::CmdFirearmReadyAim`, `Human_Server::CmdFirearmShoot` → direct `Firearm::Fire` with `Entity_Common::m_up` + `Firearm::m_muzzleDistance`).

---

## Features

- **Hold Right-Click Aim + Tap/Hold Left-Click Fire:** While holding Right-Click to steer a trooper's aim in real time, tap Left-Click for a single round or hold Left-Click for continuous fire at the weapon's real cyclic fire rate (works on rifles, SMGs, pistols, shotguns, LMGs, etc.). Accidental LMB unit-selection and LookAt-mode cycling are suppressed while firing.
- **Customizable Direct-Aim Toggle Keybind with Modifiers (default `F`):** Configure any main key plus any combination of Ctrl, Shift, and Alt under `Main Menu → Modloader → Direct Weapon Control` (with a one-click reset button). Press the keybind to lock manual mouse aiming onto the selected friendly trooper without holding Right-Click; steer freely with your mouse and tap/hold Left-Click to fire (works both standing still and moving along a path). Press the keybind again or `Esc` to exit; pausing yields Left-Click back to normal planning.
- **Mounted DShK Tilt-Arc Slider Firing & Double-Click Suppressive Fire:**
  - While holding Left-Click on a mounted DShK's white tilt-arc arrow (`#waypoint_camera_slider`) to sweep left and right, tap or hold Right-Click to fire single 12.7mm rounds or sustained bursts straight down the barrel.
  - Double-click the tilt-arc arrow to toggle hands-free suppressive fire ON/OFF per gunner, with configurable double-click interval, rounds per burst (`0` = continuous, `1–20`), and burst pause time.
- **Selectable Aim Modes (Modloader settings):**
  - **Aim at Cursor (Free Fire):** Fires straight toward your mouse cursor immediately (works at walls/cover/blind corners) while swinging the trooper's muzzle onto target.
  - **Wait for Muzzle Alignment:** Waits until the trooper finishes turning and fires strictly along their actual muzzle vector.
- **Tactical Reload on the Move (default `R`):** Reload the selected or directly controlled trooper's weapon without stopping movement, crouching, or losing Look-At / aiming control (customizable keybind + Ctrl/Shift/Alt modifiers).
- **Crouch Key (default `C`):** Toggle crouch/stand on the selected or directly controlled trooper (customizable keybind + Ctrl/Shift/Alt modifiers).
- **Disable AI Auto-Aim During Direct Control:** Optionally suppresses automatic AI target-acquisition and auto-firing on the directly controlled unit only, restoring normal AI as soon as direct control ends.
- **Unit Ring Tactical Indicator:** Displays a tactical yellow diamond badge on the 10-o'clock rim of the controlled trooper's selection ring (crosshair for Direct Weapon Control, suppressive-fire icon for DShK suppressive fire; toggleable in Modloader settings).
- **Full Two-Way Co-op Support (2–4 Players, Host ↔ Guests):**
  - Guests can use Direct Aim & Manual Fire, Tactical Reload on the Move, Crouch Key, Look-At clearing, and Mounted DShK Suppressive Fire on their own troopers simultaneously alongside the Host and other Guests (`Net_CanLocalClientControl` ownership guard).
  - Completely silent in chat and idle in Single-Player; Modloader setting differences between players are completely negligible (each player's troopers follow that player's own Aim Mode, Auto-Reload, Tactical Reload, Disable AI Auto-Aim, and DShK burst settings).
  - Two-way badge sync so Host and all Guests see each other's active Direct-Fire and DShK Suppressive-Fire diamond badges.
- **Mod-Friendly:** Routes every shot through native `Firearm::Fire` with zero XML overrides, so Wall Penetrating, Stray Rounds, Euphoria Ragdolls, Realistic Ammo Count, QOL Tweaks / Rake5000 Gameplay Tweaks, era's Free Camera, era's UI Enhancements, and Helmet Cam all work seamlessly.

---

## Requirements

- [Door Kickers 2 Modloader (`dk2ml` 2.0.2+)](https://github.com/gabrweu/doorkickers-modloader)
- Door Kickers 2 **game version 115** (all symbols, offsets, sizes, and enums are resolved dynamically from `DoorKickers2.pdb`)

## Installation

1. Install [Door Kickers 2 Modloader (`dk2ml` 2.0.2+)](https://github.com/gabrweu/doorkickers-modloader).
2. Copy the `Direct Weapon Control` folder to:
   ```text
   %LOCALAPPDATA%\KillHouseGames\DoorKickers2\mods_upload\Direct Weapon Control
   ```
3. Enable **Direct Weapon Control** in the in-game Mods menu and restart the game.

## Building from Source

Requires [Zig](https://ziglang.org/) (tested with Zig 0.17.x):

```powershell
.\source\build.ps1 -Zig path\to\zig.exe
```

This compiles `source/direct_weapon_control.c` (using the unmodified `source/dk2ml/dk2ml.h` header) into `native/direct_weapon_control.dll`.

## Credits

- [Door Kickers 2 Modloader (`dk2ml`)](https://github.com/gabrweu/doorkickers-modloader) by gabrweu — required native plugin loader (API v3) and unmodified `dk2ml.h` header.
- *Triview Assault: Turns DK2 into FPS/TPS/Top-Down shooter game* by Aemaeth — inspired heavily by this mod.

Designed for native compatibility with:
- [QOL Tweaks](https://github.com/rake5000/qol-tweaks) & Rake5000 Gameplay Tweaks by Rake5000
- Wall Penetrating by Monaka213
- Stray Rounds by Petellius
- Euphoria Ragdolls by bananaDevMan
- era's Free Camera & era's UI Enhancements by era
- Helmet Cam by Petellius
- Basically any other mod.

*All plugin code in `source/direct_weapon_control.c` is original; no code was copied from the gameplay/UI mods listed above.*
*Developed with the full assistance of Gemini 4 Neon.*
