# The Switch launcher

The launcher that opens before the game on the Nintendo Switch. It is drawn with Dear ImGui inside the game
runtime (`runtime/src/switch_launcher.cpp`), so it needs no extra files and starts in a second. Since
November 2026 it follows the layout of the phone launcher.

## Pages

A bar at the top has five tabs, like the phone: **Home, Mods, Rooms, Ranks, Profile**, plus a gear.

| Page | What it shows |
|---|---|
| **Home** | Game cards (Retro Rewind and Mario Kart Wii, or only Retro Rewind in the Retro Rewind program) with a Play button, a **Trackside** strip (how many racers are online), and the tools: install or reinstall the game, browse the SD card, quit. The round button beside Play opens the Retro Rewind pack options. |
| **Mods** | Two pages, switched with left and right (or by tapping): **Installed** (the folder list: on/off, order, delete) and **Get more** (the store, below). |
| **Rooms** | Who is racing on Retro Rewind right now: rooms, player counts, average VR and track. The highlighted room's players are listed on the right. Data from rwfc.net (read only). |
| **Ranks** | The top 100 by VR, with VR gained over the last 24 hours, week and month. Data from rwfc.net. |
| **Profile** | The licenses in your Retro Rewind and Mario Kart Wii saves: name, friend code, VR, BR, races, wins and friends. **Y** opens **Mii data** (export, add or replace Miis). |

Rooms, Ranks and the store need the Switch to be online. Without a connection they say so; nothing else is
affected.

## Controls

| Input | Action |
|---|---|
| D-pad or left stick | move the highlight (left and right switch the Mods pages) |
| **A** / **B** | select / back |
| **L** and **R** | previous and next tab |
| **+** | the theme screen |
| **X**, **Y** | page actions, shown in the footer (refresh, category, mod order, delete...) |
| **Touch** | a tap presses a button or a tab, a drag up or down scrolls a list, a finger on a slider or on the colour square sets it |

## Themes

Open the gear or press **+**. The launcher has 15 built-in looks and any theme files you add.

- **Looks:** Flat, Glass, Aero (Frutiger style) and Skeuomorphic (metal, leather). **Classic** is the default:
  the original dark checkerboard drifting slowly, with grey buttons and Wii blue.
- **Make your own** (press **X** on the theme screen): look, background (gradient or checkerboard), the top,
  bottom and accent colours, panel opacity and corner roundness. Everything updates as you change it.
  Each colour opens a **colour picker**: a saturation/brightness square, a hue bar, a palette, and the hex value.
  D-pad moves in the square, **L**/**R** turn the hue, **X** steps through the palette, **A** keeps the colour and
  **B** goes back to the one you had. **Save this theme** writes it to the Themes folder.
- **Your choice is remembered** in `/switch/WiiCompiled/theme.json`.
- **Theme files** go in `/switch/WiiCompiled/Themes` and appear in the list. The Android launcher's
  **Export theme** writes the same format (`"format": "driftdroid-theme"`), so a theme made on the phone,
  including its background picture, can be copied over. Plain JSON; fields: `name`, `look`
  (`flat|glass|aero|skeuo`), `texture`, `top`, `bottom`, `accent` (`#RRGGBB`), `angle`, `panelAlpha`,
  `cornerScale`, `pattern` (`checker|none`), and optionally `dim`, `luma` and `image` (the picture, base64).
- **Pictures:** JPEG or PNG inside a theme file, at most about 6 MB of file. The picture is scaled to fill the
  screen, centred, and darkened by `dim`. It decodes in the background, so applying a big photo does not
  freeze the launcher; the gradient shows until it is ready. A session can load six different pictures.
  GIF and video backgrounds are not supported on the Switch (there is no video decoder in the runtime).

## The Mods store

**Mods > Get more** browses Mario Kart Wii on GameBanana (the same public API the phone launcher uses).

- Press **Y** to change the category (All, Skins, Tracks, UI, Other) and **X** to refresh. More pages load as you
  reach the end of the list.
- The right side shows the highlighted mod's description, counts and files.
- **A** (or a tap on the row) downloads the mod's first `.zip` into `/switch/WiiCompiled/Mods`, with a progress
  bar (**B** cancels). The Installed page then unpacks it by itself, like any `.zip` you copy there.
- Mods that are only `.7z` or `.rar` say so and cannot be installed here yet (the runtime has no extractor for
  them). There is no search yet.

## Files on the card

```
/switch/DriftDroid.nro                      the launcher program (the Home-menu tile starts this one)
/switch/WiiCompiled/RetroRewind.nro         the Retro Rewind program
/switch/WiiCompiled/theme.json              the theme in use
/switch/WiiCompiled/Themes/*.json           your theme files
/switch/WiiCompiled/Mods/                   installed mods (folders) and downloaded .zip files
/switch/WiiCompiled/Mii/                    the Mii exchange folder
```

## Languages

All launcher text goes through the same translation tables as the rest of the project (14 languages, see
`docs/languages.md`). New launcher strings are added to `i18n/extra_keys.txt`, then
`python3 tools/i18n/extract.py` and `python3 tools/i18n/gen.py` regenerate the data.

## For developers

| File | Role |
|---|---|
| `runtime/src/switch_launcher.cpp` | the pages, input (pad, touch), the store and the online pages |
| `runtime/src/switch_theme.cpp`, `runtime/include/switch_theme.h` | presets, palette, theme files, backdrop and the Flat/Glass/Aero/Skeuo drawing |
| `runtime/src/switch_net.cpp`, `runtime/include/switch_net.h` | HTTPS GET and download (mbedTLS, certificates from `cacert.pem`, redirects, chunked bodies) and a small JSON reader |
| `runtime/third_party/stb/stb_image.h` | JPEG and PNG decoding for theme pictures (public domain / MIT) |

The theme module has no console dependencies, so its looks can be rendered on a PC with a software
rasteriser to check them without hardware. Remote testing of the real launcher is described in the handoff notes.
