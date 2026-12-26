DriftDroid Builder 1.4.2
========================

This program makes DriftDroid's Switch files, and an optional Android game pack with the newest
Retro Rewind code, on your own computer from your own disc. (The Android APK already includes the game
code; you only need this for Switch or for a newer Retro Rewind.)

You need:
  - A 64-bit PC running Windows 10 or 11, or Linux (x86-64), about 10 GB of free disk space (16 GB for Android and Switch together) and an
    internet connection.
  - Your Mario Kart Wii disc as an .iso or .wbfs file. It must be the PAL (European) version,
    game ID RMCP01. Split .wbfs files (.wbfs + .wbf1) work too.
  - For Switch: devkitPro with "Switch Development" installed
    (https://devkitpro.org/wiki/Getting_Started). Android needs nothing extra.

How to use it:
  1. Unpack this whole folder somewhere with a short path, for example C:\DriftDroidBuilder or
     ~/DriftDroidBuilder. Keep the DriftDroidBuilder program and the "toolkit" folder together.
  2. Windows: double-click DriftDroidBuilder.exe.
     Linux: double-click DriftDroidBuilder, or run  ./DriftDroidBuilder  in a terminal.
  3. In the window: choose your disc image (or drag it onto the window), pick Android, Switch or
     both, tick the games you want, and press Start. It takes between 30 minutes and a couple of hours, depending on your
     computer. The first time it also downloads the Android compiler (about 700 MB).
  4. When it is done, the window tells you what to copy where. The files are in the "output"
     folder:
       Android: DriftDroid-GamePack-1.4.2.zip
         Copy it to your phone, open DriftDroid and tap "Import game pack".
       Switch:  switch/DriftDroid.nro and switch/RetroRewind.nro
         Copy DriftDroid.nro to /switch/ and RetroRewind.nro to /switch/WiiCompiled/ on the SD card.
  5. Press "Free up space" at the end to delete the "work" folder and get the disk space back.

  No window? (For example on a Linux machine without a desktop.) Run it in a terminal with
  --android and/or --switch, and the disc image:  ./DriftDroidBuilder --android mkwii.iso

Retro Rewind updates:
  The builder always uses the newest Retro Rewind it finds on Retro Rewind's own update server, so
  when Retro Rewind releases an update, run this same builder again. This usually needs no new
  DriftDroid or builder, but a big change in Retro Rewind or Retro WFC can still need one. The
  builder does not update itself, and releases newer than it are untested.
  Android: import the new game pack. The app then accepts that release and downloads it.
  Switch: copy BOTH new files (DriftDroid.nro and RetroRewind.nro). DriftDroid then offers to
  update Retro Rewind and downloads it. It will not start Retro Rewind with files from a different
  release. After an update that changes only tracks or other files, choose Download again.
  To build for an older Retro Rewind release, add  --retro-rewind 6.13.3  (the version you want).

Other mods (Item Fever 1.1.2, Mario Kart Wii Deluxe X.5):
  Each mod becomes a game of its own in DriftDroid, with its own save. They are offline only.
  DriftDroid cannot hand out these mods' files: download the mod from its own page (the Riivolution
  version) and keep the .zip, you need it twice.
  1. In the builder, tick the mod and choose its .zip. Untick Mario Kart Wii and Retro Rewind if your
     DriftDroid already has them: then only the mod is made, which is quicker.
  2. Android: copy DriftDroid-ItemFever-1.4.2.zip or DriftDroid-MKWDeluxe-1.4.2.zip AND the mod's own
     .zip to your phone. In DriftDroid, tap "Import game pack" and pick the first. The mod's card
     then appears on the Home page and asks for the second.
     Switch: copy ItemFever.nro or MKWDeluxe.nro to /switch/WiiCompiled/, and unpack the mod's own
     .zip onto the SD card as you would for a Wii. DriftDroid shows it under "More games".
  Without the window:  ./DriftDroidBuilder --android --mods-only --mod item-fever=ItemFever.zip mkwii.iso
  (the other one is  --mod mkw-deluxe=...).
  Only these releases of the mods work. When a mod updates, it needs a newer DriftDroid Builder.

A game pack only works with the DriftDroid version it was made for. When DriftDroid updates, get the
matching builder and make a new pack.

If something goes wrong, builder-log.txt in this folder has the details. Please attach it when you
report a problem.
