# DriftDroid 1.4.1: small update before the big one

**Retro Rewind 6.13.5** (needed for Retro WFC), a new launcher on Android and Switch, and fixes.

## Updating

- **Android:** install the APK over your current DriftDroid. Don't uninstall first. Then press Play on
  Retro Rewind; it updates its files to 6.13.5 by itself.
- **Switch:** make new files with DriftDroid Builder 1.4.1 and copy **both**: `DriftDroid.nro` to
  `/switch/` and `RetroRewind.nro` to `/switch/WiiCompiled/`. Then open DriftDroid. If your Retro Rewind
  files are older, its card says **Update Retro Rewind**. From 6.13.4 this is a small download; a very
  old pack is downloaded again in full.

## New

- A new launcher on both platforms: Mods (browse and install from GameBanana), Rooms, Ranks, Profile,
  and themes. Android also has a Mii editor.
- Switch: touch in the launcher, and one sideways Joy-Con per player.
- Android: a **Fixed center** switch for the on-screen stick (#39).

## Future Retro Rewind updates

When Retro Rewind releases an update, run DriftDroid Builder 1.4.1 again: import the new pack on
Android, or copy the two new files to the Switch, which then downloads the matching Retro Rewind files
itself. This is built to usually need no new DriftDroid, but no newer Retro Rewind exists yet to
test it with, and a big change in Retro Rewind or Retro WFC can still need a DriftDroid update.
Players who use the APK without the Builder still need a new APK for new game code.

## Fixed

- Retro Rewind 6.13.5 (#32; error 22010, #37).
- A fault in how the game switches between its internal tasks, which could replace one task's values
  with another's. It may be behind some Retro Rewind online crashes; see Known issues.
- Switch: Retro Rewind no longer starts with files from a different Retro Rewind release.
- The 30 FPS option works in Retro Rewind again on Android (#34).
- Android tilt steering: the stick stays on screen, so you can push it up or back to aim items. Push it
  sideways to take over the steering.
- Android save import and export: the game you picked is remembered even if Android closes the app, and
  large files no longer freeze the launcher.
- Retro WFC error 20100 on slower connections (#16).
- Vulkan not starting on the Mangmi Air X (#3).

## Known issues

- **Retro Rewind online can still crash.** We fixed a fault that may be behind some of these crashes
  (reproduced on a PC), but have little online testing since.
- Modded characters may not appear in menus.
- Tapping R while standing still can drive backwards instead of hopping (#26).
- Items may not throw forward, especially with the Wii Wheel (#41).
- Switch: a two-player race on Luigi Circuit with two sideways Joy-Cons crashed in earlier testing and
  has not been retested.
- Switch: custom costumes on computer drivers need **Simpler computer karts** turned off (#40).
- Switch: the new "Retro Rewind is for another version" messages are in English only.
- Some players report that a gamepad is not detected (#13), accelerate stops responding (#3), or
  crashes before a race (#11, #23, #28, #35). If it happens to you, please attach diagnostics.

## What was tested

- **Android:** an online race joined with other players, on an APK that differs from the released one
  only in the build's ID file. It was installed over a 1.4.1 test build, and opened with saves and
  Retro Rewind 6.13.5 in place; Retro Rewind reached its title screen at 60 FPS. On an earlier test
  build: offline races in both games, the Fixed center stick and 30 FPS in Retro Rewind.
- **Switch, final files:** with the card set back to 6.13.4, Retro Rewind was updated to 6.13.5, and
  online worked with no crash in the log.
- **Switch, earlier builds:** a finished online race with the task switching fix.
- **Switch downloader, on a PC** against Retro Rewind's server: 6.13.4 to 6.13.5, and a pretend later
  release; a wrong checksum was refused.
- **Builder:** on Linux, Android and Switch builds from a disc image. On Windows only under Wine,
  Android only, with an earlier build of the builder.
- Automated tests: 78 pass.

**Not tested:** updating an Android phone straight from 1.4.0; a first-time Retro Rewind download;
the new tilt aiming and save import/export on a phone (they have automated tests); importing the
final game pack on a phone; real Windows; the Switch build under Windows; two-player Joy-Con play;
and not every page of the new launchers.
