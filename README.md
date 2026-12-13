# BioShock 3D for Android

Unofficial Android port of **BioShock 3D**, the 2009 BREW mobile game. The original ARM game code runs on a custom BREW compatibility layer, with full controller support. Built for Android handhelds (tested on a Retroid Flip 2).

## Features

- Own BREW runtime: ARMv5TE/Thumb interpreter and implementations of IShell, IDisplay, IBitmap, IImage, sound and file APIs
- Two game builds, detected automatically:
  - **Classic** – 320×240 (4:3), BREW prototype of 28 Aug 2009 with LG enV release data
  - **HD** – 800×480 (5:3), release v1.5.1.3 for the LG VX11000
- Levels 1–4
- Analog turning and looking with the right stick
- Fixes and improvements over the original:
  - view no longer snaps back to centre while walking or turning
  - red damage glow instead of the damage bars
  - centred menu text
  - Start skips cutscenes
  - no black flashes in cutscenes (soft cross-fade instead)
  - hacking minigame mapped to the controller

## Controls

| Controller | Action |
|---|---|
| Left stick | move / strafe |
| Right stick | turn / look up and down |
| A, RT | confirm / attack |
| X | use (minigame: speed up the flow) |
| Y | weapon mode |
| LT | plasmid mode |
| LB | reload / EVE |
| RB | heal / skip |
| L3, Select | crouch |
| R3 | crouch (Classic) / change ammo (HD) |
| B | back |
| Start | skip cutscene / pause |

## Game files

**No game files are included.** You need your own copy of the BREW game:

- `bio3d.mod`, `bio3d.mif`, `bio3d.idx`, `bio1.dat` – `bio7.dat` → `app/src/main/assets/game/`
- sounds converted to OGG → `app/src/main/assets/snd/` (see `tools/convert_sounds.py`)

## Building

- Android Studio, Android NDK r23c
- Target: `armeabi-v7a`, minSdk 16, no AndroidX
- Open the project, build and install

## Legal

BioShock is a trademark of Take-Two Interactive Software, Inc. This is a non-commercial fan project and is not affiliated with or endorsed by Take-Two Interactive or 2K. No copyrighted game data is distributed in this repository.

## License

The source code in this repository is released under the [MIT License](LICENSE). The license does not cover the game, its data or any trademarks.
