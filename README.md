# <img width="72" height="72" alt="ic_bioshock3d" src="https://github.com/user-attachments/assets/75de8ccc-6331-4cd8-a964-bde2c63446db" /> BioShock 3D for Android

Unofficial Android port of the 2009 BREW mobile game **BioShock 3D**. The original ARM code runs on a custom BREW runtime with full controller support.

## Features

- Classic (320×240) and HD (800×480) game builds, detected automatically
- Levels 1–4, analog turning and looking
- Fixes: no view snap-back, damage glow instead of bars, centred menus, skippable cutscenes, no black flashes

## Controls

| Controller | Action |
|---|---|
| Left stick | move / strafe |
| Right stick | turn / look |
| A, RT | confirm / attack |
| X | use |
| Y / LT | weapon / plasmid mode |
| LB / RB | reload / heal, skip |
| L3, Select | crouch |
| R3 | crouch (Classic) / change ammo (HD) |
| B | back |
| Start | skip cutscene / pause |

## Build

1. Copy your own game files (`bio3d.mod`, `bio3d.mif`, `bio3d.idx`, `bio1.dat`–`bio7.dat`) to `app/src/main/assets/game/` and the sounds converted with `tools/convert_sounds.py` (needs Python 3 and ffmpeg) to `app/src/main/assets/snd/`.
2. Open the project in Android Studio (NDK r23c) and build. Target: armeabi-v7a, Android 4.1+.

## Legal

Fan project, not affiliated with Take-Two Interactive or 2K. BioShock is a trademark of Take-Two Interactive Software, Inc. No game data is included in this repository.

## License

Source code: [MIT](LICENSE). The game and its trademarks are not covered.
