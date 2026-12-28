# DriftDroid 1.4.2: Retro Rewind 6.14.3, Item Fever and Mario Kart Wii Deluxe

**Retro Rewind 6.14.3**, which Retro WFC now needs (error 22010), two mods, more speed,
and a few fixes.

## How to install

You need your own **Mario Kart Wii, PAL version (RMCP01)**, as an `.iso` or `.wbfs` file. You don't need a PC
for this release: all the files are ready below.

### Android

1. Download `DriftDroid-v1.4.2.apk` on your phone and open it. If Android asks, allow installing apps from
   your browser or file manager.
   - **Already have DriftDroid?** Just install it over the old one. Don't uninstall first, or you lose your
     saves.
2. Open DriftDroid, tap **Install with ISO/WBFS** and pick your game file. (Skip this if you're updating.)
3. To play Retro Rewind, press Play on its card. The first time, it downloads Retro Rewind 6.14.3 by itself.

### Switch

You need a Switch with custom firmware (Atmosphère) and the homebrew menu.

1. On the SD card, put `DriftDroid.nro` directly in the `/switch/` folder.
2. Make a folder named exactly `WiiCompiled` inside `/switch/`, and put your game file in it.
3. For Retro Rewind, put `RetroRewind.nro` in that same `/switch/WiiCompiled/` folder.
4. Open the homebrew menu by **holding R while you start any game**, and pick DriftDroid. Don't open it from
   the Album: it gets too little memory there and can crash.
5. For Retro Rewind, choose **Download Retro Rewind** on its card (about 1.8 GB). If you had an older
   one, choose **Update Retro Rewind** instead; from 6.13.5 that is about 370 MB.

Copy the files one by one. Don't drag whole folders over, or they end up in the wrong place.

### Item Fever and Mario Kart Wii Deluxe (optional)

First download the mod from its own page, the **Riivolution** version: Item Fever 1.1.2 or Mario Kart Wii
Deluxe X.5. Keep its `.zip`. DriftDroid's files only hold the game code, not the mod's tracks and pictures,
so you need both. Both mods are offline only.

**Android:**
1. Copy two files to your phone: `DriftDroid-ItemFever-1.4.2.zip` (or `DriftDroid-MKWDeluxe-1.4.2.zip`)
   **and** the mod's own `.zip`.
2. In DriftDroid, tap **Import game pack** and pick DriftDroid's file.
3. The mod's card appears on Home. Tap it and pick the mod's own `.zip` when it asks.

**Switch:**
1. Put `ItemFever.nro` (or `MKWDeluxe.nro`) in `/switch/WiiCompiled/`.
2. Unpack the mod's own `.zip` onto the root of the SD card, as you would for a Wii.
3. Open DriftDroid. The mod is under **More games**.

### After this release

This is the last release with ready-made Switch files and mod packs. From the next DriftDroid update on,
make them on your PC with DriftDroid Builder (Windows or Linux), which is also here. The Builder can already
make everything in this release from your own game file.

## New

- **Item Fever** by Kiwinner and **Mario Kart Wii Deluxe** by FJRoyet and the Deluxe Team, on Android
  and Switch. They show up in the launcher with their logos. See **Item Fever and Mario Kart Wii Deluxe** above.
  Both are offline only. Item Fever 1.1.2 and Mario Kart Wii Deluxe X.5 are the versions that work.
- A new app icon for the New Year.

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

## Known issues

- Item Fever on the Switch can drop to about 30 FPS with item rain and loot party on, even overclocked.
- Mario Kart Wii Deluxe has its own bloom and blur, which are strong by default. You can turn them down in
  the mod's own settings.
- Switch: only the newest run's log is useful. If the game crashes, copy `log.txt` and `stderr.txt` from
  `/switch/WiiCompiled/` before you open DriftDroid again.
- Pressing R while standing still drives backwards. The original game does this too; hold accelerate and
  press R to hop (#26).
- Modded characters may not appear in menus.
- Some players report that a gamepad is not detected (#13), accelerate stops responding (#3), or crashes
  before or during a race (#11, #23, #28, #35, #53). We don't know yet whether 1.4.2 changes these. If it
  happens to you, please attach diagnostics.

## What was tested

By hand, on one phone (Adreno 642L, Android 12) and one Switch:

- **Retro Rewind 6.14.3 online:** a full race on each, with no crash.
- **Original game, Item Fever, and Mario Kart Wii Deluxe with tricks:** played on each.
- The game code in the released files is the code that was tested; the app icon was changed afterwards.

**Not tested:** real Windows for the Builder, updating straight from 1.4.0, other phones, and how much
faster the Android changes are.
