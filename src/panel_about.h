// What the preferences page says about the build and who made it, shared by the panels of every platform.
#pragma once

constexpr const char* panel_version = "0.10.0+fork.1";  // the release this is built on, and this fork's count

struct PanelCredit {
    const char* who;
    const char* what;
};

constexpr PanelCredit panel_credits[] = {
    {"Tuth", "The emulator: both CPUs and the five DSPs running the original firmware, the engine, the Windows VST3 and its panel. github.com/Tuth/ob12-emu"},
    {"olivierfloury-eng", "macOS: the Audio Unit and its installer, the Cocoa panel, the magnifier and the LCD window."},
    {"dougiebz", "macOS VST3; display, lamp and panel colours; photo skin; preferences page; keyboard section; file checks; running while the host is idle."},
    {"R. Belmont", "The F2MC-16 CPU core, from MAME (BSD-3-Clause)."},
    {"Adafruit Industries", "The 5x7 display glyphs, from the Adafruit GFX Library (BSD)."},
    {"Viscount International", "The OB-12's firmware, which this program runs and which is no part of its source. Copyright of its owner."},
    {"Licence", "GPL-3.0; the third-party parts keep their own. Not affiliated with Viscount or with the owners of the Oberheim name."},
};
