# ob12-emu

## This fork

Work on top of Tuth's emulator. This branch has all of it; the fixes and the display colors are offered upstream
as pull requests 4, 5 and 6.

- **Downloads:** builds for Windows x64 and macOS, without the firmware files, are under
  [Releases](https://github.com/dougiebz/ob12-emu/releases).
- **Formats:** CLAP on Windows and macOS, VST3 on macOS, beside the author's Windows VST3 and hjprod's
  macOS Audio Unit and standalone app.
- **Display and lamps:** Original, four OLED colors (green, amber, red, white) and LCD green.
- **Panel colors:** Original, Modern dark, Light, Honeybee, Redline.
- **Photo panel:** surface, knobs, slider caps and keys drawn from images in an optional `skin` folder beside the `rom`
  folder. The images are in [`skin/`](skin/), with where to copy them.
- **Keyboard section:** pitch and modulation wheels, the ribbon with its keys and 49 keys under the panel, switched
  on the preferences page. The keys and the wheels move with MIDI IN. The ribbon plays from the mouse: it sets the
  Master's ribbon line (ADC 0, mux 0 on the Panel C sheet), in programs that assign it. Wheel mode, keyboard sense,
  relative and hold take the mouse there too.
- **MIDI:** notes and controllers of every channel play the unit, for hosts that keep the keyboard's own channel
  (a checkbox, on as it comes). Every knob and slider can have a controller, and every parameter has an NRPN: the
  list and the one setting to make are in [docs/MIDI.md](docs/MIDI.md). The two tap tempo keys work. With FOLLOW HOST TEMPO the host's tempo goes in as
  MIDI clock and the unit's RX CLOCK page is set to follow.
- **Programs in the host:** the unit's 256 programs by name, as a VST3 program list and parameter, CLAP presets and
  Audio Unit factory presets.
- **Project state:** VST3, CLAP and Audio Unit keep the whole machine in the host's project, the same bytes on
  Windows and macOS.
- **Preferences page:** panel, display, output gain, size, keyboard section, the sysex and memory actions, and the
  credits. Opened from the gear or the right-click menu.
- **Fixes:**
  - bounds checks in the panel art loader and the MIDI file sysex reader;
  - the machine keeps running when the host stops asking for audio;
  - the data dial is dragged up and down;
  - the two tap tempo keys work (the keys and the Master's PPG0 timer were missing);
  - a keyboard that sends on another MIDI channel plays the unit;
  - with FOLLOW HOST TEMPO on, the clock runs while the host plays and stops with it, so an arpeggio with HOLD stops too;
    where no host says, as in the players, it runs at 120 instead of the arpeggio falling silent;
  - the keyboard section's keys and wheels follow MIDI IN, its ribbon plays, and wheel mode, keyboard sense,
    relative and hold take the mouse there;
  - the firmware is found in the user folder, and a notice says so when it is missing;
  - macOS: the panel is drawn whole when its window comes back; an Audio Unit window can be sized where the host
    gives it no corner to pull; program names fit in the browser.

![Photo panel, LCD green, keyboard section](docs/fork/photo_lcd_green.jpg)
![Preferences page](docs/fork/preferences.jpg)
![Keyboard section, the ribbon held](docs/fork/keyboard_ribbon.jpg)
![Modern dark, OLED white](docs/fork/modern_dark_oled_white.jpg)
![Honeybee, OLED amber](docs/fork/honeybee_oled_amber.jpg)
![Redline, OLED red](docs/fork/redline_oled_red.jpg)
![Light](docs/fork/light.jpg)

No firmware is in this repository, as upstream: bring your own. The builds are the author's steps below, plus
`tools/build_clap.bat`, `mac/build_vst3.sh` and `mac/build_clap.sh`.

## The emulator

A hardware-level emulator of the **Oberheim OB-12** (Viscount, 2000), a virtual analog synthesizer.
Its two Fujitsu MB90611A (F2MC-16LX) CPUs run the original Master and Slave firmware, and its
five TI TMS57070 DSPs run the original DSP programs. The synth engine is not re-implemented:
the sound comes from the machine's own code.

**Bring your own firmware.** This repository holds no firmware, no ROM-derived data and no
manual artwork. The decoder in `tools/` turns the official OB-12 SysEx update files (`.mid`)
into the images the emulator loads, in `rom/`, which git ignores.

**Ready to play:** the [releases](https://github.com/Tuth/ob12-emu/releases) hold a VST3 bundle
for Windows x64 with the firmware included. The firmware is decoded from the community archive at
https://ob12.clearalgo.com/ and remains copyright Viscount International. It is included for
personal and archival use, not for commercial redistribution. The release binary is built from
the tagged source: rebuilt with the build order below, its code is byte for byte the same, and
only the link timestamps differ.

## Status

- The whole instrument on one thread at about 0.2 of a core, bit identical from run to run.
- Master: the RTOS boots, the LCD (T6963C) works, presets load, and panel data and MIDI reach the Slave.
- Slave: it allocates 12 voices, 3 per DSP, loads the DSP programs and runs the summing bus to the outputs.
- A standalone player with a front panel (Direct2D) and a VST3 instrument (Windows x64).
- For macOS (Apple Silicon and Intel): an Audio Unit instrument and a standalone app, with one
  `.pkg` installer for both.
- A VST3 instrument for macOS (Apple Silicon and Intel).
- Known open question: at maximum Resonance the level rises more than a real unit's recording
  suggests. The firmware drives the filter, so the gap lies in undocumented DSP behaviour or the
  analog output stage. See `docs/HARDWARE.md`.

## The TMS57070 core

`src/tms57070` is this project's own core. It has a flat integer design, and a translated path
runs the jump-free OB-12 programs as straight-line code (`tools/gen_fast.py`, generated into
`build/`).

Instruction behaviour was learned from the public reverse engineering at
[Prehistoricman/TMS57070](https://github.com/Prehistoricman/TMS57070). The test
`tools/tms_harness/core_compare.cpp` checks this core against that emulator: 5.12M steps
identical on all five programs. That emulator has no licence, so none of its code is here.
The comparison tools build only against a local copy you supply (`tools/build_compare.bat <folder>`).

## Building (Windows)

Needs Visual Studio 2022 Build Tools with clang-cl and Python 3. The VST3 build also needs the
Steinberg VST3 SDK, set in `OB12_VST3SDK`. The batch files hold the author's paths, so adjust them.
The CLAP build (`tools/build_clap.bat`, after the same two) needs the CLAP headers
(github.com/free-audio/clap, MIT), set in `OB12_CLAPSDK`. It writes `OB12.clap`, one file; the `rom`
folder goes beside it.

1. Decode the firmware:
   `python tools/ob12_sysex.py <folder with the update .mid files>/*.mid -o rom`
2. Carve the DSP programs:
   `python tools/ob12_carve.py rom/12dsp111-DSP-v1.11-FINAL.bin -o rom/dsp`
3. Build in this order: `tools/build_master.bat`, `tools/build_engine.bat`, `tools/build_vst3.bat`.

## Building (macOS): Audio Unit, app and installer

`mac/` holds an Audio Unit v2 instrument (aumu `Ob12`, maker `Tuth`) written against AudioToolbox
alone, a standalone app (`OB-12.app`: Core Audio out at the device's rate, Core MIDI in from every
source or one, an output limiter at -0.1 dBFS), the panel drawn with Core Graphics for both, and a
script that builds them universal (arm64 + x86_64) with one `.pkg` installer. It needs only the
Command Line Tools (`xcode-select --install`).

The panel adds, under the art: a magnifier (x1.5 to x2.5, 3 to 5 cm on screen), the LCD in a
window of its own, previous / next program (a detent of the data dial), and a program browser:
the 256 programs on a grid, names read from the flash (`Engine::read_flash`), the one in use read
off the LCD; a click or the arrow keys load a program by typing its number on the keypad of the
PLAY PROGRAM page (BANK first for the other bank), and the search finds close names too.

    bash mac/build_au.sh <rom folder> [--install] [--no-pkg]

The script carves the DSP programs and generates `tms_fast.inc` itself, puts the firmware in the
bundle's `Contents/Resources/rom`, signs ad hoc (or with `OB12_SIGN` / `OB12_INSTALLER_SIGN`),
runs `auval` with `--install` (and copies the app to `/Applications`), and writes
`build/mac/OB12-AU-<version>.pkg`, which installs the component to
`/Library/Audio/Plug-Ins/Components` and the app to `/Applications`. The unit's flash and the panel settings live in
`~/Library/Application Support/OB12`. The engine's few system calls are in `src/platform.h`.

The VST3 for macOS is `src/ob12_vst3.cpp` with the same Cocoa panel, universal as well. It needs
the Steinberg VST3 SDK, as on Windows:

    OB12_VST3SDK=<vst3sdk folder> bash mac/build_vst3.sh <rom folder> [--install]

It writes `build/mac-vst3/OB12.vst3`, signed like the component; `--install` copies it to
`~/Library/Audio/Plug-Ins/VST3`. It shares the Audio Unit's folder in Application Support.

`STATE.json` lists every gate and its pass condition. `docs/HARDWARE.md` is the full research log.

## Third-party code

- `src/f2mc16`: the F2MC-16 CPU core from MAME, BSD-3-Clause, by R. Belmont, with OB-12
  additions (marked). `src/shim` holds minimal stand-ins so it builds outside MAME.
- `src/t6963_cgrom.h`: 5x7 glyphs from Adafruit-GFX-Library `glcdfont.c`, BSD licence,
  Copyright (c) 2012 Adafruit Industries.

## Licence

GPL-3.0, see `LICENSE`. The third-party parts above keep their own licences.

Oberheim is a trademark of its owner. This project is not affiliated with Oberheim or Viscount.
