# Tracer Customization (Door Kickers 2)

Fully customizable, ground-parallel 3D tracer units for **Door Kickers 2** (`v1.0.16.0` / `gameVersion="116"`), built on **dk2ml API v3** and designed to work seamlessly alongside **No Bullet Trails (NBT)**, **Distort Wave Bullet Tracer**, and **FBI HRT Ballistics (FHB)**.

---

## Features
- **Zero-Overhead Exact 3D Muzzle Alignment:** Auto-learns each newly detected weapon's local 3D `.khm` barrel muzzle offset once and reuses it with zero per-frame tracking overhead during gameplay (live barrel tracking runs only while the Editor Window is open for preview).
- **Unified Tracer & Distort Wave Trajectory:** Locks both TC's 3D tracer and Distort Wave onto the exact same bullet spread trajectory and 3D offset, while still cleanly clipping Distort Wave at the first wall on penetration.
- **1,222 Built-In Weapon Presets:** Ballistically calibrated defaults (including per-caliber & suppressed **Distort Wave Width**) for vanilla and modded friendly/enemy weapons (142 LMGs & HMGs enabled by default; all other small arms opt-in).
- **Movable In-Mission Editor Window:** Open via the Esc-menu **`TRACER`** button or customizable hotkey (default **`F8`**, rebindable directly in the Editor title bar or ModLoader options). Includes Global & per-weapon settings, 3D offset/angle, interval (every *N* shots), size, length, speed, **Distort Wave Width**, RGB color picker, live animated 3D preview, and per-weapon built-in `Reset`.
- **Sniper Support & Per-Weapon Distort Wave Control:** Independently toggle Tracer Customization's 3D tracer and Distort Wave / native trails on **any** weapon (including off-map Sniper Support, with distance-scaled sniper velocity and exact map `SniperPosition_Client` preview).
- **Wall Penetration Tracer Tracking *(Opt-In / Opt-Out)*:** Extends TC's 3D tracer through penetrated walls/cover when used with ballistics mods like FHB, while cleanly clipping Distort Wave at the first wall.
- **Ricochet 3D Tracers *(Opt-In / Opt-Out)*:** Renders a matching 3D glowing bounce tracer (inheriting the round's color and timed to impact) when a tracer round ricochets — works with FHB even when FHB's `ricochet_tracer=0`.
- **Short-Range & Zoom-Out Visibility:** Guarantees minimum 2-frame CQB visibility and minimum screen-space pixel width so slim pistol/rifle presets remain crisp at any range or camera zoom.
- **UI Layer Separation:** Renders world-space 3D tracers on ImGui's `BackgroundDrawList` (behind all ImGui UI windows) while keeping the Editor Window on `ForegroundDrawList`.
- **Included `Scan_NBT_Tracers.bat`:** Auto-scans vanilla and modded friendly/enemy firearm XMLs (excluding launchers, handhelds, melee, tasers, etc.) and appends any missing `tracerTemplate` entries to NBT so NBT works with any weapon pack.

---

## Installation
1. Install **dk2ml 2.0.2+** for Door Kickers 2.
2. Copy the `Realistic Tracer Extended/` mod folder (containing `mod.xml`, `native/realistic_tracer_ext.dll`, `Scan_NBT_Tracers.bat`, and `Scan_NBT_Tracers.ps1`) into your Door Kickers 2 `mods` or `mods_upload` directory.
3. Enable **Tracer Customization** in the in-game Mods menu.

---

## Recommended Mods & Load Order
1. **No Bullet Trails (NBT)** — Removes vanilla/modded smoke trails for a clean look.
2. **Distort Wave Bullet Tracer** *(optional)* — Load **after** NBT if using both; control per-weapon activation via the Editor's **Distort Wave / Native Trail** checkbox.
3. **FBI HRT Ballistics (FHB)** *(optional)* — Full wall-penetration tracking and 3D ricochet tracer support.
4. **Tracer Customization** — Load near the bottom.

---

## Compatibility Notes
- **FBI HRT Ballistics (FHB):** Works with both `ricochet_tracer=0` and `ricochet_tracer=1` in `penetration.ini`. Keeping `ricochet_tracer=0` is recommended for cleanest performance (TC renders its own 3D ricochet tracers automatically); if `ricochet_tracer=1` is left on, TC's default filter suppresses FHB's native ricochet particle to prevent double-rendering.
- **Other XML Tracer / Bullet Trail Mods:** Using other XML tracer/FX overhauls without NBT may show both native trails and TC's 3D tracers together. Run `Scan_NBT_Tracers.bat` or use the per-weapon **Distort Wave / Native Trail** checkbox to manage them.
- **Texture Mods Overriding `distort_3octaves.tga` (e.g. Brizfects):** Mods that replace `textures/fx/distort_3octaves.tga` with a blank texture will hide Distort Wave's heat-shimmer effect; restore vanilla `distort_3octaves.tga` or adjust load order if using Distort Wave.
- **Non-`dk2ml` Native Mods:** Fully compatible with other `dk2ml` plugins; external DLL/ASI mods that raw-patch `Firearm::Fire` outside `dk2ml` may conflict.

---

## Building from Source
Requires **Zig** (`zig cc`) targeting `x86_64-windows-gnu`:
```powershell
cd source
powershell -ExecutionPolicy Bypass -File build.ps1 -Zig "<path-to-zig.exe>"
```
Output DLL: `Realistic Tracer Extended/native/realistic_tracer_ext.dll`

---

## Credits
- **KillHouse Games** — Door Kickers 2
- **dk2ml** — Native ModLoader & Safe Hook API
- Authors of **No Bullet Trails**, **Distort Wave Bullet Tracer**, and **FBI HRT Ballistics**

> **Note:** This mod was created with the full assistance of **Gemini 4 Neon**.
