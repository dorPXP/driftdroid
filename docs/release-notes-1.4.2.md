# DriftDroid 1.4.2: Retro Rewind 6.14.3, Item Fever and Mario Kart Wii Deluxe

**Retro Rewind 6.14.3**, which Retro WFC now needs (error 22010), two mods, more speed,
and a few fixes.

## Updating

- **Android:** install the APK over your current DriftDroid. Don't uninstall first. Then press Play on
  Retro Rewind; it updates its files to 6.14.3 by itself. You don't need a PC.
- **Switch:** make new files with DriftDroid Builder 1.4.2 and copy **both**: `DriftDroid.nro` to
  `/switch/` and `RetroRewind.nro` to `/switch/WiiCompiled/`. Then open DriftDroid and choose
  **Update Retro Rewind**. From 6.13.5 that is about 370 MB.

## New

- **Item Fever** by Kiwinner and **Mario Kart Wii Deluxe** by FJRoyet and the Deluxe Team, on Android
  and Switch. Make them with DriftDroid Builder 1.4.2 from your own game and the mod's download; they
  then show up in the launcher with their logos.

## Faster

- Switch: sound runs on its own processor core during offline races (about 9% more FPS in a 12-kart
  Item Fever race without overclocking).
- Switch: the game code is again built with a recording of real races, so the busiest parts come first.
- Android: **Multithreaded graphics** is on by default on Vulkan phones with at least four fast cores.
  A choice you already made in the settings stays.
- Android: the game reserves much less graphics memory at the start, for phones that close the game
  when memory runs out (#53).
- Android: on phones with two fast cores, the game is no longer squeezed onto those two.

## Fixed

- Wii Wheel and shake to trick: holding up on the stick throws items forward again (#41).
- Switch launcher: left and right work on Home from the start.
- The settings say that Retro Rewind costumes don't show on computer players while **Simpler computer
  karts** is on (#40).

- Retro Rewind 6.14.3 (#37, #51, #52). It also brings Retro Rewind's own fix for a crash after a Grand
  Prix in languages other than English.
- Retro Rewind on the Switch starts much faster, thanks to TomasUribe (#43).
- Android: sound comes back after you switch apps or the sound output changes.
- The launcher reads VR and BR from Retro Rewind 6.14's new rating file.
- Black frames no longer flicker over the game while it starts (from KartPad).
