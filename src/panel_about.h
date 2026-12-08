// What the preferences page says about the build and who made it, shared by the panels of every platform.
#pragma once

constexpr const char* panel_version = "0.10.0+fork.1";  // the release this is built on, and this fork's count

struct PanelCredit {
    const char* who;
    const char* link;  // shown and opened as https://<link>; empty: none
    const char* what;
};

constexpr PanelCredit panel_credits[] = {
    {"Tuth", "github.com/Tuth", "The emulator: both CPUs and the five DSPs running the original firmware, the engine, the Windows VST3 and its panel."},
    {"dougiebz", "github.com/dougiebz", "CLAP; macOS VST3; panel, display and lamp colors; photo skin; preferences page; keyboard section with wheels, ribbon and keys."},
    {"", "", "Project state; tap tempo; follow host tempo; all MIDI channels; file checks; idle-host fix; macOS redraw, sizing grip and browser banks."},
    {"hjprod", "github.com/hjprod", "macOS: the Audio Unit, the standalone app and their installer, the Cocoa panel, the magnifier, the LCD window and the program browser."},
    {"R. Belmont", "github.com/mamedev/mame", "The F2MC-16 CPU core, from MAME (BSD-3-Clause)."},
    {"Adafruit Industries", "github.com/adafruit/Adafruit-GFX-Library", "The 5x7 display glyphs, from the Adafruit GFX Library (BSD)."},
    {"License", "github.com/Tuth/ob12-emu", "GPL-3.0; the third-party parts keep their own. Not affiliated with Viscount or with the owners of the Oberheim name."},
    {"Viscount International", "", "The OB-12's firmware, which this program runs and which is no part of its source. Copyright of its owner."},
};
