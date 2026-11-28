// The colours of the display and the lamps, shared by the panels of every platform.
// 0 is the unit as built: the blue-white LCD with blue-violet dots and red lamps. The others are an
// OLED module fitted in its place, lit dots on black, with the lamps in the same colour. The last is
// a yellow-green backlit LCD with dark dots, as many units of the time had, with the unit's red lamps. A user
// setting from the panel menu (display_skin.txt in the user folder), not something the firmware knows.
#pragma once

struct PanelSkin {
    const char* name;
    float gap[3], off[3], on[3];           // the display: between dots, an unlit dot, a lit dot; R G B, 0-255
    float glow[3], lamp[3], shine[3];      // a lit lamp: its halo, its body, its highlight; R G B, 0-1
};

constexpr PanelSkin panel_skins[] = {
    {"Original", {0xea, 0xec, 0xfa}, {0xdc, 0xdf, 0xf4}, {0x48, 0x46, 0xc0}, {1.f, 0.15f, 0.08f}, {1.f, 0.16f, 0.1f}, {1.f, 0.75f, 0.6f}},
    {"OLED green", {0x00, 0x00, 0x00}, {0x03, 0x0a, 0x05}, {0x2e, 0xf0, 0x62}, {0.1f, 1.f, 0.3f}, {0.18f, 0.94f, 0.38f}, {0.72f, 1.f, 0.8f}},
    {"OLED amber", {0x00, 0x00, 0x00}, {0x0b, 0x07, 0x02}, {0xff, 0xae, 0x1c}, {1.f, 0.62f, 0.05f}, {1.f, 0.68f, 0.11f}, {1.f, 0.9f, 0.66f}},
    {"OLED red", {0x00, 0x00, 0x00}, {0x0b, 0x03, 0x02}, {0xff, 0x34, 0x24}, {1.f, 0.15f, 0.08f}, {1.f, 0.16f, 0.1f}, {1.f, 0.75f, 0.6f}},
    {"OLED white", {0x00, 0x00, 0x00}, {0x07, 0x08, 0x0a}, {0xf2, 0xf5, 0xff}, {0.85f, 0.9f, 1.f}, {0.95f, 0.96f, 1.f}, {1.f, 1.f, 1.f}},
    {"LCD green", {0xa3, 0xd3, 0x6b}, {0x95, 0xc2, 0x63}, {0x16, 0x24, 0x18}, {1.f, 0.15f, 0.08f}, {1.f, 0.16f, 0.1f}, {1.f, 0.75f, 0.6f}},
};
constexpr int panel_skin_count = sizeof panel_skins / sizeof panel_skins[0];
constexpr int panel_skin_first = 5;  // the display a panel never set up opens with: the green LCD

// The colours of the panel itself: its paint and its print, A R G B. 0 is the unit, royal blue with
// cream print. lift is added to the greys of the knobs, caps and keys, which are near black on the
// unit and would sink into a dark panel. Also a user setting (panel_colours.txt), separate from the
// display's.
struct PanelColours {
    const char* name;
    unsigned panel, print;
    int lift;
};

constexpr PanelColours panel_colour_sets[] = {
    {"Original", 0xff2251b0, 0xffece5c6, 0},
    {"Modern dark", 0xff1b1c1f, 0xffe2e4e8, 0x2c},
    {"Light", 0xfff0f0ec, 0xff1d1e21, 0},
    {"Honeybee", 0xff0e0e10, 0xfff6c416, 0x2c},
    {"Redline", 0xff0c0c0e, 0xffc94a42, 0x2c},  // a soft red: the full lamp red glared as print
};
constexpr int panel_colour_count = sizeof panel_colour_sets / sizeof panel_colour_sets[0];
