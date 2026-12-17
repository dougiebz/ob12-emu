// The front panel for macOS: the same vector art, controls, LCD and lamps as panel_view.cpp, drawn
// with Core Graphics in an NSView, the Audio Unit's Cocoa view factory, and panel_view.h's PanelView
// for the VST3 editor. The art handling (loading, recolouring, finding the moving parts) is
// panel_view.cpp's, kept line for line; only the drawing and the window plumbing differ.
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#if __has_include(<AudioToolbox/AUCocoaUIView.h>)
#import <AudioToolbox/AUCocoaUIView.h>
#else
#import <AudioUnit/AUCocoaUIView.h>
#endif
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "ob12_engine.h"
#include "panel_controls.h"
#include "panel_about.h"
#include "panel_skins.h"
#include "panel_view.h"
#include "ob12_mac.h"

#ifndef OB12_VIEW_FACTORY
#define OB12_VIEW_FACTORY OB12_AUViewFactory_0A00
#endif
#ifndef OB12_PANEL_CLASS
#define OB12_PANEL_CLASS OB12_PanelView_0A00
#endif
#ifndef OB12_LCD_CLASS
#define OB12_LCD_CLASS OB12_LCDView_0A00
#endif
#ifndef OB12_BROWSER_CLASS
#define OB12_BROWSER_CLASS OB12_BrowserView_0A00
#endif

namespace {

struct Run {
    uint32_t argb;
    uint32_t art_argb = 0;  // as the art file has it: recolour() starts from this
    uint8_t mode;  // 1 fill (no antialias), 2 fill even-odd, 3 stroke, 4 push clip, 5 pop clip
    float width;
    std::vector<uint8_t> kinds;
    std::vector<float> points;
    CGPathRef path = nullptr;
    CGRect bounds = CGRectNull;  // art units, with the stroke: lets the magnifier skip what it does not show
    bool moving = false;
};

struct Moving {
    std::vector<int> runs;
    float cx = 0, cy = 0, rest = 0, travel = 0, lo = -135, hi = 135, radius = 0;
    float bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool found = false;
};

const int scale_percents[] = {50, 67, 75, 100, 125, 150, 200};
// The panel's paint and print are panel_colour_sets[0] on the unit; see panel_now() below.
const int min_width = 600;

void set_fill(CGContextRef c, uint32_t argb, float alpha = 1) {
    CGContextSetRGBFillColor(c, ((argb >> 16) & 255) / 255.f, ((argb >> 8) & 255) / 255.f, (argb & 255) / 255.f, (argb >> 24) / 255.f * alpha);
}
void set_stroke(CGContextRef c, uint32_t argb) {
    CGContextSetRGBStrokeColor(c, ((argb >> 16) & 255) / 255.f, ((argb >> 8) & 255) / 255.f, (argb & 255) / 255.f, (argb >> 24) / 255.f);
}

std::atomic<int> gain_db{-1};
std::string gain_file() { return ob12mac::support_folder(true) + "/output_gain.txt"; }
int read_gain() {
    int db = 0;
    if (FILE* f = fopen(gain_file().c_str(), "r")) { if (fscanf(f, "%d", &db) != 1) db = 0; fclose(f); }
    return std::max(0, std::min(24, db));
}
// Follow the host's tempo, kept as the gain is: 0 or 1.
std::atomic<int> host_clock_on{-1};  // -1: not read yet
std::string host_clock_file() { return ob12mac::support_folder(true) + "/host_clock.txt"; }
bool current_host_clock() {
    int on = host_clock_on.load();
    if (on < 0) {
        on = 0;
        if (FILE* f = fopen(host_clock_file().c_str(), "r")) { if (fscanf(f, "%d", &on) != 1) on = 0; fclose(f); }
        host_clock_on = on = on != 0;
    }
    return on != 0;
}
// Every MIDI channel plays the unit, kept the same way: 0 or 1, 1 with no file.
std::atomic<int> all_channels_on{-1};  // -1: not read yet
std::string all_channels_file() { return ob12mac::support_folder(true) + "/all_channels.txt"; }
bool current_all_channels() {
    int on = all_channels_on.load();
    if (on < 0) {
        on = 1;
        if (FILE* f = fopen(all_channels_file().c_str(), "r")) { if (fscanf(f, "%d", &on) != 1) on = 1; fclose(f); }
        all_channels_on = on = on != 0;
    }
    return on != 0;
}
void write_all_channels(bool on) {
    all_channels_on = on;
    if (FILE* f = fopen(all_channels_file().c_str(), "w")) { fprintf(f, "%d\n", (int)on); fclose(f); }
}
void write_host_clock(bool on) {
    host_clock_on = on;
    if (FILE* f = fopen(host_clock_file().c_str(), "w")) { fprintf(f, "%d\n", (int)on); fclose(f); }
}
void write_gain(int db) {
    gain_db = db;
    if (FILE* f = fopen(gain_file().c_str(), "w")) { fprintf(f, "%d\n", db); fclose(f); }
}

// The display and lamp colours the user chose: an index in panel_skins, kept as the gain is.
std::atomic<int> skin_index{-1};
std::string skin_file() { return ob12mac::support_folder(true) + "/display_skin.txt"; }
int current_skin() {
    int i = skin_index.load();
    if (i < 0) {
        i = panel_skin_first;
        if (FILE* f = fopen(skin_file().c_str(), "r")) { if (fscanf(f, "%d", &i) != 1) i = panel_skin_first; fclose(f); }
        if (i < 0 || i >= panel_skin_count) i = 0;
        skin_index = i;
    }
    return i;
}
void write_skin(int i) {
    skin_index = i;
    if (FILE* f = fopen(skin_file().c_str(), "w")) { fprintf(f, "%d\n", i); fclose(f); }
}

// The panel's own colours, chosen and kept the same way.
std::atomic<bool> photo_available{false};  // the photo skin's images are there (set when a panel is made)
std::atomic<int> colours_index{-1};
std::string colours_file() { return ob12mac::support_folder(true) + "/panel_colours.txt"; }
int current_colours() {
    int i = colours_index.load();
    if (i < 0) {
        const int first = photo_available ? panel_colour_count : 0;  // never chosen: the photo skin, where its images are
        i = first;
        if (FILE* f = fopen(colours_file().c_str(), "r")) { if (fscanf(f, "%d", &i) != 1) i = first; fclose(f); }
        if (i < 0 || i > panel_colour_count) i = 0;  // panel_colour_count itself: the photo skin
        colours_index = i;
    }
    return i;
}
void write_colours(int i) {
    colours_index = i;
    if (FILE* f = fopen(colours_file().c_str(), "w")) { fprintf(f, "%d\n", i); fclose(f); }
}
// The photo skin: images in a folder named skin beside the rom folder, or in the user's
// ~/Library/Application Support/OB12 (surface.png, knob.png, slider_cap.png, key.png,
// data_wheel.png; optional key_white.png, key_white_down.png, key_black.png, key_black_down.png,
// and with those key_white_mid.png, key_black_mid.png).
// The panel offers it only when they are there; it keeps the unit's own colours for the print,
// which stays the vector art.
bool photo_on() { return photo_available && current_colours() == panel_colour_count; }
// The keyboard section: the part of the unit below the panel, with the two wheels, the ribbon and
// the 49 keys. Shown unless the user turns it off (keyboard_section.txt). bottom_h is its height in
// frame units, under the panel's 687.
constexpr float bottom_h = 440;
std::atomic<int> bottom_index{-1};
std::string bottom_file() { return ob12mac::support_folder(true) + "/keyboard_section.txt"; }
bool bottom_on() {
    int i = bottom_index.load();
    if (i < 0) {
        i = 1;  // never chosen: shown
        if (FILE* f = fopen(bottom_file().c_str(), "r")) { if (fscanf(f, "%d", &i) != 1) i = 1; fclose(f); }
        i = i ? 1 : 0;
        bottom_index = i;
    }
    return i != 0;
}
void write_bottom(bool on) {
    bottom_index = on ? 1 : 0;
    if (FILE* f = fopen(bottom_file().c_str(), "w")) { fprintf(f, "%d\n", on ? 1 : 0); fclose(f); }
}
float tall() { return bottom_on() ? 1 + bottom_h / panel_frame_h : 1; }  // the view's height in panels

const PanelColours& panel_now() { return panel_colour_sets[current_colours() < panel_colour_count ? current_colours() : 0]; }

std::string width_file() { return ob12mac::support_folder(true) + "/editor_width.txt"; }
int load_width() {
    int width = PanelView::base_width;
    if (FILE* f = fopen(width_file().c_str(), "r")) { if (fscanf(f, "%d", &width) != 1) width = PanelView::base_width; fclose(f); }
    return std::clamp(width, min_width, 6000);
}
void save_width(int width) {
    if (FILE* f = fopen(width_file().c_str(), "w")) { fprintf(f, "%d\n", width); fclose(f); }
}

// The magnifier: on or off, its zoom and its diameter on the screen in millimetres. Per user.
const int strip_height = 30;  // the bar under the panel that holds the magnifier's button
const float loupe_zooms[3] = {1.5f, 2.f, 2.5f}, loupe_sizes[4] = {30, 35, 40, 50};
struct LoupeSettings { bool on = false; float zoom = 2.5f, mm = 35; };
std::string loupe_file() { return ob12mac::support_folder(true) + "/magnifier.txt"; }
LoupeSettings load_loupe() {
    LoupeSettings l;
    if (FILE* f = fopen(loupe_file().c_str(), "r")) {
        int on = 0; float zoom = 0, mm = 0;
        if (fscanf(f, "%d %f %f", &on, &zoom, &mm) == 3) {
            l.on = on != 0;
            if (zoom >= 1.5f && zoom <= 2.5f) l.zoom = zoom;  // a 3x or 4x saved earlier comes back as 2.5x
            else if (zoom > 2.5f) l.zoom = 2.5f;
            if (mm >= 30 && mm <= 50) l.mm = mm;
            else if (mm > 50) l.mm = 50;
        }
        fclose(f);
    }
    return l;
}
std::string lcd_window_file() { return ob12mac::support_folder(true) + "/lcd_window.txt"; }
bool load_lcd_window() {
    int on = 0;
    if (FILE* f = fopen(lcd_window_file().c_str(), "r")) { if (fscanf(f, "%d", &on) != 1) on = 0; fclose(f); }
    return on != 0;
}
void save_lcd_window(bool on) {
    if (FILE* f = fopen(lcd_window_file().c_str(), "w")) { fprintf(f, "%d\n", on ? 1 : 0); fclose(f); }
}
void save_loupe(const LoupeSettings& l) {
    if (FILE* f = fopen(loupe_file().c_str(), "w")) { fprintf(f, "%d %.2f %.1f\n", l.on ? 1 : 0, l.zoom, l.mm); fclose(f); }
}

// Draw an image or layer made in y-up space into the flipped view so it stands upright.
void draw_upright_image(CGContextRef c, CGImageRef image, CGRect r) {
    CGContextSaveGState(c);
    CGContextTranslateCTM(c, r.origin.x, r.origin.y + r.size.height);
    CGContextScaleCTM(c, 1, -1);
    CGContextDrawImage(c, CGRectMake(0, 0, r.size.width, r.size.height), image);
    CGContextRestoreGState(c);
}

// The same with an opacity: a key between its two pictures.
void draw_image_in(CGContextRef c, CGImageRef image, CGRect r, float alpha) {
    CGContextSaveGState(c);
    CGContextSetAlpha(c, alpha);
    draw_upright_image(c, image, r);
    CGContextRestoreGState(c);
}

// An image centred on a point of the flipped view, turned clockwise by angle_deg.
void draw_sprite(CGContextRef c, CGImageRef image, float cx, float cy, float w, float h, float angle_deg) {
    CGContextSaveGState(c);
    CGContextTranslateCTM(c, cx, cy);
    if (angle_deg != 0) CGContextRotateCTM(c, angle_deg * (float)M_PI / 180);
    CGContextScaleCTM(c, 1, -1);
    CGContextDrawImage(c, CGRectMake(-w / 2, -h / 2, w, h), image);
    CGContextRestoreGState(c);
}

// A PNG of the photo skin (null: not there).
CGImageRef load_png(const std::string& path) {
    id rep = [NSImageRep imageRepWithContentsOfFile:[NSString stringWithUTF8String:path.c_str()]];
    if (![rep isKindOfClass:[NSBitmapImageRep class]]) return nullptr;
    CGImageRef image = [(NSBitmapImageRep*)rep CGImage];
    return image ? CGImageRetain(image) : nullptr;
}

void fill_round(CGContextRef c, CGRect r, float radius) {
    radius = std::max(0.f, std::min(radius, (float)std::min(r.size.width, r.size.height) / 2));
    CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, nullptr);
    CGContextAddPath(c, path);
    CGContextFillPath(c);
    CGPathRelease(path);
}
void stroke_round(CGContextRef c, CGRect r, float radius) {
    radius = std::max(0.f, std::min(radius, (float)std::min(r.size.width, r.size.height) / 2));
    CGPathRef path = CGPathCreateWithRoundedRect(r, radius, radius, nullptr);
    CGContextAddPath(c, path);
    CGContextStrokePath(c);
    CGPathRelease(path);
}

// Text into a Core Graphics context whose y runs down, while this lives.
struct TextScope {
    explicit TextScope(CGContextRef c) {
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithCGContext:c flipped:YES]];
    }
    ~TextScope() { [NSGraphicsContext restoreGraphicsState]; }
};
NSColor* ns_colour(uint32_t argb) {
    return [NSColor colorWithSRGBRed:((argb >> 16) & 255) / 255.0 green:((argb >> 8) & 255) / 255.0 blue:(argb & 255) / 255.0 alpha:(argb >> 24) / 255.0];
}
NSFont* bold_font(float size, bool narrow) {
    NSFont* font = narrow ? [NSFont fontWithName:@"ArialNarrow-Bold" size:size] : nil;
    return font ?: [NSFont fontWithName:@"Arial-BoldMT" size:size] ?: [NSFont boldSystemFontOfSize:size];
}
void text_centred(NSFont* font, NSColor* colour, NSString* str, float cx, float cy) {
    NSDictionary* attrs = @{NSFontAttributeName: font, NSForegroundColorAttributeName: colour};
    NSSize size = [str sizeWithAttributes:attrs];
    [str drawAtPoint:NSMakePoint(cx - size.width / 2, cy - size.height / 2) withAttributes:attrs];
}
void text_from(NSFont* font, NSColor* colour, NSString* str, float x, float y) {
    [str drawAtPoint:NSMakePoint(x, y) withAttributes:@{NSFontAttributeName: font, NSForegroundColorAttributeName: colour}];
}

}  // namespace

// The art and its state: panel_view.cpp's Impl without Direct2D.
struct PanelArt {
    Engine& engine;
    std::vector<Run> runs;
    float art_w = 472, art_h = 126;
    int width = 0, height = 0;  // points
    int pot_value[sizeof panel_pots / sizeof panel_pots[0]];
    Moving moving[sizeof panel_pots / sizeof panel_pots[0]];
    Moving dial;
    float dial_angle = 0;
    int drag_pot = -1, drag_start_y = 0, drag_start_value = 0, down_key = -1;
    bool drag_dial = false;
    float dial_grab = 0, dial_rest = 0;
    uint8_t lcd_bits[30 * 64];
    uint8_t lcd_shown[30 * 64] = {};
    bool lcd_valid = false;
    bool lcd_have = false;  // lcd_shown holds a real frame (the magnifier draws from it)
    bool lcd_pending = false;  // lcd_shown changed since the LCD bitmap was made
    uint8_t leds_shown[16] = {};
    // The photo skin's images, loaded when it is first chosen.
    std::string skin_folder;
    CGImageRef photo_surface = nullptr, photo_knob = nullptr, photo_cap = nullptr, photo_key = nullptr, photo_wheel = nullptr;
    CGImageRef photo_kb[4] = {};  // optional: white and black keys, at rest and pressed
    CGImageRef photo_kb_mid[2] = {};  // optional with them: white and black keys half way down
    bool photo_loaded = false;
    bool kb_loaded = false;  // the key pictures were looked for
    CGImageRef photo_maker = nullptr;  // optional maker.png: the author's nameplate, a mask filled with the print color
    bool maker_tried = false;
    // More pictures of a key, so that neighbours differ: key_white_2.png, key_white_down_2.png ... up to
    // _4, in the order at rest, down, (black) at rest, down, (white) half way, (black) half way.
    CGImageRef photo_kb_more[3][6] = {};
    int kb_whites = 1, kb_blacks = 1;  // how many pictures of a white key and of a black key there are
    bool photo_shown = false;  // the art layer was made for the photo skin
    bool photo_state = false, bottom_shown = false;  // the settings the view was last laid out for
    bool prefs_shown = false;  // and whether the preferences page was open

    // Asked by the clock, so that only what changed is redrawn.
    bool poll_lcd() {
        if (!engine.lcd(lcd_bits)) return false;
        if (lcd_have && memcmp(lcd_bits, lcd_shown, sizeof lcd_bits) == 0) return false;
        memcpy(lcd_shown, lcd_bits, sizeof lcd_bits);
        lcd_have = lcd_pending = true;
        return true;
    }
    // The lamps that changed, as an area in view units (null: none). A blinking tempo lamp
    // redrew the whole panel at each blink.
    CGRect poll_leds() {
        uint8_t now[16];
        engine.leds(now);
        if (memcmp(now, leds_shown, sizeof now) == 0) return CGRectNull;
        float s = sx();
        CGRect area = CGRectNull;
        for (const PanelLed& led : panel_leds) {
            if ((now[led.latch] >> led.bit & 1) == (leds_shown[led.latch] >> led.bit & 1)) continue;
            float r = (led.lamp ? 5.6f : 3.1f) * 1.6f * s + 3;
            float lx = led.x, ly = led.y;
            spot(lx, ly);
            area = CGRectUnion(area, CGRectMake(left() + lx * s - r, ly * s - r, 2 * r, 2 * r));
        }
        memcpy(leds_shown, now, sizeof now);
        return area;
    }
    CGImageRef lcd_image = nullptr;
    int lcd_w = 0, lcd_h = 0;
    int lcd_skin = 0;  // the colours the image was made in
    CGLayerRef art_layer = nullptr;
    float art_backing = 0;

    explicit PanelArt(Engine& e) : engine(e) {
        for (int& v : pot_value) v = 0x80;
        memset(lcd_bits, 0, sizeof lcd_bits);
    }
    ~PanelArt() {
        for (auto& r : runs) if (r.path) CGPathRelease(r.path);
        if (lcd_image) CGImageRelease(lcd_image);
        if (art_layer) CGLayerRelease(art_layer);
        forget_zoom_layer();
        for (CGImageRef image : {photo_surface, photo_knob, photo_cap, photo_key, photo_wheel, photo_kb[0], photo_kb[1], photo_kb[2], photo_kb[3], photo_kb_mid[0], photo_kb_mid[1]})
            if (image) CGImageRelease(image);
        for (auto& row : photo_kb_more) for (CGImageRef image : row) if (image) CGImageRelease(image);
        if (photo_maker) CGImageRelease(photo_maker);
    }

    void load(const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        std::vector<char> data((std::istreambuf_iterator<char>(f)), {});
        if (data.size() < 16 || memcmp(data.data(), "OB12", 4)) return;
        // Every read is checked against the end: a short or damaged file leaves no art, not a crash.
        const char* p = data.data() + 4;
        const char* end = data.data() + data.size();
        bool ok = true;
        auto take = [&](void* out, size_t n) {
            if (!ok || (size_t)(end - p) < n) { ok = false; memset(out, 0, n); return; }
            memcpy(out, p, n);
            p += n;
        };
        auto u8 = [&]() { uint8_t v; take(&v, 1); return v; };
        auto u32 = [&]() { uint32_t v; take(&v, 4); return v; };
        auto f32 = [&]() { float v; take(&v, 4); return v; };
        uint32_t count = u32();
        art_w = f32();
        art_h = f32();
        if (!ok || count > (size_t)(end - p) / 13) { runs.clear(); return; }  // 13: the smallest run
        runs.resize(count);
        for (auto& r : runs) {
            r.argb = u32();
            r.mode = u8();
            r.width = f32();
            uint32_t commands = u32();
            if (!ok || commands > (size_t)(end - p)) { ok = false; break; }
            r.kinds.reserve(commands);
            for (uint32_t i = 0; i < commands && ok; i++) {
                uint8_t kind = u8();
                r.kinds.push_back(kind);
                int n = kind == 2 ? 3 : kind == 3 ? 0 : 1;
                for (int j = 0; j < n * 2; j++) r.points.push_back(f32());
            }
            if (!ok) break;
        }
        if (!ok) { runs.clear(); return; }
        fix_art();
        for (Run& r : runs) r.art_argb = r.argb;
    }

    int colours_shown = 0;  // the panel colours the runs are in
    void recolour() {
        const float k = art_w / panel_frame_w;
        colours_shown = current_colours();
        const int lift = panel_now().lift;
        for (Run& r : runs) {
            r.argb = r.art_argb;
            if (r.mode >= 4 || r.points.empty()) continue;
            int cr = (r.argb >> 16) & 255, cg = (r.argb >> 8) & 255, cb = r.argb & 255;
            if (std::abs(cr - cg) > 12 || std::abs(cg - cb) > 12) continue;
            int v = (cr + cg + cb) / 3;
            float x0, y0, x1, y1;
            box(r, x0, y0, x1, y1);
            float w = (x1 - x0) / k, h = (y1 - y0) / k;
            int figures = (int)std::count(r.kinds.begin(), r.kinds.end(), (uint8_t)0);
            uint32_t a = r.argb & 0xff000000;
            if (r.argb == 0xff6d6e71 && r.mode == 2) { r.argb = a | 0xd6d6d4; continue; }
            if (r.argb == 0xffbcbec0 && r.mode == 2 && w < 30 && r.moving) { r.argb = a | 0xd6d6d4; continue; }
            if (v > 0xf0 && figures == 1 && w < 1 && h > 40) { r.argb = a | 0x0c0c0e; continue; }
            if (v > 0xf0) { r.argb = a | 0xdcdcd8; continue; }
            if (v < 0x40 && r.mode == 1 && !r.moving && w < 8 && h < 3) { r.argb = a | (panel_now().print & 0xffffff); continue; }
            if (v < 0x40 && r.mode != 1) {
                if (r.mode == 3 && figures >= 60) { int g = 0x3a + lift; r.argb = a | (uint32_t)(g << 16 | g << 8 | (g + 2)); continue; }
                bool plain_block = r.mode != 3 && r.kinds.size() <= 6 && (w > 40 || h > 40);
                r.argb = plain_block ? (a | 0x0c0c0e) : (a | (panel_now().print & 0xffffff));
                continue;
            }
            int d = 0x12 + std::max(0, v - 0x30) * 30 / 100;
            if (d > 0x58) d = 0x58;
            d += lift;
            r.argb = a | (uint32_t)(d << 16 | d << 8 | d);
        }
    }

    void fix_art() {
        const float k = art_w / panel_frame_w;
        auto outside = [&](float x, float y) { return x < 0 || y < 0 || x > art_w || y > art_h; };
        for (Run& r : runs) {
            if (r.mode != 3) continue;
            std::vector<uint8_t> kinds;
            std::vector<float> points;
            bool drop = false;
            size_t q = 0;
            for (uint8_t kind : r.kinds) {
                int n = kind == 2 ? 3 : kind == 3 ? 0 : 1;
                if (kind == 0) drop = outside(r.points[q], r.points[q + 1]);
                if (!drop) {
                    kinds.push_back(kind);
                    points.insert(points.end(), r.points.begin() + q, r.points.begin() + q + n * 2);
                }
                q += n * 2;
            }
            r.kinds.swap(kinds);
            r.points.swap(points);
        }
        for (Run& r : runs) {
            if (r.mode != 3 || r.width < 0.4f || r.points.size() < 2) continue;
            if (std::fabs(r.points[0] / k - 40.5f) > 0.5f || std::fabs(r.points[1] / k - 20.1f) > 0.5f) continue;
            r.kinds.push_back(0); r.points.push_back(40.5f * k); r.points.push_back(20.1f * k);
            r.kinds.push_back(1); r.points.push_back(186.1f * k); r.points.push_back(20.1f * k);
            break;
        }
    }

    void box(const Run& r, float& x0, float& y0, float& x1, float& y1) const {
        x0 = y0 = 1e9f; x1 = y1 = -1e9f;
        for (size_t i = 0; i + 1 < r.points.size(); i += 2) {
            x0 = std::min(x0, r.points[i]); x1 = std::max(x1, r.points[i]);
            y0 = std::min(y0, r.points[i + 1]); y1 = std::max(y1, r.points[i + 1]);
        }
    }

    void find_dial() {
        const float k = art_w / panel_frame_w;
        float sx = 0, sy = 0; int n = 0;
        for (const Run& run : runs) {
            if (run.mode != 1 || run.points.empty()) continue;
            float x0, y0, x1, y1;
            box(run, x0, y0, x1, y1);
            float w = (x1 - x0) / k, h = (y1 - y0) / k;
            if (w < 140 || w > 160 || h < 140 || h > 160) continue;
            if (std::fabs((x0 + x1) / 2 / k - 1757) > 40 || std::fabs((y0 + y1) / 2 / k - 383) > 40) continue;
            sx += (x0 + x1) / 2; sy += (y0 + y1) / 2; n++;
        }
        if (!n) return;
        dial.cx = sx / n; dial.cy = sy / n;
        for (int r = 0; r < (int)runs.size(); r++) {
            if (runs[r].mode != 4) continue;
            float x0, y0, x1, y1;
            box(runs[r], x0, y0, x1, y1);
            float w = (x1 - x0) / k;
            if (w < 28 || w > 55 || std::hypot((x0 + x1) / 2 - dial.cx, (y0 + y1) / 2 - dial.cy) > 45 * k) continue;
            int depth = 0;
            for (int q = r; q < (int)runs.size(); q++) {
                if (runs[q].mode == 4) depth++;
                if (runs[q].mode == 5) depth--;
                dial.runs.push_back(q);
                runs[q].moving = true;
                if (depth == 0) break;
            }
            dial.found = true;
            break;
        }
    }

    void find_moving() {
        const float k = art_w / panel_frame_w;
        int count = sizeof panel_pots / sizeof panel_pots[0];
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            Moving& m = moving[i];
            float px = p.x * k, py = p.y * k;
            int first = -1, last = -1;
            std::vector<int> picked;
            if (p.slider) {
                for (int r = 0; r < (int)runs.size(); r++) {
                    if (runs[r].mode >= 4 || runs[r].points.empty()) continue;
                    float x0, y0, x1, y1;
                    box(runs[r], x0, y0, x1, y1);
                    if (x0 >= px - 14 * k && x1 <= px + 14 * k && y0 >= py + 36 * k && y1 <= py + 92 * k) picked.push_back(r);
                }
                m.travel = 88 * k;
            } else {
                int body = -1;
                float best = 1e9f;
                for (int r = 0; r < (int)runs.size(); r++) {
                    const Run& run = runs[r];
                    if (run.mode != 2 || run.argb != 0xffbcbec0) continue;
                    float x0, y0, x1, y1;
                    box(run, x0, y0, x1, y1);
                    float w = (x1 - x0) / k, h = (y1 - y0) / k;
                    if (w < 40 || w > 60 || h < 30 || h > 60) continue;
                    float d = std::hypot((x0 + x1) / 2 - px, (y0 + y1) / 2 - py);
                    if (d < best) { best = d; body = r; m.cx = (x0 + x1) / 2; m.cy = (y0 + y1) / 2; }
                }
                if (body < 0 || best > 25 * k) {
                    body = -1; best = 1e9f;
                    for (int r = 0; r < (int)runs.size(); r++) {
                        const Run& run = runs[r];
                        int figures = (int)std::count(run.kinds.begin(), run.kinds.end(), (uint8_t)0);
                        if (run.mode != 3 || figures < 60 || figures > 72) continue;
                        float x0, y0, x1, y1;
                        box(run, x0, y0, x1, y1);
                        if ((y1 - y0) / k < 30 || (y1 - y0) / k > 42) continue;
                        float d = std::hypot((x0 + x1) / 2 - px, (y0 + y1) / 2 - py);
                        if (d < best) { best = d; body = r; m.cx = (x0 + x1) / 2; m.cy = (y0 + y1) / 2; }
                    }
                    if (body < 0 || best > 25 * k) continue;
                }
                float bx0, by0, bx1, by1;
                box(runs[body], bx0, by0, bx1, by1);
                float radius = (by1 - by0) / 2;
                m.radius = radius;
                double sx = 0, sy = 0;
                long sn = 0;
                for (int r = 0; r < (int)runs.size(); r++) {
                    const Run& run = runs[r];
                    if (r == body || run.mode >= 4 || run.points.empty()) continue;
                    int figures = (int)std::count(run.kinds.begin(), run.kinds.end(), (uint8_t)0);
                    if (figures > 8) continue;
                    bool inside = true;
                    for (size_t j = 0; j + 1 < run.points.size() && inside; j += 2)
                        if (std::hypot(run.points[j] - m.cx, run.points[j + 1] - m.cy) > radius * 1.02f) inside = false;
                    if (!inside) continue;
                    picked.push_back(r);
                    if (run.mode == 2 && run.argb == 0xff6d6e71) for (size_t j = 0; j + 1 < run.points.size(); j += 2) { sx += run.points[j] - m.cx; sy += run.points[j + 1] - m.cy; sn++; }
                }
                for (int r = 0; r < (int)runs.size(); r++) {
                    const Run& run = runs[r];
                    if (run.mode != 2 || run.argb != 0xff231f20 || run.points.empty()) continue;
                    float x0, y0, x1, y1;
                    box(run, x0, y0, x1, y1);
                    if ((x1 - x0) / k > 9 || (y1 - y0) / k > 9) continue;
                    float dx = (x0 + x1) / 2 - m.cx, dy = (y0 + y1) / 2 - m.cy, d = std::hypot(dx, dy);
                    if (d < radius * 1.1f || d > radius * 1.9f || dy <= 0) continue;
                    float a = atan2f(dx, -dy) * 180 / 3.14159265f;
                    if (a < -120) m.lo = std::max(m.lo == -135 ? -180.f : m.lo, a);
                    if (a > 120) m.hi = std::min(m.hi == 135 ? 180.f : m.hi, a);
                }
                if (m.lo <= -180 || m.hi >= 180) { m.lo = -135; m.hi = 135; }
                if (!sn) for (int r : picked) if (runs[r].mode == 2)
                    for (size_t j = 0; j + 1 < runs[r].points.size(); j += 2) { sx += runs[r].points[j] - m.cx; sy += runs[r].points[j + 1] - m.cy; sn++; }
                if (sn) m.rest = (float)(atan2(sx, -sy) * 180 / 3.14159265);
            }
            if (picked.empty()) continue;
            first = picked.front(); last = picked.back();
            for (int r : picked) { runs[r].moving = true; m.runs.push_back(r); }
            std::vector<int> open;
            for (int r = first; r <= last; r++) {
                if (runs[r].mode == 4) open.push_back(r);
                else if (runs[r].mode == 5 && !open.empty()) {
                    int push = open.back();
                    open.pop_back();
                    bool whole = true;
                    for (int q = push + 1; q < r; q++) if (!runs[q].moving && runs[q].mode < 4) whole = false;
                    if (!whole) continue;
                    runs[push].moving = runs[r].moving = true;
                    m.runs.push_back(push);
                    m.runs.push_back(r);
                }
            }
            std::sort(m.runs.begin(), m.runs.end());
            if (p.slider) {
                m.bx0 = m.by0 = 1e9f; m.bx1 = m.by1 = -1e9f;
                for (int r : picked) {
                    float x0, y0, x1, y1;
                    box(runs[r], x0, y0, x1, y1);
                    m.bx0 = std::min(m.bx0, x0); m.by0 = std::min(m.by0, y0); m.bx1 = std::max(m.bx1, x1); m.by1 = std::max(m.by1, y1);
                }
            }
            m.found = true;
        }
    }

    void build_paths() {
        for (auto& r : runs) {
            if (r.path || r.mode == 5) continue;
            CGMutablePathRef path = CGPathCreateMutable();
            const float* q = r.points.data();
            for (uint8_t kind : r.kinds) {
                switch (kind) {
                case 0: CGPathMoveToPoint(path, nullptr, q[0], q[1]); q += 2; break;
                case 1: CGPathAddLineToPoint(path, nullptr, q[0], q[1]); q += 2; break;
                case 2: CGPathAddCurveToPoint(path, nullptr, q[0], q[1], q[2], q[3], q[4], q[5]); q += 6; break;
                case 3: CGPathCloseSubpath(path); break;
                }
            }
            r.path = path;
            r.bounds = CGRectInset(CGPathGetBoundingBox(path), -r.width - 1, -r.width - 1);
        }
    }

    // One run in the current transform. Clips nest as saved graphics states.
    static void draw_run(CGContextRef c, const Run& run, int& depth) {
        if (run.mode == 4) {
            CGContextSaveGState(c);
            depth++;
            if (run.path && !CGPathIsEmpty(run.path)) { CGContextAddPath(c, run.path); CGContextClip(c); }
            return;
        }
        if (run.mode == 5) {
            if (depth) { CGContextRestoreGState(c); depth--; }
            return;
        }
        if (!run.path || CGPathIsEmpty(run.path)) return;
        CGContextAddPath(c, run.path);
        if (run.mode == 3) {
            set_stroke(c, run.argb);
            CGContextSetLineWidth(c, run.width);
            CGContextStrokePath(c);
        } else if (run.mode == 2) {
            set_fill(c, run.argb);
            CGContextEOFillPath(c);
        } else {
            // A gradient band is drawn without antialiasing: the bands then tile without seams.
            set_fill(c, run.argb);
            CGContextSetShouldAntialias(c, false);
            CGContextFillPath(c);
            CGContextSetShouldAntialias(c, true);
        }
    }

    // Panel C has its column only without the keyboard section; with it, it sits left of the keys.
    float col_w() const { return bottom_on() ? 0 : panel_c_w; }
    float art_scale() const { return std::min(width / (art_w * (1 + col_w() / panel_frame_w)), height / (art_h * tall())); }
    float sx() const { return art_scale() * art_w / panel_frame_w; }
    float left() const { return roundf(col_w() * sx()); }
    float aspect() const {
        if (prefs_open) return art_w / (art_h * (1 + bottom_h / panel_frame_h));  // the preferences page: the shape with the keyboard section
        return art_w * (1 + col_w() / panel_frame_w) / (art_h * tall());
    }

    // What changed in the user's choices since the view was laid out: 1 the panel's colours or the
    // photo skin, 2 the keyboard section (the view then changes its height). Asked by the clock.
    int settings_changed() {
        int changed = 0;
        if (colours_shown != current_colours() || photo_state != photo_on()) { photo_state = photo_on(); recolour(); changed |= 1; }
        if (bottom_shown != bottom_on()) { bottom_shown = bottom_on(); changed |= 2; }
        // The preferences page has the keyboard section's shape whether that is shown or not, so its
        // lower part always has room for the credits: opening or closing it changes the view's height.
        if (prefs_shown != prefs_open) { prefs_shown = prefs_open; changed |= 2; }
        if (changed) { art_backing = 0; forget_zoom_layer(); }
        return changed;
    }

    // ---------------------------------------------------------------- the photo skin
    void find_skin() {
        std::string rom = ob12mac::rom_folder();
        size_t cut = rom.find_last_of('/');
        std::string places[2] = {cut == std::string::npos ? std::string() : rom.substr(0, cut) + "/skin", ob12mac::support_folder(false) + "/skin"};
        for (const std::string& folder : places) {
            if (folder.empty()) continue;
            bool all = true;
            for (const char* name : {"surface.png", "knob.png", "slider_cap.png", "key.png", "data_wheel.png"})
                all = all && access((folder + "/" + name).c_str(), R_OK) == 0;
            if (!all) continue;
            skin_folder = folder;
            photo_available = true;
            return;
        }
    }

    // The images are loaded once. One missing: the vector panel is drawn instead.
    bool photo_ready() {
        if (!photo_on()) return false;
        if (!photo_loaded) {
            photo_loaded = true;
            photo_surface = load_png(skin_folder + "/surface.png");
            photo_knob = load_png(skin_folder + "/knob.png");
            photo_cap = load_png(skin_folder + "/slider_cap.png");
            photo_key = load_png(skin_folder + "/key.png");
            photo_wheel = load_png(skin_folder + "/data_wheel.png");
        }
        return photo_surface && photo_knob && photo_cap && photo_key && photo_wheel;
    }

    // The photographed keys go with every panel but the unit's own colours, whose keys are drawn.
    bool keys_ready() {
        if (!photo_available || current_colours() == 0) return false;
        if (!kb_loaded) {
            kb_loaded = true;
            photo_kb[0] = load_png(skin_folder + "/key_white.png");
            photo_kb[1] = load_png(skin_folder + "/key_white_down.png");
            photo_kb[2] = load_png(skin_folder + "/key_black.png");
            photo_kb[3] = load_png(skin_folder + "/key_black_down.png");
            photo_kb_mid[0] = load_png(skin_folder + "/key_white_mid.png");
            photo_kb_mid[1] = load_png(skin_folder + "/key_black_mid.png");
            static const char* names[6] = {"key_white", "key_white_down", "key_black", "key_black_down", "key_white_mid", "key_black_mid"};
            kb_whites = kb_blacks = 1;
            for (int v = 0; v < 3; v++) {
                for (int k = 0; k < 6; k++) photo_kb_more[v][k] = load_png(skin_folder + "/" + names[k] + "_" + std::to_string(v + 2) + ".png");
                if (kb_whites == v + 1 && photo_kb_more[v][0] && photo_kb_more[v][1]) kb_whites = v + 2;
                if (kb_blacks == v + 1 && photo_kb_more[v][2] && photo_kb_more[v][3]) kb_blacks = v + 2;
            }
        }
        return photo_kb[0] && photo_kb[1] && photo_kb[2] && photo_kb[3];
    }

    // The surface, tiled over an area. A tile covers 1400 frame units, so its grain keeps its size
    // against the controls; the tiles start at x = ox, y = 0 and are laid on whole device pixels.
    void fill_surface(CGContextRef c, CGRect area, float ox, float backing) {
        const float k = 1400 * sx();
        if (!photo_surface || k < 8 || backing <= 0) return;
        CGContextSaveGState(c);
        CGContextClipToRect(c, area);
        auto edge = [&](int i) { return roundf(i * k * backing) / backing; };
        int i0 = (int)floorf(((float)CGRectGetMinX(area) - ox) / k) - 1, i1 = (int)floorf(((float)CGRectGetMaxX(area) - ox) / k) + 1;
        int j0 = (int)floorf((float)CGRectGetMinY(area) / k) - 1, j1 = (int)floorf((float)CGRectGetMaxY(area) / k) + 1;
        for (int j = j0; j <= j1; j++)
            for (int i = i0; i <= i1; i++) {
                CGRect tile = CGRectMake(ox + edge(i), edge(j), edge(i + 1) - edge(i) + 1 / backing, edge(j + 1) - edge(j) + 1 / backing);
                if (CGRectIntersectsRect(tile, area)) draw_upright_image(c, photo_surface, tile);
            }
        CGContextRestoreGState(c);
    }

    // The photo skin's controls, in place of draw_moving: the vector bodies stay in the art below and
    // each image covers its own. Frame units times s, after the left shift; seen as for draw_moving.
    void draw_photo(CGContextRef c, CGRect seen, float backing) {
        const float s = sx(), kf = art_w / panel_frame_w;  // art units a frame unit
        auto in_view = [&](float cx, float cy, float w, float h) {
            return CGRectIsInfinite(seen) || CGRectIntersectsRect(CGRectMake(cx - w, cy - h, 2 * w, 2 * h), seen);
        };
        auto shadow = [&](float cx, float cy, float w, float h, bool round) {
            CGContextSetRGBFillColor(c, 0, 0, 0, 0.20f);
            for (int pass = 0; pass < 2; pass++) {
                float grow = pass ? 1.04f : 1.12f, drop = (pass ? 0.05f : 0.10f) * h;
                CGRect r = CGRectMake(cx - w * grow / 2, cy - h * grow / 2 + drop, w * grow, h * grow);
                if (round) CGContextFillEllipseInRect(c, r);
                else fill_round(c, r, h * 0.2f);
            }
        };
        CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
        int count = sizeof panel_pots / sizeof panel_pots[0];
        // A slider's slot: the surface over the art's slot frame, then the slit, as draw_moving lays them.
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            if (!p.slider || !in_view(p.x * s, (p.y + 18) * s, 26 * s, 70 * s)) continue;
            float top = p.y - 44.6f, bottom = p.y + 81;
            fill_surface(c, CGRectMake((p.x - 5.2f) * s, top * s, 10.4f * s, (bottom + 0.9f - top) * s), -left(), backing);
            set_fill(c, 0xff0c0c0e);
            CGContextFillRect(c, CGRectMake((p.x - 1.4f) * s, (p.y - 43.6f) * s, 2.8f * s, (bottom - 2.1f - (p.y - 43.6f)) * s));
        }
        const float key_w = 46 * s, key_h = key_w * CGImageGetHeight(photo_key) / CGImageGetWidth(photo_key);
        for (const PanelKey& k : panel_keys) {
            bool cursor = k.x > 1700 && k.x < 1800 && k.y > 490 && k.y < 580;  // the cursor pad keeps its own shapes
            if (cursor) continue;
            float kx = k.x, ky = k.y;
            spot(kx, ky);
            if (!in_view(kx * s, ky * s, key_w, key_h)) continue;
            shadow(kx * s, ky * s, key_w, key_h, true);
            draw_sprite(c, photo_key, kx * s, ky * s, key_w, key_h, 0);
        }
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            const Moving& m = moving[i];
            float value = pot_value[i] / 255.f;
            if (p.slider) {
                if (!in_view(p.x * s, (p.y + 18) * s, 26 * s, 70 * s)) continue;
                float travel = m.found ? m.travel / kf : 88;
                float cy = (m.found ? (m.by0 + m.by1) / 2 / kf : p.y + 44) - value * travel;
                float w = 34 * s, h = w * CGImageGetHeight(photo_cap) / CGImageGetWidth(photo_cap);
                shadow(p.x * s, cy * s, w, h, false);
                draw_sprite(c, photo_cap, p.x * s, cy * s, w, h, 0);
            } else {
                float r = (m.found && m.radius > 0 ? m.radius / kf : 27) * 1.16f * s;
                if (!in_view(p.x * s, p.y * s, 2 * r, 2 * r)) continue;
                float angle = m.found ? m.lo + value * (m.hi - m.lo) : -135 + value * 270;
                shadow(p.x * s, p.y * s, 2 * r, 2 * r, true);
                draw_sprite(c, photo_knob, p.x * s, p.y * s, 2 * r, 2 * r, angle);
            }
        }
        float r = panel_dial_r * 1.04f * s;
        if (in_view(panel_dial_x * s, panel_dial_y * s, 2 * r, 2 * r)) {
            shadow(panel_dial_x * s, panel_dial_y * s, 2 * r, 2 * r, true);
            draw_sprite(c, photo_wheel, panel_dial_x * s, panel_dial_y * s, 2 * r, 2 * r, dial_angle);
        }
        CGContextSetInterpolationQuality(c, kCGInterpolationDefault);
    }

    // Where a point of Panel C is. Its own coordinates are the column's (x below 0, y down the
    // panel). With the keyboard section it is where the unit has it: the wheel mode box and the
    // keyboard sense box right of the wheels, the ribbon's two keys under them. Each box keeps its
    // order of rows, closed up: the rows' heights go through the tables below.
    void spot(float& x, float& y) const {
        if (x >= 0 || !bottom_on()) return;
        static const float f1[] = {20, 38, 82, 96, 100, 111, 150, 230}, t1[] = {30, 46, 54, 56, 67, 67, 95, 112};  // the two lamps under their names
        static const float f2[] = {250, 340, 372, 422, 440}, t2[] = {118, 140, 161, 182, 200};
        static const float f3[] = {460, 560, 592, 667}, t3[] = {214, 238, 259, 275};
        const float* f = f3;
        const float* t = t3;
        int n = 4;
        if (y < 240) { f = f1; t = t1; n = 8; } else if (y < 450) { f = f2; t = t2; n = 5; }
        float out = t[n - 1];
        for (int i = 0; i + 1 < n; i++)
            if (y <= f[i + 1]) { out = t[i] + (y - f[i]) * (t[i + 1] - t[i]) / (f[i + 1] - f[i]); break; }
        y = panel_frame_h + out;
        x = 316 + (x + 226) * (507 - 316) / 214;
    }

    // ---------------------------------------------------------------- the keyboard section
    // Under the panel, as on the unit: pitch and modulation wheels, the ribbon and 49
    // keys, C2 to C6. The keys and the wheels go to the Master's MIDI input on channel 1, as a
    // keyboard on MIDI IN would. Frame units from the view's left edge; the panel ends at 687.
    int kb_note = -1;         // the key held by the mouse, a MIDI note
    float kb_travel[128] = {};  // how far down each key is drawn, 0 to 1: about 45 ms each way
    bool kb_frozen = false;     // study: the travel stays as a shot set it
    int wheel_drag = 0;       // 1 pitch, 2 modulation, 3 the ribbon
    float pitch_pos = 0;      // -1 to 1, springs back
    float mod_pos = 0;        // 0 to 1, stays
    static constexpr float panel_h = 687;  // panel_frame_h, as a constant expression
    static constexpr float kx0 = 578, kx1 = 2546, ky0 = panel_h + 14, ky1 = panel_h + 440;  // the keys end at the case's front edge
    static constexpr float wy0 = panel_h + 32, wy1 = panel_h + 198;
    static constexpr float pitch_x = 112, mod_x = 202, wheel_w = 64;

    static int white_note(int w) {
        static const int step[7] = {0, 2, 4, 5, 7, 9, 11};
        return 36 + (w / 7) * 12 + step[w % 7];
    }
    static bool sharp_after(int w) { int k = w % 7; return w < 28 && (k == 0 || k == 1 || k == 3 || k == 4 || k == 5); }

    int note_at(float x, float y) const {
        if (x < kx0 || x >= kx1 || y < ky0 || y > ky1) return -1;
        const float ww = (kx1 - kx0) / 29;
        if (y < ky0 + (ky1 - ky0) * 0.62f)
            for (int w = 0; w < 28; w++)
                if (sharp_after(w) && fabsf(x - (kx0 + (w + 1) * ww)) < ww * 0.3f) return white_note(w) + 1;
        return white_note(std::min(28, (int)((x - kx0) / ww)));
    }
    void note(int n, bool on, int velocity) {
        uint8_t bytes[3] = {(uint8_t)(on ? 0x90 : 0x80), (uint8_t)n, (uint8_t)velocity};
        engine.midi(bytes, 3);
    }
    void send_wheels(int which) {
        if (which == 1) {
            int bend = std::max(0, std::min(16383, 8192 + (int)lroundf(pitch_pos * 8191)));
            uint8_t bytes[3] = {0xE0, (uint8_t)(bend & 0x7f), (uint8_t)(bend >> 7)};
            engine.midi(bytes, 3);
        } else {
            uint8_t bytes[3] = {0xB0, 1, (uint8_t)std::max(0, std::min(127, (int)lroundf(mod_pos * 127)))};
            engine.midi(bytes, 3);
        }
    }
    bool bottom_active() const { return kb_note >= 0 || wheel_drag; }
    CGRect bottom_rect() const { float s = sx(); return CGRectMake(0, panel_frame_h * s - 2, width, bottom_h * s + 4); }
    bool bottom_down(float x, float y) {  // frame units; false: not on the keyboard section
        if (!bottom_on() || y < panel_frame_h) return false;
        if (y >= wy0 - 10 && y <= wy1 + 10 && x >= pitch_x - 10 && x <= mod_x + wheel_w + 10) {
            wheel_drag = x < (pitch_x + wheel_w + mod_x) / 2 ? 1 : 2;
            bottom_move(x, y);
            return true;
        }
        if (y >= rib_y0 - 4 && y <= rib_y1 + 4 && x >= rib_x0 - 4 && x <= rib_x1 + 4) {
            wheel_drag = 3;
            bottom_move(x, y);
            return true;
        }
        int n = note_at(x, y);
        if (n >= 0) {
            kb_note = n;
            note(n, true, std::max(20, std::min(127, (int)(30 + 97 * (y - ky0) / (ky1 - ky0)))));  // lower on the key is louder
        }
        return n >= 0;  // elsewhere Panel C's keys stand: the panel's own hit test takes them
    }
    // The ribbon: one analog line, ADC 0 mux 0 (Panel C sheet), pulled up to 255 while no finger is on
    // it. Measured on the firmware: 242 and more is no finger, 238 and less a finger, the parameter at
    // its least near 238 and furthest at 0. Left is taken as the least: the manual's neutral end.
    static constexpr float rib_x0 = 120, rib_x1 = 507, rib_y0 = panel_h + 296, rib_y1 = panel_h + 342;
    float ribbon_at = -1;     // where the mouse holds the ribbon, 0 left to 1 right; -1: not held
    void bottom_move(float x, float y) {
        if (wheel_drag == 3) {
            ribbon_at = std::max(0.f, std::min(1.f, (x - rib_x0) / (rib_x1 - rib_x0)));
            engine.set_pot(0, 0, (int)lroundf(232 * (1 - ribbon_at)));
        } else if (wheel_drag) {
            float at = std::max(0.f, std::min(1.f, (wy1 - y) / (wy1 - wy0)));
            if (wheel_drag == 1) pitch_pos = at * 2 - 1; else mod_pos = at;
            send_wheels(wheel_drag);
        } else if (kb_note >= 0) {
            int n = note_at(x, y);
            if (n >= 0 && n != kb_note) { note(kb_note, false, 0); kb_note = n; note(n, true, 90); }  // a slide along the keys
        }
    }
    void bottom_up() {
        if (kb_note >= 0) note(kb_note, false, 0);
        kb_note = -1;
        if (wheel_drag == 1) { pitch_pos = 0; send_wheels(1); }
        if (wheel_drag == 3) { ribbon_at = -1; engine.set_pot(0, 0, 255); }
        wheel_drag = 0;
    }
    // A key goes down and comes up in about 45 ms by the clock, through its half way picture.
    // Asked 60 times a second; returns what to redraw, view units: the keys that moved and their
    // neighbours (a key going down shades them), or CGRectNull.
    std::chrono::steady_clock::time_point kb_clock{};
    CGRect step_keys() {
        CGRect moved = CGRectNull;
        auto now = std::chrono::steady_clock::now();
        float step = std::min(1.f, std::chrono::duration<float>(now - kb_clock).count() / 0.045f);
        kb_clock = now;
        if (kb_frozen) return moved;
        const float s = sx(), ww = (kx1 - kx0) / 29;
        for (int w = 0; w < 29; w++)
            for (int n = white_note(w); n <= white_note(w) + (sharp_after(w) ? 1 : 0); n++) {
                float t = std::max(0.f, std::min(1.f, kb_travel[n] + (kb_note == n || engine.note_held(n) ? step : -step)));
                if (t == kb_travel[n]) continue;
                kb_travel[n] = t;
                moved = CGRectUnion(moved, CGRectMake((kx0 + (w - 1) * ww) * s, (ky0 - 16) * s, 4 * ww * s, (ky1 - ky0 + 32) * s));
            }
        // The wheels stand where MIDI IN last put them, unless the mouse holds one.
        if (!wheel_drag) {
            float p = std::max(-1.f, (engine.wheel(0) - 8192) / 8191.f), m = engine.wheel(1) / 127.f;
            if (p != pitch_pos || m != mod_pos) {
                pitch_pos = p;
                mod_pos = m;
                moved = CGRectUnion(moved, CGRectMake((pitch_x - 10) * s, (wy0 - 12) * s, (mod_x + wheel_w - pitch_x + 20) * s, (wy1 - wy0 + 24) * s));
            }
        }
        return moved;
    }

    void draw_bottom(CGContextRef c, CGRect visible, float backing) {
        const float s = sx();
        if (!CGRectIsInfinite(visible) && !CGRectIntersectsRect(visible, bottom_rect())) return;
        // The ground is the art layer's: Panel C is drawn on it, right of the wheels.
        auto rect = [&](float x0, float y0, float x1, float y1) { return CGRectMake(x0 * s, y0 * s, (x1 - x0) * s, (y1 - y0) * s); };
        // The wheels in their wells, the ribbon.
        for (int i = 0; i < 2; i++) {
            float x = i ? mod_x : pitch_x, at = i ? mod_pos : (pitch_pos + 1) / 2;
            set_fill(c, 0xff09090b);
            fill_round(c, rect(x - 6, wy0 - 8, x + wheel_w + 6, wy1 + 8), 8 * s);
            set_fill(c, 0xff232428);
            fill_round(c, rect(x, wy0, x + wheel_w, wy1), 14 * s);
            set_stroke(c, 0xff34363b);
            CGContextSetLineWidth(c, 2 * s);
            for (int k = 1; k < 12; k++) {  // the grip ribs move with the wheel
                float y = wy0 + fmodf(k * (wy1 - wy0) / 12 + (0.5f - at) * 60 + 600, wy1 - wy0);
                CGContextMoveToPoint(c, (x + 6) * s, y * s);
                CGContextAddLineToPoint(c, (x + wheel_w - 6) * s, y * s);
            }
            CGContextStrokePath(c);
            float y = wy1 - at * (wy1 - wy0);
            set_fill(c, 0xffd6d6d4);
            CGContextFillRect(c, rect(x + 8, y - 2.5f, x + wheel_w - 8, y + 2.5f));
        }
        set_fill(c, 0xff09090b);
        fill_round(c, rect(120, panel_frame_h + 296, 507, panel_frame_h + 342), 4 * s);
        if (ribbon_at >= 0) {  // where the finger is
            float fx = rib_x0 + 10 + ribbon_at * (rib_x1 - rib_x0 - 20);
            CGContextSetRGBFillColor(c, 1, 1, 1, 0.16f);
            fill_round(c, rect(fx - 16, rib_y0 + 4, fx + 16, rib_y1 - 4), 6 * s);
            CGContextSetRGBFillColor(c, 1, 1, 1, 0.30f);
            fill_round(c, rect(fx - 6, rib_y0 + 8, fx + 6, rib_y1 - 8), 4 * s);
        }
        {
            TextScope scope(c);
            NSFont* label = bold_font(13.5f * s, true);
            NSColor* print = ns_colour(panel_now().print);
            text_centred(label, print, @"PITCH", (pitch_x + wheel_w / 2) * s, (wy1 + 22) * s);
            text_centred(label, print, @"MODULATION", (mod_x + wheel_w / 2) * s, (wy1 + 22) * s);
        }
        // The keys on their bed: whites, then the sharps over them.
        const float ww = (kx1 - kx0) / 29;
        // Above the keys the case falls away to them in a narrow bevel, as wide as the margin between
        // the frames' bottom line and the bevel itself; the far ends of the keys show in it, the whites
        // light and the sharps dark. Left of the keys the same bevel runs down the side of their well.
        const float by0 = panel_h, by1 = ky0 - 1, bx0 = kx0 - 6 - (by1 - by0);
        auto bevel = [&](CGRect r) {
            set_fill(c, panel_now().panel);
            CGContextFillRect(c, r);
            if (photo_shown) fill_surface(c, r, 0, backing);
            CGContextSetRGBFillColor(c, 0, 0, 0, 0.30f);
            CGContextFillRect(c, r);
        };
        bevel(rect(bx0, by0, kx1 + 6, by1));
        bevel(rect(bx0, by1, kx0 - 6, panel_h + bottom_h));
        CGContextSetRGBFillColor(c, 1, 1, 1, 0.16f);  // its upper edge catches the light
        CGContextFillRect(c, rect(bx0, by0, kx1 + 6, by0 + 1.2f));
        CGContextFillRect(c, rect(bx0, by0, bx0 + 1.2f, panel_h + bottom_h));
        CGContextSetRGBFillColor(c, 1, 1, 1, 0.10f);
        for (int w = 0; w < 29; w++)
            for (int i = 0; i < 2; i++)
                CGContextFillRect(c, rect(kx0 + w * ww + 3 + i * 4, by0 + 3 + i * 2, kx0 + (w + 1) * ww - 3 - i * 4, by1));
        CGContextSetRGBFillColor(c, 0, 0, 0, 0.34f);
        for (int w = 0; w < 28; w++)
            if (sharp_after(w)) CGContextFillRect(c, rect(kx0 + (w + 1) * ww - ww * 0.3f, by0 + 3, kx0 + (w + 1) * ww + ww * 0.3f, by1));
        set_fill(c, 0xff0b0b0d);
        CGContextFillRect(c, rect(kx0 - 6, by1, kx1 + 6, ky1));
        const bool photo_keys = keys_ready();
        // A key has three pictures: at rest, half way down, down. Between two of them it is the upper
        // one with the lower one faded over it; without the middle picture, between the outer two.
        // Neighbouring keys take different pictures where the skin has more than one of a key.
        auto variant = [](int w, int count) { return count > 1 ? (w * 3 + w / 7) % count : 0; };
        auto key_image = [&](int up, float travel, CGRect box, int v) {
            CGImageRef from = v ? photo_kb_more[v - 1][up] : photo_kb[up], to = v ? photo_kb_more[v - 1][up + 1] : photo_kb[up + 1];
            if (CGImageRef mid = v ? photo_kb_more[v - 1][4 + up / 2] : photo_kb_mid[up / 2]) {
                if (travel < 0.5f) { to = mid; travel *= 2; } else { from = mid; travel = travel * 2 - 1; }
            }
            if (travel < 1) draw_image_in(c, from, box, 1);
            if (travel > 0) draw_image_in(c, to, box, travel);
        };
        // A drawn key is flat and square, as the unit's are from above, and darkens as it goes down.
        auto shade = [](uint32_t rest, uint32_t down, float travel) {
            uint32_t out = 0xff000000;
            for (int shift = 0; shift < 24; shift += 8) {
                float a = (float)((rest >> shift) & 255), b = (float)((down >> shift) & 255);
                out |= (uint32_t)lroundf(a + (b - a) * travel) << shift;
            }
            return out;
        };
        for (int w = 0; w < 29; w++) {
            if (photo_keys) {
                key_image(0, kb_travel[white_note(w)], rect(kx0 + w * ww + 0.8f, ky0, kx0 + (w + 1) * ww - 0.8f, ky1), variant(w, kb_whites));
                continue;
            }
            float travel = kb_travel[white_note(w)], x0 = kx0 + w * ww + 1.2f, x1 = kx0 + (w + 1) * ww - 1.2f;
            set_fill(c, shade(0xfff3f1e9, 0xffcfccc2, travel));
            CGContextFillRect(c, rect(x0, ky0, x1, ky1));
            CGContextSetRGBFillColor(c, 0, 0, 0, 0.05f);  // its right edge turns away from the light
            CGContextFillRect(c, rect(x1 - 3, ky0, x1, ky1));
            if (travel > 0) CGContextSetRGBFillColor(c, 0, 0, 0, 0.09f * travel);
            for (int i = 0; i < 3 && travel > 0; i++) {  // going down, its neighbours shade both its edges
                CGContextFillRect(c, rect(x0, ky0, x0 + 3 + i * 3, ky1));
                CGContextFillRect(c, rect(x1 - 3 - i * 3, ky0, x1, ky1));
            }
        }
        for (int w = 0; w < 28; w++) {
            if (!sharp_after(w)) continue;
            float cx = kx0 + (w + 1) * ww, y1 = ky0 + (ky1 - ky0) * 0.62f;
            float travel = kb_travel[white_note(w) + 1];
            if (photo_keys) {
                // Its shadow on the whites, to the right and below: long while it stands high, short when it is down.
                CGContextSetRGBFillColor(c, 0, 0, 0, 0.42f - 0.30f * travel);
                fill_round(c, rect(cx - ww * 0.26f, ky0, cx + ww * (0.40f - 0.09f * travel), y1 + 9 - 8 * travel), 3 * s);
                key_image(2, travel, rect(cx - ww * 0.3f, ky0, cx + ww * 0.3f, y1), variant(w, kb_blacks));
                continue;
            }
            // A drawn sharp from above: its shadow on the whites, its foot, and its top face, narrower
            // than the foot, with the sloped front below it. Going down, the shadow shortens and the
            // top darkens and reaches further over the front.
            CGContextSetRGBFillColor(c, 0, 0, 0, 0.40f - 0.30f * travel);
            CGContextFillRect(c, rect(cx - ww * 0.26f, ky0, cx + ww * (0.40f - 0.09f * travel), y1 + 9 - 8 * travel));
            set_fill(c, shade(0xff4a4b53, 0xff1d1e21, travel));  // the sides and the front catch the light
            CGContextFillRect(c, rect(cx - ww * 0.3f, ky0, cx + ww * 0.3f, y1));
            set_fill(c, shade(0xff1d1e22, 0xff0d0d0f, travel));
            CGContextFillRect(c, rect(cx - ww * 0.3f + 3, ky0, cx + ww * 0.3f - 3, y1 - 18 + 12 * travel));
        }
        // The bevel stands over the keys' far ends and shades them.
        CGContextSetRGBFillColor(c, 0, 0, 0, 0.10f);
        for (int i = 0; i < 5; i++) CGContextFillRect(c, rect(kx0 - 6, ky0 - 1, kx1 + 6, ky0 + 3 + i * 4.f));
    }

    // ---------------------------------------------------------------- the preferences page
    // The choices of the menu (panel, display and lamps, output gain, size, keyboard section) on a
    // page of their own, drawn in place of the panel. Opened from the menu or the gear in the top
    // right corner; every choice takes effect at once and is kept as the menu keeps it. Nothing here
    // is a pop-up menu, which in Logic's hosting process can leave the editor deaf to the scroll
    // wheel. The page is 1000 units wide.
    bool prefs_open = false;
    struct PrefsHit { CGRect box; int kind, value; };  // kind: 0 panel, 1 display, 2 gain, 3 size, 4 done, 5 keyboard section
    std::vector<PrefsHit> prefs_hits;

    CGRect gear_box() const {
        float g = std::max(15.f, 24 * sx());
        return CGRectMake(width - g - 4, 4, g, g);
    }

    void draw_gear(CGContextRef c) {
        CGRect b = gear_box();
        float cx = (float)CGRectGetMidX(b), cy = (float)CGRectGetMidY(b), r = (float)b.size.width / 2;
        CGContextSetRGBFillColor(c, 0, 0, 0, 0.45f);
        CGContextFillEllipseInRect(c, b);
        CGContextSetRGBStrokeColor(c, 0.93f, 0.93f, 0.9f, 0.95f);
        CGContextSetLineWidth(c, r * 0.26f);
        for (int i = 0; i < 8; i++) {
            float a = i * 3.14159265f / 4;
            CGContextMoveToPoint(c, cx + cosf(a) * r * 0.42f, cy + sinf(a) * r * 0.42f);
            CGContextAddLineToPoint(c, cx + cosf(a) * r * 0.74f, cy + sinf(a) * r * 0.74f);
        }
        CGContextStrokePath(c);
        CGContextSetLineWidth(c, r * 0.24f);
        CGContextStrokeEllipseInRect(c, CGRectMake(cx - r * 0.44f, cy - r * 0.44f, r * 0.88f, r * 0.88f));
    }

    // Who made what, under the preferences: each credit with a link that a click opens in the browser.
    void draw_credits(CGContextRef c, float top) {
        const float u = width / 1000.f;
        NSFont* name = bold_font(8.5f * u, false);
        NSFont* body = [NSFont fontWithName:@"ArialMT" size:8.5f * u] ?: [NSFont systemFontOfSize:8.5f * u];
        float y = top;
        int index = 0;
        for (const PanelCredit& credit : panel_credits) {
            text_from(name, ns_colour(0xfff6c416), [NSString stringWithUTF8String:credit.who], 22 * u, y * u);
            if (credit.link[0]) {
                text_from(body, ns_colour(0xff7db4ff), [NSString stringWithUTF8String:credit.link], 172 * u, y * u);
                prefs_hits.push_back({CGRectMake(172 * u, (y - 2) * u, 205 * u, 15 * u), 11, index});
            }
            text_from(body, ns_colour(0xffe6e7ea), [NSString stringWithUTF8String:credit.what], 382 * u, y * u);
            y += 17;
            index++;
        }
    }

    void draw_prefs(CGContextRef c, float backing) {
        prefs_hits.clear();
        const float u = width / 1000.f;
        set_fill(c, 0xff141518);
        CGContextFillRect(c, CGRectMake(0, 0, width, height));
        TextScope scope(c);
        NSFont* title = bold_font(15 * u, false);
        NSFont* head = bold_font(8.5f * u, false);
        NSFont* label = bold_font(8 * u, true);
        auto box = [&](float x, float y, float w, float h) { return CGRectMake(x * u, y * u, w * u, h * u); };
        // A label is centred in its box; a title or a heading starts at its left top corner.
        auto text = [&](NSFont* f, NSString* str, float x, float y, float w, float h, uint32_t argb) {
            if (f == label) text_centred(f, ns_colour(argb), str, (x + w / 2) * u, (y + h / 2) * u);
            else text_from(f, ns_colour(argb), str, x * u, y * u);
        };
        const uint32_t ink = 0xffe6e7ea, dim = 0xff8d9097, accent = 0xfff6c416;
        auto chosen = [&](float x, float y, float w, float h, bool on) {
            set_stroke(c, on ? accent : 0xff3a3c42);
            CGContextSetLineWidth(c, (on ? 2.2f : 1.f) * u);
            stroke_round(c, box(x - 2, y - 2, w + 4, h + 4), 5 * u);
        };
        text(title, @"OB-12  Preferences", 22, 10, 400, 22, ink);
        text(head, [NSString stringWithFormat:@"version %s", panel_version], 190, 16, 300, 12, dim);

        // The panel: its colours, and the photo skin when its images are there.
        text(head, @"PANEL", 22, 38, 200, 12, dim);
        const float tw = 108, th = 62;
        int panels = panel_colour_count + (photo_available ? 1 : 0);
        for (int i = 0; i < panels; i++) {
            const float tw = std::min(108.f, 606.f / panels - 12);  // the row keeps clear of the right-hand column
            float x = 22 + i * (tw + 12), y = 54;
            bool photo = i == panel_colour_count;
            const PanelColours& set = panel_colour_sets[photo ? 0 : i];
            set_fill(c, set.panel);
            fill_round(c, box(x, y, tw, th), 4 * u);
            bool images = photo && photo_ready();
            if (images) {
                CGContextSaveGState(c);
                CGPathRef tile = CGPathCreateWithRoundedRect(box(x, y, tw, th), 4 * u, 4 * u, nullptr);
                CGContextAddPath(c, tile);
                CGContextClip(c);
                CGPathRelease(tile);
                fill_surface(c, box(x, y, tw, th), 0, backing);
                CGContextRestoreGState(c);
            }
            set_stroke(c, set.print);
            CGContextSetLineWidth(c, 0.9f * u);
            stroke_round(c, box(x + 6, y + 6, tw - 12, th - 26), 3 * u);
            int g = 0x14 + set.lift;
            for (int k = 0; k < 3; k++) {  // three knobs, as the panel wears them
                float ax = (x + tw * (0.24f + 0.26f * k)) * u, ay = (y + 24) * u;
                if (images) draw_sprite(c, photo_knob, ax, ay, 18 * u, 18 * u, 0);
                else {
                    CGContextSetRGBFillColor(c, g / 255.f, g / 255.f, (g + 2) / 255.f, 1);
                    CGContextFillEllipseInRect(c, CGRectMake(ax - 8 * u, ay - 8 * u, 16 * u, 16 * u));
                    set_stroke(c, 0xffd6d6d4);
                    CGContextSetLineWidth(c, 1.2f * u);
                    CGContextMoveToPoint(c, ax, ay);
                    CGContextAddLineToPoint(c, ax, ay - 7 * u);
                    CGContextStrokePath(c);
                }
            }
            text(label, photo ? @"Photo" : [NSString stringWithUTF8String:set.name], x, y + th - 19, tw, 16, set.print);
            chosen(x, y, tw, th, current_colours() == i);
            prefs_hits.push_back({box(x, y, tw, th), 0, i});
        }

        // The display and the lamps.
        text(head, @"DISPLAY AND LAMPS", 22, 128, 300, 12, dim);
        for (int i = 0; i < panel_skin_count; i++) {
            const float tw = std::min(108.f, 606.f / panel_skin_count - 12);  // the row keeps clear of the right-hand column
            const int place = i == panel_skin_count - 1 ? 0 : i + 1;  // the last, LCD green, stands first; the stored numbers stay
            float x = 22 + place * (tw + 12), y = 144;
            const PanelSkin& k = panel_skins[i];
            set_fill(c, 0xff222327);
            fill_round(c, box(x, y, tw, th), 4 * u);
            CGContextSetRGBFillColor(c, k.off[0] / 255, k.off[1] / 255, k.off[2] / 255, 1);
            CGContextFillRect(c, box(x + 8, y + 8, tw - 38, th - 30));
            text_centred(label, [NSColor colorWithSRGBRed:k.on[0] / 255 green:k.on[1] / 255 blue:k.on[2] / 255 alpha:1], @"OB-12", (x + 8 + (tw - 38) / 2) * u, (y + 8 + (th - 30) / 2) * u);
            float lx = (x + tw - 15) * u, ly = (y + 24) * u;
            CGContextSetRGBFillColor(c, k.glow[0], k.glow[1], k.glow[2], 0.28f);
            CGContextFillEllipseInRect(c, CGRectMake(lx - 9 * u, ly - 9 * u, 18 * u, 18 * u));
            CGContextSetRGBFillColor(c, k.lamp[0], k.lamp[1], k.lamp[2], 1);
            CGContextFillEllipseInRect(c, CGRectMake(lx - 5.5f * u, ly - 5.5f * u, 11 * u, 11 * u));
            text(label, [NSString stringWithUTF8String:k.name], x, y + th - 19, tw, 16, ink);
            chosen(x, y, tw, th, current_skin() == i);
            prefs_hits.push_back({box(x, y, tw, th), 1, i});
        }

        // Output gain, 0 to +24 dB.
        const float rx = 640, rw = 338;
        int now_db = PanelView::output_gain_db();
        text(head, [NSString stringWithFormat:@"OUTPUT GAIN   %@%d dB", now_db ? @"+" : @"", now_db], rx, 38, rw, 12, dim);
        for (int db = 0; db <= 24; db++) {
            float x = rx + db * (rw / 25), w = rw / 25 - 1.6f;
            set_fill(c, db <= now_db ? accent : 0xff2f3136);
            CGContextFillRect(c, box(x, 56, w, 20));
            prefs_hits.push_back({box(x, 52, rw / 25, 28), 2, db});
        }
        text(label, @"0", rx - 4, 78, 16, 12, dim);
        text(label, @"+12", rx + 12 * (rw / 25) - 4, 78, 22, 12, dim);
        text(label, @"+24", rx + 24 * (rw / 25) - 6, 78, 22, 12, dim);

        // Size.
        text(head, @"SIZE", rx, 104, rw, 12, dim);
        int n = sizeof scale_percents / sizeof scale_percents[0];
        for (int i = 0; i < n; i++) {
            float x = rx + i * (rw / n), w = rw / n - 5;
            bool on = std::abs(width - PanelView::base_width * scale_percents[i] / 100) < 4;
            set_fill(c, on ? accent : 0xff2f3136);
            fill_round(c, box(x, 120, w, 22), 3 * u);
            text(label, [NSString stringWithFormat:@"%d%%", scale_percents[i]], x, 120, w, 22, on ? 0xff141518 : ink);
            prefs_hits.push_back({box(x, 120, w, 22), 3, scale_percents[i]});
        }

        // The keyboard section under the panel.
        // A checkbox, a row below the sizes; its name is part of it.
        {
            const float cy = 172;
            bool on = bottom_on();
            set_fill(c, on ? accent : 0xff2f3136);
            fill_round(c, box(rx, cy, 14, 14), 2.5f * u);
            if (on) {
                set_stroke(c, 0xff141518);
                CGContextSetLineWidth(c, 1.8f * u);
                CGContextMoveToPoint(c, (rx + 3.2f) * u, (cy + 7.4f) * u);
                CGContextAddLineToPoint(c, (rx + 6) * u, (cy + 10.2f) * u);
                CGContextAddLineToPoint(c, (rx + 11) * u, (cy + 3.8f) * u);
                CGContextStrokePath(c);
            } else {
                set_stroke(c, 0xff5a5d65);
                CGContextSetLineWidth(c, 1.f * u);
                stroke_round(c, box(rx, cy, 14, 14), 2.5f * u);
            }
            text(head, @"KEYBOARD SECTION", rx + 22, cy + 2, 150, 12, on ? ink : dim);
            prefs_hits.push_back({box(rx - 4, cy - 4, 150, 22), 5, on ? 0 : 1});
        }
        // Follow the host's tempo, beside it: the clock to the unit, and the unit set to follow.
        {
            const float cy = 172, cx = rx + 170;
            bool on = current_host_clock();
            set_fill(c, on ? accent : 0xff2f3136);
            fill_round(c, box(cx, cy, 14, 14), 2.5f * u);
            if (on) {
                set_stroke(c, 0xff141518);
                CGContextSetLineWidth(c, 1.8f * u);
                CGContextMoveToPoint(c, (cx + 3.2f) * u, (cy + 7.4f) * u);
                CGContextAddLineToPoint(c, (cx + 6) * u, (cy + 10.2f) * u);
                CGContextAddLineToPoint(c, (cx + 11) * u, (cy + 3.8f) * u);
                CGContextStrokePath(c);
            } else {
                set_stroke(c, 0xff5a5d65);
                CGContextSetLineWidth(c, 1.f * u);
                stroke_round(c, box(cx, cy, 14, 14), 2.5f * u);
            }
            text(head, @"FOLLOW HOST TEMPO", cx + 22, cy + 2, 160, 12, on ? ink : dim);
            prefs_hits.push_back({box(cx - 4, cy - 4, 180, 22), 12, on ? 0 : 1});
        }
        // Every MIDI channel plays the unit, a row below: off, only channel 1 does.
        {
            const float cy = 193;
            bool on = current_all_channels();
            set_fill(c, on ? accent : 0xff2f3136);
            fill_round(c, box(rx, cy, 14, 14), 2.5f * u);
            if (on) {
                set_stroke(c, 0xff141518);
                CGContextSetLineWidth(c, 1.8f * u);
                CGContextMoveToPoint(c, (rx + 3.2f) * u, (cy + 7.4f) * u);
                CGContextAddLineToPoint(c, (rx + 6) * u, (cy + 10.2f) * u);
                CGContextAddLineToPoint(c, (rx + 11) * u, (cy + 3.8f) * u);
                CGContextStrokePath(c);
            } else {
                set_stroke(c, 0xff5a5d65);
                CGContextSetLineWidth(c, 1.f * u);
                stroke_round(c, box(rx, cy, 14, 14), 2.5f * u);
            }
            text(head, @"ALL MIDI CHANNELS", rx + 22, cy + 2, 150, 12, on ? ink : dim);
            prefs_hits.push_back({box(rx - 4, cy - 4, 180, 20), 13, on ? 0 : 1});
        }

        // The rest of the menu: files into and out of the unit's MIDI, its memory, and the about page.
        {
            size_t sent = engine.sysex_sent();
            struct Act { NSString* text; int kind; float x, w; };
            const Act acts[] = {{@"LOAD .SYX / .MID INTO MIDI IN...", 6, 22, 190}, {[NSString stringWithFormat:@"SAVE MIDI OUT SYSEX (%zu BYTES)...", sent], 7, 220, 200},
                                {@"RESET MEMORY TO FACTORY...", 8, 428, 180}};
            for (const Act& a : acts) {
                bool off = a.kind == 7 && !sent;
                set_fill(c, 0xff2f3136);
                fill_round(c, box(a.x, 214, a.w, 22), 3 * u);
                text(label, a.text, a.x, 214, a.w, 22, off ? dim : ink);
                if (!off) prefs_hits.push_back({box(a.x, 214, a.w, 22), a.kind, 0});
            }
        }

        // Back to the panel: at the bottom right of the upper part, as high as every other button.
        set_fill(c, accent);
        fill_round(c, box(rx + rw - 110, 214, 110, 22), 3 * u);
        text(label, @"DONE", rx + rw - 110, 214, 110, 22, 0xff141518);
        prefs_hits.push_back({box(rx + rw - 110, 214, 110, 22), 4, 0});

        // Under a rule, who made what.
        set_fill(c, 0xff2f3136);
        CGContextFillRect(c, box(22, 248, 956, 0.8f));
        text(head, @"ABOUT", 22, 258, 200, 12, dim);
        draw_credits(c, 276);
    }

    // A click on the page. What is the view's to do is returned: a size as its percentage, a file or
    // memory action as minus its kind (-6 load, -7 save, -8 reset); 0: nothing more.
    int prefs_click(float x, float y) {
        int kind = -1, value = 0;
        for (const PrefsHit& h : prefs_hits) {
            if (!CGRectContainsPoint(h.box, CGPointMake(x, y))) continue;
            kind = h.kind;
            value = h.value;
            break;
        }
        if (kind == 0) write_colours(value);
        else if (kind == 1) write_skin(value);
        else if (kind == 2) write_gain(value);
        else if (kind == 12) { write_host_clock(value != 0); engine.follow_clock(value != 0); }
        else if (kind == 13) { write_all_channels(value != 0); engine.all_channels(value != 0); }
        else if (kind == 3) return value;
        else if (kind == 4) prefs_open = false;
        else if (kind == 5) { if (bottom_active()) bottom_up(); write_bottom(value != 0); }  // the clock gives the view its new height
        else if (kind >= 6 && kind <= 8) return -kind;
        else if (kind == 11 && value >= 0 && value < (int)(sizeof panel_credits / sizeof panel_credits[0])) {
            NSURL* url = [NSURL URLWithString:[NSString stringWithFormat:@"https://%s", panel_credits[value].link]];
            if (url) [[NSWorkspace sharedWorkspace] openURL:url];
        }
        return 0;
    }

    // The static art: drawn once per size into a layer at the screen's resolution.
    void render_art(CGContextRef view, float backing) {
        if (art_layer) { CGLayerRelease(art_layer); art_layer = nullptr; }
        if (width < 8 || height < 8) return;
        photo_shown = photo_ready();
        art_layer = CGLayerCreateWithContext(view, CGSizeMake(width, height), nullptr);
        CGContextRef c = CGLayerGetContext(art_layer);
        CGContextTranslateCTM(c, 0, height);  // y down, as the art
        CGContextScaleCTM(c, 1, -1);
        set_fill(c, panel_now().panel);
        CGContextFillRect(c, CGRectMake(0, 0, width, height));
        if (photo_shown) fill_surface(c, CGRectMake(0, 0, width, height), 0, backing);
        CGContextSaveGState(c);
        CGContextTranslateCTM(c, left(), 0);
        float scale = art_scale();
        CGContextScaleCTM(c, scale, scale);
        int depth = 0;
        for (auto& r : runs) if (!r.moving) draw_run(c, r, depth);
        while (depth--) CGContextRestoreGState(c);
        CGContextRestoreGState(c);
        draw_panel_c(c);
    }

    void draw_panel_c(CGContextRef c) {
        float s = sx();
        const bool low = bottom_on();  // beside the wheels, not in the column
        CGContextSaveGState(c);
        CGContextTranslateCTM(c, left(), 0);
        auto P = [&](float x, float y) { spot(x, y); return CGPointMake(x * s, y * s); };
        auto segment = [&](float ax, float ay, float bx, float by) {
            CGPoint a = P(ax, ay), b = P(bx, by);
            CGContextMoveToPoint(c, a.x, a.y);
            CGContextAddLineToPoint(c, b.x, b.y);
            CGContextStrokePath(c);
        };
        const float x0 = -226, x1 = -12, line = 2.7f * s;
        struct Box { float y0, y1, bar; bool title_top; NSString* title; };
        const Box boxes[] = {{20, 230, 38, true, @"WHEEL MODE"}, {250, 440, 422, false, @"KEYBOARD SENSE"}, {460, 667, 649, false, @"RIBBON"}};
        NSFont* title = bold_font(13.5f * s, low);
        NSFont* label = bold_font(10.5f * s, low);
        NSColor* print = ns_colour(panel_now().print);
        {
            TextScope scope(c);
            auto text = [&](NSFont* font, NSString* str, float cx, float cy) {
                spot(cx, cy);
                text_centred(font, print, str, cx * s, cy * s);
            };
            set_stroke(c, panel_now().print);
            CGContextSetLineWidth(c, line);
            for (const Box& b : boxes) {
                if (low && &b == &boxes[2]) continue;  // on the unit the ribbon's keys stand free
                CGPoint a = P(x0, b.y0), e = P(x1, b.y1);
                stroke_round(c, CGRectMake(a.x, a.y, e.x - a.x, e.y - a.y), (low ? 9 : 15) * s);
                segment(x0, b.bar, x1, b.bar);
                text(title, b.title, (x0 + x1) / 2, b.title_top ? (b.y0 + b.bar) / 2 : (b.bar + b.y1) / 2);
            }
            text(label, @"STND", -195, 82);
            text(label, @"M.MORPH", -145, 82);
            text(label, @"AFTERTOUCH", -68, 96);
            text(label, @"EXCHANGE", -68, 111);
            text(label, @"VELOCITY", -170, 372);
            text(label, @"AFTERTOUCH", -68, 372);
            text(label, @"RELATIVE", -170, 592);
            text(label, @"HOLD", -68, 592);
            if (low) {
                // As on the unit: a line joins the ribbon's two keys and runs on from HOLD, round the
                // corner, to the ribbon's end; the model's name stands under the ribbon.
                const float ky = panel_frame_h + 238, ry = panel_frame_h + 319;
                CGContextSetLineWidth(c, line * 0.7f);
                segment(366 + 24, ky, 457 - 24, ky);
                segment(457 + 24, ky, 534, ky);
                segment(534, ky, 534, ry);
                segment(534, ry, 509, ry);
                NSFont* name = [NSFont fontWithName:@"TimesNewRomanPSMT" size:62 * s] ?: [NSFont fontWithName:@"Times-Roman" size:62 * s] ?: [NSFont systemFontOfSize:62 * s];
                text_centred(name, print, @"OB•12", 395 * s, (panel_frame_h + 389) * s);
                // Left of it, where the unit carries its maker's name, the emulator's author: a heavy serif
                // wordmark of our own drawing, on the model name's baseline.
                // With maker.png in the skin folder it is that nameplate (emblem and lettering), 46 units high, on the middle line of the model's name.
                if (photo_available && !maker_tried) { maker_tried = true; photo_maker = load_png(skin_folder + "/maker.png"); }
                if (photo_maker) {
                    float h = 46, w = h * CGImageGetWidth(photo_maker) / std::max<size_t>(1, CGImageGetHeight(photo_maker));
                    CGRect to = CGRectMake((290 - w) * s, (panel_frame_h + 391.5f - h / 2) * s, w * s, h * s);
                    CGContextSaveGState(c);
                    CGContextSetInterpolationQuality(c, kCGInterpolationHigh);
                    CGContextBeginTransparencyLayer(c, nullptr);
                    draw_upright_image(c, photo_maker, to);
                    CGContextSetBlendMode(c, kCGBlendModeSourceIn);  // its shape, in the print color
                    set_fill(c, panel_now().print);
                    CGContextFillRect(c, to);
                    CGContextEndTransparencyLayer(c);
                    CGContextRestoreGState(c);
                } else {
                    NSFont* maker = [NSFont fontWithName:@"Georgia-Bold" size:46 * s] ?: [NSFont boldSystemFontOfSize:46 * s];
                    NSDictionary* attrs = @{NSFontAttributeName: maker, NSForegroundColorAttributeName: print};
                    NSSize size = [@"Tuth" sizeWithAttributes:attrs];
                    [@"Tuth" drawAtPoint:NSMakePoint(300 * s - size.width, (panel_frame_h + 394) * s - size.height / 2) withAttributes:attrs];
                }
            }
        }
        for (const PanelLed& led : panel_leds) {
            if (led.x >= 0 || led.lamp) continue;
            CGPoint at = P(led.x, led.y);
            set_fill(c, 0xff0c0c0e);
            CGContextFillEllipseInRect(c, CGRectMake(at.x - 3.4f * s, at.y - 3.4f * s, 6.8f * s, 6.8f * s));
            set_stroke(c, panel_now().print);
            CGContextSetLineWidth(c, 0.9f * s);
            CGContextStrokeEllipseInRect(c, CGRectMake(at.x - 3.6f * s, at.y - 3.6f * s, 7.2f * s, 7.2f * s));
        }
        for (const PanelKey& k : panel_keys) {
            if (k.x >= 0) continue;
            CGPoint at = P(k.x, k.y), shine = P(k.x - 3, k.y - 4);
            set_fill(c, 0xff141416);
            CGContextFillEllipseInRect(c, CGRectMake(at.x - 21 * s, at.y - 12 * s, 42 * s, 24 * s));
            set_fill(c, 0xff3a3a3e);
            CGContextFillEllipseInRect(c, CGRectMake(shine.x - 13 * s, shine.y - 5 * s, 26 * s, 10 * s));
        }
        CGContextRestoreGState(c);
    }

    // seen: the part in view, in units after the left shift; a control outside it is not drawn.
    void draw_moving(CGContextRef c, CGRect seen = CGRectInfinite) {
        int count = sizeof panel_pots / sizeof panel_pots[0];
        float scale = art_scale();
        const float f = sx();
        auto in_view = [&](const Moving& m, bool slider) {
            if (CGRectIsInfinite(seen)) return true;
            CGRect box = slider ? CGRectMake(m.bx0, m.by0 - m.travel, m.bx1 - m.bx0, m.by1 - m.by0 + m.travel)
                                : CGRectMake(m.cx - 2 * m.radius - 2, m.cy - 2 * m.radius - 2, 4 * m.radius + 4, 4 * m.radius + 4);
            if (!slider && m.radius <= 0) box = CGRectMake(m.cx - 60, m.cy - 60, 120, 120);
            box = CGRectMake(box.origin.x * scale, box.origin.y * scale, box.size.width * scale, box.size.height * scale);
            return (bool)CGRectIntersectsRect(box, seen);
        };
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            if (!p.slider || !moving[i].found) continue;
            if (!CGRectIsInfinite(seen) && !CGRectIntersectsRect(CGRectMake((p.x - 6) * f, (p.y - 46) * f, 12 * f, 130 * f), seen)) continue;
            float top = p.y - 44.6f, bottom = p.y + 81;
            set_fill(c, panel_now().panel);
            CGContextFillRect(c, CGRectMake((p.x - 5.2f) * f, top * f, 10.4f * f, (bottom + 0.9f - top) * f));
            set_fill(c, 0xff0c0c0e);
            CGContextFillRect(c, CGRectMake((p.x - 0.9f) * f, (p.y - 43.6f) * f, 1.7f * f, (bottom - 2.1f - (p.y - 43.6f)) * f));
        }
        auto draw_part = [&](const Moving& m, bool slider, float value, float angle_deg) {
            CGContextSaveGState(c);
            CGContextScaleCTM(c, scale, scale);
            if (slider) {
                CGContextTranslateCTM(c, 0, -value * m.travel);
            } else {
                CGContextTranslateCTM(c, m.cx, m.cy);
                CGContextRotateCTM(c, angle_deg * (float)M_PI / 180);
                CGContextTranslateCTM(c, -m.cx, -m.cy);
            }
            int depth = 0;
            for (int r : m.runs) draw_run(c, runs[r], depth);
            while (depth--) CGContextRestoreGState(c);
            CGContextRestoreGState(c);
        };
        for (int i = 0; i < count; i++) {
            const Moving& m = moving[i];
            if (!m.found || !in_view(m, panel_pots[i].slider)) continue;
            float value = pot_value[i] / 255.f;
            draw_part(m, panel_pots[i].slider, value, m.lo + value * (m.hi - m.lo) - m.rest);
        }
        if (dial.found && in_view(dial, false)) draw_part(dial, false, 0, dial_angle);
    }

    static void dot_cover(int pixels, int cells, std::vector<int>& first, std::vector<float>& cover) {
        const float pitch = (float)pixels / cells, dot = 0.86f;
        first.assign(pixels, 0);
        cover.assign(pixels * 3, 0.f);
        for (int p = 0; p < pixels; p++) {
            int c0 = std::min(cells - 1, (int)(p / pitch));
            first[p] = c0;
            for (int k = 0; k < 3 && c0 + k < cells; k++) {
                float a = (c0 + k) * pitch, b = a + dot * pitch;
                float lo = std::max(a, (float)p), hi = std::min(b, (float)p + 1);
                cover[p * 3 + k] = std::max(0.f, hi - lo);
            }
        }
    }

    // The LCD as an even dot matrix, computed at the exact device pixel size (backing: pixels a point).
    void draw_lcd(CGContextRef c, float backing) {
        float s = sx() * backing;
        int x0 = (int)lroundf(panel_lcd_x0 * s), y0 = (int)lroundf(panel_lcd_y0 * s);
        int w = (int)lroundf(panel_lcd_x1 * s) - x0, h = (int)lroundf(panel_lcd_y1 * s) - y0;
        if (w < 8 || h < 4) return;
        if (!lcd_have) return;
        const PanelSkin& skin = panel_skins[current_skin()];
        bool changed = lcd_pending || !lcd_valid || !lcd_image || w != lcd_w || h != lcd_h;
        if (lcd_skin != current_skin()) { lcd_skin = current_skin(); changed = true; }
        lcd_pending = false;
        if (changed) {
            std::vector<int> fx, fy;
            std::vector<float> cx, cy;
            dot_cover(w, 240, fx, cx);
            dot_cover(h, 64, fy, cy);
            const float* gap = skin.gap; const float* off = skin.off; const float* on = skin.on;
            std::vector<uint8_t> pixels((size_t)w * h * 4);
            for (int py = 0; py < h; py++) for (int px = 0; px < w; px++) {
                float lit = 0, unlit = 0;
                for (int j = 0; j < 3; j++) {
                    float wy = cy[py * 3 + j];
                    if (wy <= 0) continue;
                    int row = fy[py] + j;
                    for (int i = 0; i < 3; i++) {
                        float wx = cx[px * 3 + i];
                        if (wx <= 0) continue;
                        int col = fx[px] + i;
                        bool background = lcd_shown[row * 30 + (col >> 3)] & (0x80 >> (col & 7));
                        (background ? unlit : lit) += wx * wy;
                    }
                }
                float rest = std::max(0.f, 1 - lit - unlit);
                uint8_t* out = &pixels[((size_t)py * w + px) * 4];
                for (int k = 0; k < 3; k++) out[k] = (uint8_t)std::min(255.f, gap[k] * rest + off[k] * unlit + on[k] * lit + 0.5f);
                out[3] = 255;
            }
            if (lcd_image) CGImageRelease(lcd_image);
            CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CFDataRef bytes = CFDataCreate(nullptr, pixels.data(), (CFIndex)pixels.size());
            CGDataProviderRef provider = CGDataProviderCreateWithCFData(bytes);
            lcd_image = CGImageCreate(w, h, 8, 32, w * 4, space, kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault, provider, nullptr, false, kCGRenderingIntentDefault);
            CGDataProviderRelease(provider);
            CFRelease(bytes);
            CGColorSpaceRelease(space);
            lcd_w = w; lcd_h = h;
            lcd_valid = true;
        }
        if (!lcd_image) return;
        CGContextSetInterpolationQuality(c, kCGInterpolationNone);
        draw_upright_image(c, lcd_image, CGRectMake(x0 / backing, y0 / backing, w / backing, h / backing));
        CGContextSetInterpolationQuality(c, kCGInterpolationDefault);
    }

    // The area a control covers in view units, with its marks and shadow: what to redraw when it moves.
    CGRect dial_rect() const {
        float s = sx(), r = (photo_shown ? panel_dial_r * 1.5f + 8 : panel_dial_r + 24) * s;  // the photo wheel has a shadow under it
        return CGRectMake(left() + panel_dial_x * s - r, panel_dial_y * s - r, 2 * r, 2 * r);
    }
    CGRect pot_rect(int i) const {
        const PanelPot& p = panel_pots[i];
        float s = sx();
        CGRect r = p.slider ? CGRectMake(p.x - 26, p.y - 66, 52, 160) : CGRectMake(p.x - 48, p.y - 48, 96, 96);
        return CGRectMake(left() + r.origin.x * s, r.origin.y * s, r.size.width * s, r.size.height * s);
    }
    CGRect drag_rect() const {
        if (drag_pot >= 0) return pot_rect(drag_pot);
        if (drag_dial) return dial_rect();
        return CGRectNull;
    }

    CGRect lcd_rect() const {
        float s = sx();
        return CGRectInset(CGRectMake(left() + panel_lcd_x0 * s, panel_lcd_y0 * s, (panel_lcd_x1 - panel_lcd_x0) * s, (panel_lcd_y1 - panel_lcd_y0) * s), -2, -2);
    }

    void paint(CGContextRef c, float backing, CGRect dirty) {
        if (prefs_open) { draw_prefs(c, backing); return; }
        if (!art_layer || art_backing != backing) { render_art(c, backing); art_backing = backing; }
        set_fill(c, panel_now().panel);
        CGContextFillRect(c, CGRectMake(0, 0, width, height));
        if (art_layer) {
            CGContextSaveGState(c);
            CGContextTranslateCTM(c, 0, height);
            CGContextScaleCTM(c, 1, -1);
            CGContextDrawLayerAtPoint(c, CGPointZero, art_layer);
            CGContextRestoreGState(c);
        }
        draw_dynamic(c, backing, false, dirty);
        if (CGRectIntersectsRect(dirty, gear_box())) draw_gear(c);
    }

    // The moving parts, LCD, lamps and marks, over the static art. visible: view units; with
    // vector_lcd the LCD is drawn as dots (sharp at any magnification) instead of the cached bitmap.
    void draw_dynamic(CGContextRef c, float backing, bool vector_lcd, CGRect visible) {
        float s = sx();
        CGContextSaveGState(c);
        CGContextTranslateCTM(c, left(), 0);
        if (vector_lcd) draw_lcd_vector(c, CGRectOffset(visible, -left(), 0));
        else draw_lcd(c, backing);
        // Caps and knob faces move with their values; the photo skin has an image for each.
        if (photo_shown) draw_photo(c, CGRectOffset(CGRectInset(visible, -12, -12), -left(), 0), backing);
        else draw_moving(c, CGRectOffset(CGRectInset(visible, -12, -12), -left(), 0));
        uint8_t latches[16];
        memcpy(latches, leds_shown, sizeof latches);
        const PanelSkin& skin = panel_skins[current_skin()];
        for (const PanelLed& led : panel_leds) {
            if (!(latches[led.latch] >> led.bit & 1)) continue;
            float x = led.x, y = led.y;
            spot(x, y);
            x *= s; y *= s;
            float r = led.lamp ? 5.6f : 3.1f;
            auto ellipse = [&](float cx, float cy, float rx, float ry) { CGContextFillEllipseInRect(c, CGRectMake(cx - rx, cy - ry, rx * 2, ry * 2)); };
            CGContextSetRGBFillColor(c, skin.glow[0], skin.glow[1], skin.glow[2], 0.28f);
            ellipse(x, y, r * 1.6f * s, r * 1.6f * s);
            CGContextSetRGBFillColor(c, skin.lamp[0], skin.lamp[1], skin.lamp[2], 1.f);
            ellipse(x, y, r * s, r * s);
            CGContextSetRGBFillColor(c, skin.shine[0], skin.shine[1], skin.shine[2], 0.85f);
            ellipse(x - r * 0.29f * s, y - r * 0.32f * s, r * 0.32f * s, r * 0.25f * s);
        }
        CGContextSetRGBStrokeColor(c, 0.85f, 0.1f, 0.1f, 1);
        int count = sizeof panel_pots / sizeof panel_pots[0];
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            if (moving[i].found || photo_shown) continue;
            float value = pot_value[i] / 255.f;
            if (p.slider) {
                float y = (p.y + 44 - value * 88) * s;
                CGContextSetLineWidth(c, std::max(1.5f, 4 * s));
                CGContextMoveToPoint(c, (p.x - 12) * s, y);
                CGContextAddLineToPoint(c, (p.x + 12) * s, y);
            } else {
                float angle = (-135 + value * 270) * 3.14159265f / 180, rr = 22 * s;
                CGContextSetLineWidth(c, std::max(1.5f, 3.5f * s));
                CGContextMoveToPoint(c, p.x * s, p.y * s);
                CGContextAddLineToPoint(c, p.x * s + rr * sinf(angle), p.y * s - rr * cosf(angle));
            }
            CGContextStrokePath(c);
        }
        if (down_key >= 0) {
            const PanelKey& k = panel_keys[down_key];
            CGContextSetRGBFillColor(c, skin.lamp[0], skin.lamp[1], skin.lamp[2], 0.45f);  // in the lamps' colour
            float kx = k.x, ky = k.y;
            spot(kx, ky);
            CGContextFillEllipseInRect(c, CGRectMake((kx - 21) * s, (ky - 12) * s, 42 * s, 24 * s));
        }
        CGContextRestoreGState(c);
        if (bottom_on()) draw_bottom(c, visible, backing);
    }

    // The static art drawn as vectors, only the runs that reach `visible` (view units): for the
    // magnifier, sharp at any zoom where the cached layer would be blurred.
    void draw_static_vector(CGContextRef c, CGRect visible, float backing) {
        set_fill(c, panel_now().panel);
        CGContextFillRect(c, visible);
        if (photo_ready()) fill_surface(c, visible, 0, backing);
        float scale = art_scale();
        if (scale <= 0) return;
        CGRect art_visible = CGRectMake((visible.origin.x - left()) / scale, visible.origin.y / scale,
                                        visible.size.width / scale, visible.size.height / scale);
        CGContextSaveGState(c);
        CGContextTranslateCTM(c, left(), 0);
        CGContextScaleCTM(c, scale, scale);
        int depth = 0;
        for (auto& r : runs) {
            if (r.moving) continue;
            if (r.mode < 4 && !CGRectIntersectsRect(r.bounds, art_visible)) continue;
            draw_run(c, r, depth);
        }
        while (depth--) CGContextRestoreGState(c);
        CGContextRestoreGState(c);
        if (bottom_on() || visible.origin.x < left()) draw_panel_c(c);  // its text is the costly part: only when seen
    }

    // The LCD as one rectangle a dot, for the cells inside `visible` (units after the left shift).
    void draw_lcd_vector(CGContextRef c, CGRect visible) {
        // Not lcd_valid: a change of screen resolution clears it while the bitmap is still shown,
        // and the magnifier then showed the art's empty LCD glass, black, until the text changed.
        if (!lcd_have) return;
        float s = sx();
        float x0 = panel_lcd_x0 * s, y0 = panel_lcd_y0 * s;
        float w = (panel_lcd_x1 - panel_lcd_x0) * s, h = (panel_lcd_y1 - panel_lcd_y0) * s;
        CGRect lcd = CGRectMake(x0, y0, w, h);
        CGRect part = CGRectIntersection(lcd, visible);
        if (CGRectIsNull(part) || CGRectIsEmpty(part)) return;
        const float px = w / 240, py = h / 64, dot = 0.86f;
        const PanelSkin& skin = panel_skins[current_skin()];
        CGContextSetRGBFillColor(c, skin.gap[0] / 255.f, skin.gap[1] / 255.f, skin.gap[2] / 255.f, 1);  // the gap colour
        CGContextFillRect(c, part);
        int c0 = std::max(0, (int)((part.origin.x - x0) / px) - 1), c1 = std::min(239, (int)((CGRectGetMaxX(part) - x0) / px) + 1);
        int r0 = std::max(0, (int)((part.origin.y - y0) / py) - 1), r1 = std::min(63, (int)((CGRectGetMaxY(part) - y0) / py) + 1);
        for (int pass = 0; pass < 2; pass++) {  // unlit dots, then lit ones: two fills, not one a dot
            for (int row = r0; row <= r1; row++)
                for (int col = c0; col <= c1; col++) {
                    bool background = lcd_shown[row * 30 + (col >> 3)] & (0x80 >> (col & 7));
                    if (background != (pass == 0)) continue;
                    CGContextAddRect(c, CGRectMake(x0 + col * px, y0 + row * py, px * dot, py * dot));
                }
            if (pass == 0) CGContextSetRGBFillColor(c, skin.off[0] / 255.f, skin.off[1] / 255.f, skin.off[2] / 255.f, 1);
            else CGContextSetRGBFillColor(c, skin.on[0] / 255.f, skin.on[1] / 255.f, skin.on[2] / 255.f, 1);
            CGContextFillPath(c);
        }
    }

    // The magnifier's static art: the whole panel drawn once from the vectors at the magnifier's
    // zoom, then only copied. Redrawing the art's many layers of gradient bands at every frame
    // stalled the magnifier. About 40 MB at 2x on a Retina screen; made again when the zoom, the
    // panel size or the screen changes, and freed when the magnifier is turned off.
    CGLayerRef zoom_layer = nullptr;
    float zoom_layer_z = 0, zoom_layer_bk = 0;
    int zoom_layer_w = 0, zoom_layer_h = 0;

    void forget_zoom_layer() {
        if (zoom_layer) CGLayerRelease(zoom_layer);
        zoom_layer = nullptr;
    }

    CGLayerRef zoomed_art(CGContextRef view, float z, float bk) {
        if (zoom_layer && z == zoom_layer_z && bk == zoom_layer_bk && width == zoom_layer_w && height == zoom_layer_h) return zoom_layer;
        forget_zoom_layer();
        if (width < 8 || height < 8) return nullptr;
        zoom_layer = CGLayerCreateWithContext(view, CGSizeMake(width * z, height * z), nullptr);
        if (!zoom_layer) return nullptr;
        CGContextRef c = CGLayerGetContext(zoom_layer);
        CGContextTranslateCTM(c, 0, height * z);  // y down, as the panel
        CGContextScaleCTM(c, 1, -1);
        CGContextScaleCTM(c, z, z);
        draw_static_vector(c, CGRectMake(0, 0, width, height), bk * z);
        zoom_layer_z = z; zoom_layer_bk = bk; zoom_layer_w = width; zoom_layer_h = height;
        return zoom_layer;
    }

    // Where the control being turned is now, in view units: the magnifier follows it while it moves.
    bool drag_center(float& x, float& y) const {
        float s = sx();
        if (drag_pot >= 0) {
            const PanelPot& p = panel_pots[drag_pot];
            float value = pot_value[drag_pot] / 255.f;
            x = left() + p.x * s;
            y = p.y * s;
            if (p.slider && moving[drag_pot].found) y = ((moving[drag_pot].by0 + moving[drag_pot].by1) / 2 - value * moving[drag_pot].travel) * art_scale();
            else if (p.slider) y = (p.y + 44 - value * 88) * s;
            return true;
        }
        if (drag_dial) { x = left() + panel_dial_x * s; y = panel_dial_y * s; return true; }
        return false;
    }

    void set_pot(int i, int value) {
        value = std::max(0, std::min(255, value));
        pot_value[i] = value;
        engine.set_pot(panel_pots[i].channel, panel_pots[i].mux, value);
    }

    void mouse_down(float x, float y) {
        float s = sx();
        if (bottom_down(x / s, y / s)) return;
        float fx = (x - left()) / s, fy = y / s;
        int count = sizeof panel_pots / sizeof panel_pots[0];
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            bool hit = p.slider ? fabsf(fx - p.x) < 20 && fabsf(fy - p.y) < 62 : hypotf(fx - p.x, fy - p.y) < 30;
            if (hit) { drag_pot = i; drag_start_y = (int)y; drag_start_value = pot_value[i]; return; }
        }
        int keys = sizeof panel_keys / sizeof panel_keys[0];
        for (int i = 0; i < keys; i++) {
            const PanelKey& k = panel_keys[i];
            float kx = k.x, ky = k.y;
            spot(kx, ky);
            if (fabsf(fx - kx) < 24 && fabsf(fy - ky) < 15) {
                down_key = i;
                engine.key(k.bar, k.bit, true);
                return;
            }
        }
        if (hypotf(fx - panel_dial_x, fy - panel_dial_y) < panel_dial_r) {
            drag_dial = true;
            dial_grab = fy;  // dragged up and down, as on Windows: 10 frame units a detent
            dial_rest = 0;
        }
    }

    void mouse_move(float x, float y) {
        if (bottom_active()) { bottom_move(x / sx(), y / sx()); return; }
        if (drag_pot >= 0) set_pot(drag_pot, drag_start_value + (int)((drag_start_y - y) * 256 / std::max(60, height / 3)));
        if (drag_dial) {
            float s = sx();
            float a = y / s;
            float d = (dial_grab - a) * 1.5f;
            dial_grab = a;
            dial_angle += d;
            dial_rest += d;
            int detents = (int)(dial_rest / 15);
            if (detents) { engine.turn(detents); dial_rest -= detents * 15.f; }
        }
    }

    void mouse_up() {
        if (bottom_active()) { bottom_up(); return; }
        if (down_key >= 0) engine.key(panel_keys[down_key].bar, panel_keys[down_key].bit, false);
        down_key = drag_pot = -1;
        drag_dial = false;
    }
};

int PanelView::output_gain_db() {
    int db = gain_db.load();
    if (db < 0) { db = read_gain(); gain_db = db; }
    return db;
}
float PanelView::output_gain() { return powf(10.f, output_gain_db() / 20.f); }
bool PanelView::host_clock() { return current_host_clock(); }
bool PanelView::all_channels() { return current_all_channels(); }

// ---------------------------------------------------------------- the LCD in a window of its own

// The 240 x 64 LCD drawn as dots, as large as its window, the unit's backlight and dot colours.
@interface OB12_LCD_CLASS : NSView
- (instancetype)initWithMachine:(ob12mac::MachineRef)machine;
@property double contentAspect;  // the window's content, width over height: snapped back to it after a resize
@end

// In Logic the editor runs in a hosting process where a view's drawing is only recorded, and
// Core Animation replays it later on the GPU, on one serial queue. The panel's thousands of
// curves piled up there faster than they were replayed when the dial was turned fast, and the
// editor showed an image seconds, then minutes, old: frozen until reopened. So the views draw on
// the main thread into a bitmap of their own, and hand the system only the changed piece of it,
// a single image: cheap to replay, and a slow frame only delays the next one.
struct Canvas {
    CGContextRef bitmap = nullptr;
    size_t pw = 0, ph = 0;
    ~Canvas() { if (bitmap) CGContextRelease(bitmap); }

    void paint(NSView* view, NSRect dirty, void (^draw)(CGRect dirty)) {
        CGContextRef out = [NSGraphicsContext currentContext].CGContext;
        NSRect b = view.bounds;
        if (!out || b.size.width < 1 || b.size.height < 1) return;
        float bk = view.window ? (float)view.window.backingScaleFactor : 2.f;
        size_t w = (size_t)ceil(b.size.width * bk), h = (size_t)ceil(b.size.height * bk);
        if (!bitmap || w != pw || h != ph) {
            if (bitmap) CGContextRelease(bitmap);
            CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            bitmap = CGBitmapContextCreate(nullptr, w, h, 8, 0, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
            CGColorSpaceRelease(space);
            if (!bitmap) return;
            pw = w; ph = h;
            // A new bitmap: all of it is drawn. This call reaches the screen only inside its own dirty
            // rectangle, so when that is less than the view, the whole view is asked for once more.
            if (!NSContainsRect(dirty, b)) dispatch_async(dispatch_get_main_queue(), ^{ [view setNeedsDisplay:YES]; });
            dirty = b;
        }
        // The dirty part on whole pixels: drawn, then copied, exactly.
        long x0 = std::max(0L, (long)floor(NSMinX(dirty) * bk)), y0 = std::max(0L, (long)floor(NSMinY(dirty) * bk));
        long x1 = std::min((long)w, (long)ceil(NSMaxX(dirty) * bk)), y1 = std::min((long)h, (long)ceil(NSMaxY(dirty) * bk));
        if (x1 <= x0 || y1 <= y0) return;
        CGRect part = CGRectMake(x0 / bk, y0 / bk, (x1 - x0) / bk, (y1 - y0) / bk);

        CGContextSaveGState(bitmap);
        CGContextScaleCTM(bitmap, bk, bk);
        CGContextTranslateCTM(bitmap, 0, b.size.height);  // flipped, as the views: row 0 on top
        CGContextScaleCTM(bitmap, 1, -1);
        CGContextClipToRect(bitmap, part);
        [NSGraphicsContext saveGraphicsState];
        NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithCGContext:bitmap flipped:YES];
        draw(part);
        [NSGraphicsContext restoreGraphicsState];
        CGContextRestoreGState(bitmap);

        size_t cw = (size_t)(x1 - x0), ch = (size_t)(y1 - y0), stride = CGBitmapContextGetBytesPerRow(bitmap);
        const uint8_t* src = (const uint8_t*)CGBitmapContextGetData(bitmap);
        CFMutableDataRef bytes = CFDataCreateMutable(nullptr, (CFIndex)(cw * ch * 4));
        CFDataSetLength(bytes, (CFIndex)(cw * ch * 4));
        uint8_t* dst = CFDataGetMutableBytePtr(bytes);
        for (size_t row = 0; row < ch; row++) memcpy(dst + row * cw * 4, src + (y0 + row) * stride + x0 * 4, cw * 4);
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(bytes);
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGImageRef piece = CGImageCreate(cw, ch, 8, 32, cw * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, provider, nullptr, false, kCGRenderingIntentDefault);
        CGColorSpaceRelease(space);
        CGDataProviderRelease(provider);
        CFRelease(bytes);
        if (!piece) return;
        CGContextSaveGState(out);
        CGContextSetInterpolationQuality(out, kCGInterpolationNone);
        CGContextTranslateCTM(out, 0, CGRectGetMaxY(part));  // the view is flipped, the image is not
        CGContextScaleCTM(out, 1, -1);
        CGContextDrawImage(out, CGRectMake(part.origin.x, 0, part.size.width, part.size.height), piece);
        CGContextRestoreGState(out);
        CGImageRelease(piece);
    }
};

@implementation OB12_LCD_CLASS {
    int _skin;  // the colours last drawn
    Canvas _canvas;
    ob12mac::MachineRef _machine;
    uint8_t _bits[30 * 64];
    bool _valid;
    NSTimer* _timer;
    NSSize _before;  // the size when the live resize began
}

- (instancetype)initWithMachine:(ob12mac::MachineRef)machine {
    self = [super initWithFrame:NSMakeRect(0, 0, 100, 30)];
    if (self) {
        _machine = machine;
        memset(_bits, 0, sizeof _bits);
        _valid = false;
        __weak OB12_LCD_CLASS* weak = self;
        _timer = [NSTimer timerWithTimeInterval:1.0 / 30 repeats:YES block:^(NSTimer*) { [weak poll]; }];
        [[NSRunLoop mainRunLoop] addTimer:_timer forMode:NSRunLoopCommonModes];
    }
    return self;
}

- (void)dealloc { [_timer invalidate]; }
- (void)stop { [_timer invalidate]; _timer = nil; }

// Redrawn only when the LCD changes: drawing its 15360 dots 30 times a second for nothing took
// time from the panel and its magnifier.
- (void)poll {
    uint8_t now[30 * 64];
    if (!_machine.engine || !_machine.engine->lcd(now)) return;
    if (_valid && _skin == current_skin() && !memcmp(now, _bits, sizeof now)) return;
    _skin = current_skin();  // the colours can change with the same picture
    memcpy(_bits, now, sizeof now);
    _valid = true;
    [self setNeedsDisplay:YES];
}

// macOS does not always apply a window's aspect constraint (a plug-in in Logic's hosting process),
// so the window is brought back to the LCD's proportions when the user lets go: the side pulled
// most leads, the top edge stays put. While pulling, drawRect keeps the LCD itself undistorted.
- (void)viewWillStartLiveResize { [super viewWillStartLiveResize]; _before = self.bounds.size; }
- (void)viewDidEndLiveResize {
    [super viewDidEndLiveResize];
    [self snapToAspect];
}
- (void)snapToAspect {
    NSWindow* win = self.window;
    double a = self.contentAspect;
    if (!win || a <= 0) return;
    NSRect inner = [win contentRectForFrameRect:win.frame];
    if (fabs(inner.size.width / inner.size.height - a) < 0.005) return;
    double dw = fabs(inner.size.width - _before.width), dh = fabs(inner.size.height - _before.height) * a;
    double top = NSMaxY(inner);
    if (dw >= dh) inner.size.height = inner.size.width / a;
    else inner.size.width = inner.size.height * a;
    inner.origin.y = top - inner.size.height;
    [win setFrame:[win frameRectForContentRect:inner] display:YES animate:NO];
}
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty {
    __weak __typeof(self) me = self;
    _canvas.paint(self, dirty, ^(CGRect part) { [me paintDirty:part]; });
}
- (BOOL)isOpaque { return YES; }

- (void)paintDirty:(NSRect)dirty {
    CGContextRef c = [NSGraphicsContext currentContext].CGContext;
    NSRect b = self.bounds;
    CGContextSetRGBFillColor(c, 0.05f, 0.05f, 0.06f, 1);  // the bezel
    CGContextFillRect(c, b);
    // The LCD at its own proportions, centred: never stretched, whatever the window's shape.
    const float lcd_aspect = (panel_lcd_x1 - panel_lcd_x0) / (panel_lcd_y1 - panel_lcd_y0);
    float m = (float)std::min(b.size.width, b.size.height) * 0.07f;
    CGRect room = CGRectInset(b, m, m);
    float w = (float)room.size.width, h = (float)room.size.height;
    if (w / h > lcd_aspect) w = h * lcd_aspect; else h = w / lcd_aspect;
    CGRect lcd = CGRectMake(room.origin.x + (room.size.width - w) / 2, room.origin.y + (room.size.height - h) / 2, w, h);
    const PanelSkin& skin = panel_skins[current_skin()];
    CGContextSetRGBFillColor(c, skin.gap[0] / 255.f, skin.gap[1] / 255.f, skin.gap[2] / 255.f, 1);  // the gap between dots
    CGContextFillRect(c, lcd);
    if (!_valid) return;
    const float px = (float)lcd.size.width / 240, py = (float)lcd.size.height / 64, dot = 0.86f;
    for (int pass = 0; pass < 2; pass++) {  // unlit dots, then lit ones
        for (int row = 0; row < 64; row++)
            for (int col = 0; col < 240; col++) {
                bool background = _bits[row * 30 + (col >> 3)] & (0x80 >> (col & 7));
                if (background != (pass == 0)) continue;
                CGContextAddRect(c, CGRectMake(lcd.origin.x + col * px, lcd.origin.y + row * py, px * dot, py * dot));
            }
        if (pass == 0) CGContextSetRGBFillColor(c, skin.off[0] / 255.f, skin.off[1] / 255.f, skin.off[2] / 255.f, 1);
        else CGContextSetRGBFillColor(c, skin.on[0] / 255.f, skin.on[1] / 255.f, skin.on[2] / 255.f, 1);
        CGContextFillPath(c);
    }
}

@end

// ---------------------------------------------------------------- the program browser

namespace {

// The 256 programs in the Master's flash: 158 bytes each from 0xD0000, the name first (12 chars).
// A-001 to A-128 are 0 to 127, B-001 to B-128 are 128 to 255.
const uint32_t program_base = 0xd0000, program_size = 158;
const int program_count = 256;

std::vector<std::string> program_names(Engine& engine) {
    std::vector<std::string> names(program_count);
    for (int i = 0; i < program_count; i++) {
        uint8_t raw[12] = {};
        engine.read_flash(program_base + i * program_size, raw, sizeof raw);
        std::string n;
        for (uint8_t c : raw) n += (c >= 0x20 && c < 0x7f) ? (char)c : ' ';
        while (!n.empty() && n.back() == ' ') n.pop_back();
        names[i] = n;
    }
    return names;
}

// The program on the LCD's PLAY PROGRAM page, read off its second line ("A-001"), or -1. The
// letter and digits are 5 x 7 cells at x 8 (bank), 20, 26, 32 from row 16; as the LCD shows them.
int lcd_pixel(const uint8_t* bm, int x, int y) { return !((bm[y * 30 + x / 8] >> (7 - x % 8)) & 1); }
uint64_t lcd_cell(const uint8_t* bm, int x0) {
    uint64_t v = 0;
    for (int r = 0; r < 7; r++)
        for (int k = 0; k < 5; k++) v = (v << 1) | (uint64_t)lcd_pixel(bm, x0 + k, 16 + r);
    return v;
}
uint64_t lcd_region_hash(const uint8_t* bm, int y0, int y1, int x0, int x1) {
    uint64_t h = 1469598103934665603ull;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) { h ^= (uint64_t)((bm[y * 30 + x / 8] >> (7 - x % 8)) & 1); h *= 1099511628211ull; }
    return h;
}
bool on_play_page(const uint8_t* bm) {
    return lcd_region_hash(bm, 2, 8, 98, 178) == 0x313283677a2a2c20ull;  // "PLAY PROGRAM"
}
int program_on_lcd(const uint8_t* bm) {
    if (!on_play_page(bm)) return -1;
    static const uint64_t digits[10] = {0x3a33ae62eull, 0x11842108eull, 0x3a211111full, 0x7c441062eull, 0x08ca97c42ull,
                                        0x7e1e0862eull, 0x1910f462eull, 0x7c2222108ull, 0x3a317462eull, 0x3a317844cull};
    uint64_t letter = lcd_cell(bm, 8);
    int bank = letter == 0x3a318fe31ull ? 0 : letter == 0x7a31f463eull ? 1 : -1;
    if (bank < 0) return -1;
    int number = 0;
    for (int x : {20, 26, 32}) {
        uint64_t c = lcd_cell(bm, x);
        int d = -1;
        for (int i = 0; i < 10; i++) if (digits[i] == c) d = i;
        if (d < 0) return -1;
        number = number * 10 + d;
    }
    if (number < 1 || number > 128) return -1;
    return bank * 128 + number - 1;
}

// Search. Names and words are folded (letters and digits, lower case). When some names hold every
// word of the search, those are the matches; when none does, the names that hold each word with a
// slip or two (a letter missing, added, changed or swapped: "eddy" finds "Edy's Lead") are.
std::string fold_name(const std::string& s) {
    std::string out;
    for (unsigned char c : s) if (isalnum(c)) out += (char)tolower(c);
    return out;
}

// The fewest edits that turn the word into some part of the text (Damerau-Levenshtein, the word
// free to start and end anywhere in the text).
int near_distance(const std::string& word, const std::string& text) {
    int m = (int)word.size(), n = (int)text.size();
    if (!m) return 0;
    std::vector<std::vector<int>> d(m + 1, std::vector<int>(n + 1, 0));
    for (int i = 1; i <= m; i++) d[i][0] = i;
    for (int i = 1; i <= m; i++)
        for (int j = 1; j <= n; j++) {
            int v = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (word[i - 1] == text[j - 1] ? 0 : 1)});
            if (i > 1 && j > 1 && word[i - 1] == text[j - 2] && word[i - 2] == text[j - 1]) v = std::min(v, d[i - 2][j - 2] + 1);
            d[i][j] = v;
        }
    int best = m;
    for (int j = 0; j <= n; j++) best = std::min(best, d[m][j]);
    return best;
}

int slips_allowed(size_t length) { return length <= 3 ? 0 : length <= 6 ? 1 : 2; }

bool name_matches(const std::vector<std::string>& words, const std::string& folded, bool near) {
    for (const std::string& w : words)
        if (near ? near_distance(w, folded) > slips_allowed(w.size()) : folded.find(w) == std::string::npos) return false;
    return true;
}

}  // namespace

// The programs as a grid over the panel: bank A on the left, bank B on the right, 8 x 16 each.
// A click loads the program, a double click loads it and closes the grid (the panel types its number on the unit's keypad); the search field
// dims the programs whose names do not match.
@interface OB12_BROWSER_CLASS : NSView <NSSearchFieldDelegate>
@property (nonatomic, copy) void (^pick)(int index);
@property (nonatomic, copy) void (^close)(void);
- (void)setNames:(const std::vector<std::string>&)names;
- (void)setCurrent:(int)index;
- (void)setNote:(NSString*)note;
@end

@implementation OB12_BROWSER_CLASS {
    std::vector<std::string> _names;
    CGFloat _longest;          // the longest name's width at 10 points
    std::vector<char> _match;  // per program, for the search as typed
    bool _near;                // the matches are close ones, not exact
    int _current, _hover, _pressed;
    int _selected;  // the keyboard's cell: arrows move it and load the program there
    NSSearchField* _search;
    NSButton* _done;
    int _bank;                 // the bank on screen, 0 A, 1 B
    NSString* _note;
}

static const CGFloat browser_bar = 34, browser_head = 18;

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _current = _hover = _pressed = _selected = -1;
        _search = [[NSSearchField alloc] initWithFrame:NSMakeRect(0, 0, 220, 22)];
        _search.placeholderString = @"Search programs";
        _search.sendsSearchStringImmediately = YES;
        _search.target = self;
        _search.action = @selector(searched:);
        _search.delegate = self;
        _search.controlSize = NSControlSizeSmall;
        _search.font = [NSFont systemFontOfSize:[NSFont systemFontSizeForControlSize:NSControlSizeSmall]];
        [self addSubview:_search];
        _done = [NSButton buttonWithTitle:@"Done" target:self action:@selector(closed:)];
        _done.bezelStyle = NSBezelStyleRounded;
        _done.controlSize = NSControlSizeSmall;
        _done.font = _search.font;
        _done.keyEquivalent = @"\e";
        [_done sizeToFit];
        [self addSubview:_done];
        self.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        [self layoutBar];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self layoutBar];
}

- (void)layoutBar {
    NSSize d = _done.frame.size;
    [_done setFrameOrigin:NSMakePoint(self.bounds.size.width - d.width - 10, (browser_bar - d.height) / 2)];
    [_search setFrameOrigin:NSMakePoint(NSMinX(_done.frame) - _search.frame.size.width - 12, (browser_bar - 22) / 2)];
}

// The two banks as tabs in the bar, right of the title.
- (NSRect)bankTab:(int)bank { return NSMakeRect(92 + bank * 126, (browser_bar - 26) / 2, 118, 26); }
- (void)showBank:(int)bank {
    if (bank == _bank || bank < 0 || bank > 1) return;
    _bank = bank;
    _hover = _pressed = -1;
    [self setNeedsDisplay:YES];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea* a in self.trackingAreas) [self removeTrackingArea:a];
    [self addTrackingArea:[[NSTrackingArea alloc] initWithRect:NSZeroRect
                                                       options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect
                                                         owner:self userInfo:nil]];
}

- (void)setNames:(const std::vector<std::string>&)names {
    if (names == _names) return;
    _names = names;
    _longest = 0;
    NSDictionary* ten = @{NSFontAttributeName: [NSFont systemFontOfSize:10]};
    for (const std::string& n : _names)
        if (NSString* s = [NSString stringWithUTF8String:n.c_str()]) _longest = std::max(_longest, [s sizeWithAttributes:ten].width);
    [self search];
    [self setNeedsDisplay:YES];
}
- (void)setCurrent:(int)index {
    if (index == _current) return;
    _current = index;
    if (_selected < 0) _selected = index;
    if (index >= 0 && index < program_count) [self showBank:index / 128];  // the bank of the program in use
    [self setNeedsDisplay:YES];
}

// ---- the keyboard: arrows move through the grid as it is drawn and load the program they land
// on (only programs the search shows); Return loads and closes. In the search field, Up, Down and
// Return go to the grid; Left and Right stay with the text.

- (BOOL)acceptsFirstResponder { return YES; }

- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    [self.window makeFirstResponder:self];
}

- (void)move:(int)dx dy:(int)dy {
    int from = _selected >= 0 ? _selected : _current >= 0 ? _current : 0;
    int gx = (from / 128) * 8 + (from % 128) / 16, gy = from % 16;  // grid column 0-15, row 0-15
    for (int step = 0; step < 256; step++) {
        gx += dx;
        gy += dy;
        if (gy < 0) { gy = 15; gx--; }   // up from the top: the bottom of the column before
        if (gy > 15) { gy = 0; gx++; }   // down from the bottom: the top of the next column
        if (gx < 0 || gx > 15) return;
        int index = (gx / 8) * 128 + (gx % 8) * 16 + gy;
        if (![self matches:index]) continue;
        int was = _selected;
        _selected = index;
        [self showBank:index / 128];
        if (was >= 0) [self setNeedsDisplayInRect:NSInsetRect([self cell:was], -2, -2)];
        [self setNeedsDisplayInRect:NSInsetRect([self cell:index], -2, -2)];
        if (self.pick) self.pick(index);
        return;
    }
}

- (void)enter {
    int index = _selected >= 0 ? _selected : _current;
    if (index >= 0 && index != _current && self.pick) self.pick(index);
    if (self.close) self.close();
}

- (void)keyDown:(NSEvent*)event {
    switch (event.keyCode) {
    case 123: [self move:-1 dy:0]; return;  // left
    case 124: [self move:1 dy:0]; return;   // right
    case 125: [self move:0 dy:1]; return;   // down
    case 126: [self move:0 dy:-1]; return;  // up
    case 36: case 76: [self enter]; return; // return, enter
    case 53: if (self.close) self.close(); return;  // escape
    }
    // Typing starts a search.
    NSString* typed = event.characters;
    if (typed.length && [typed characterAtIndex:0] >= 0x20 && !(event.modifierFlags & NSEventModifierFlagCommand)) {
        [self.window makeFirstResponder:_search];
        [_search.currentEditor insertText:typed];
        return;
    }
    [super keyDown:event];
}

- (BOOL)control:(NSControl*)control textView:(NSTextView*)view doCommandBySelector:(SEL)command {
    if (command == @selector(moveDown:)) { [self.window makeFirstResponder:self]; [self move:0 dy:1]; return YES; }
    if (command == @selector(moveUp:)) { [self.window makeFirstResponder:self]; [self move:0 dy:-1]; return YES; }
    if (command == @selector(insertNewline:)) {
        // the first program the search shows, unless one is chosen already among them
        if (_selected < 0 || ![self matches:_selected])
            for (int i = 0; i < program_count; i++) if ([self matches:i]) { _selected = i; break; }
        [self enter];
        return YES;
    }
    return NO;
}
- (void)setNote:(NSString*)note {
    if (note == _note || [note isEqualToString:_note]) return;
    _note = note;
    [self setNeedsDisplay:YES];
}
- (void)searched:(id)sender {
    [self search];
    [self setNeedsDisplay:YES];
}

- (void)search {
    std::string q = _search ? std::string(_search.stringValue.UTF8String ?: "") : "";
    _match.assign(program_count, 1);
    _near = false;
    std::vector<std::string> words;
    size_t p = 0;
    while (p < q.size()) {
        size_t e = q.find(' ', p);
        if (e == std::string::npos) e = q.size();
        std::string w = fold_name(q.substr(p, e - p));
        if (!w.empty()) words.push_back(w);
        p = e + 1;
    }
    if (words.empty()) return;
    std::vector<std::string> folded(program_count);
    for (int i = 0; i < program_count; i++) {
        char number[8];
        snprintf(number, sizeof number, "%c%03d ", i < 128 ? 'a' : 'b', i % 128 + 1);
        folded[i] = number + fold_name(i < (int)_names.size() ? _names[i] : "");  // "a001obfatpad"
    }
    int found = 0;
    for (int i = 0; i < program_count; i++) found += (_match[i] = name_matches(words, folded[i], false));
    if (!found) {
        _near = true;
        for (int i = 0; i < program_count; i++) _match[i] = name_matches(words, folded[i], true);
    }
    // With every match in the other bank, that bank comes on screen.
    int here = 0, there = 0;
    for (int i = 0; i < program_count; i++) if (_match[i]) (i / 128 == _bank ? here : there)++;
    if (!here && there) [self showBank:1 - _bank];
}
- (void)closed:(id)sender { if (self.close) self.close(); }

- (NSRect)cell:(int)index {
    CGFloat top = browser_bar + browser_head, w = self.bounds.size.width, h = self.bounds.size.height - top - 4;
    int bank = index / 128, i = index % 128, col = i / 16, row = i % 16;
    if (bank != _bank) return NSZeroRect;  // one bank at a time
    CGFloat cw = (w - 20) / 8.0, ch = h / 16.0;
    CGFloat x = 10 + col * cw;
    return NSMakeRect(x, top + row * ch, cw - 2, ch - 1);
}

- (int)indexAt:(NSPoint)p {
    for (int i = 0; i < program_count; i++)
        if (NSPointInRect(p, [self cell:i])) return i;
    return -1;
}

- (bool)matches:(int)index {
    return index < 0 || index >= (int)_match.size() || _match[index];
}

- (void)drawRect:(NSRect)dirty {
    NSRect b = self.bounds;
    [[NSColor colorWithSRGBRed:0.09 green:0.10 blue:0.14 alpha:1] setFill];
    NSRectFill(dirty);
    // the bar
    NSDictionary* title = @{NSFontAttributeName: [NSFont boldSystemFontOfSize:13], NSForegroundColorAttributeName: NSColor.whiteColor};
    [@"Browser" drawAtPoint:NSMakePoint(12, (browser_bar - 16) / 2) withAttributes:title];
    NSString* now = _current >= 0 && _current < (int)_names.size()
        ? [NSString stringWithFormat:@"%c-%03d  %s", _current < 128 ? 'A' : 'B', _current % 128 + 1, _names[_current].c_str()]
        : @"";
    NSString* line = _note ?: (_near ? @"No exact match: close matches" : now);
    NSDictionary* info = @{NSFontAttributeName: [NSFont systemFontOfSize:12],
                           NSForegroundColorAttributeName: _note ? NSColor.systemOrangeColor : NSColor.secondaryLabelColor};
    // Only when it fits between the tabs and the search field.
    CGFloat lineX = NSMaxX([self bankTab:1]) + 16;
    if (lineX + [line sizeWithAttributes:info].width + 12 <= NSMinX(_search.frame))
        [line drawAtPoint:NSMakePoint(lineX, (browser_bar - 15) / 2) withAttributes:info];
    for (int bank = 0; bank < 2; bank++) {
        NSRect tab = [self bankTab:bank];
        bool on = bank == _bank;
        [(on ? [NSColor colorWithSRGBRed:0.965 green:0.769 blue:0.086 alpha:1] : [NSColor colorWithWhite:0.20 alpha:1]) setFill];
        [[NSBezierPath bezierPathWithRoundedRect:tab xRadius:5 yRadius:5] fill];
        if (!on) {
            [[NSColor colorWithWhite:0.42 alpha:1] setStroke];
            NSBezierPath* edge = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(tab, 0.5, 0.5) xRadius:5 yRadius:5];
            edge.lineWidth = 1;
            [edge stroke];
        }
        NSDictionary* ta = @{NSFontAttributeName: [NSFont boldSystemFontOfSize:14],
                             NSForegroundColorAttributeName: on ? [NSColor colorWithWhite:0.08 alpha:1] : [NSColor colorWithWhite:0.92 alpha:1]};
        NSString* name = bank ? @"BANK B" : @"BANK A";
        NSSize ts = [name sizeWithAttributes:ta];
        [name drawAtPoint:NSMakePoint(NSMidX(tab) - ts.width / 2, NSMidY(tab) - ts.height / 2) withAttributes:ta];
    }
    // the bank headings
    NSDictionary* head = @{NSFontAttributeName: [NSFont systemFontOfSize:10 weight:NSFontWeightSemibold],
                           NSForegroundColorAttributeName: NSColor.tertiaryLabelColor};
    [(_bank ? @"BANK B" : @"BANK A") drawAtPoint:NSMakePoint(NSMinX([self cell:_bank * 128]), browser_bar + 2) withAttributes:head];
    // the cells
    CGFloat ch = [self cell:_bank * 128].size.height;
    CGFloat size = std::clamp(ch * 0.55, 8.0, 14.0);
    // The text shrinks until the longest name fits its cell beside the number, down to 7 points.
    if (_longest > 0) {
        CGFloat digits = [@"000" sizeWithAttributes:@{NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:8.5 weight:NSFontWeightRegular]}].width;
        size = std::max(7.0, std::min(size, ([self cell:_bank * 128].size.width - 16) * 10 / (_longest + digits)));
    }
    NSFont* nameFont = [NSFont systemFontOfSize:size];
    NSFont* numberFont = [NSFont monospacedDigitSystemFontOfSize:size * 0.85 weight:NSFontWeightRegular];
    NSMutableParagraphStyle* clip = [[NSMutableParagraphStyle alloc] init];
    clip.lineBreakMode = NSLineBreakByTruncatingTail;
    for (int i = 0; i < program_count; i++) {
        NSRect r = [self cell:i];
        if (!NSIntersectsRect(r, dirty)) continue;
        bool match = [self matches:i];
        NSColor* fill = i == _current ? [NSColor colorWithSRGBRed:0.18 green:0.33 blue:0.80 alpha:1]
                      : i == _pressed ? [NSColor colorWithWhite:0.32 alpha:1]
                      : i == _hover && match ? [NSColor colorWithWhite:0.22 alpha:1]
                      : [NSColor colorWithWhite:0.13 alpha:1];
        [fill setFill];
        [[NSBezierPath bezierPathWithRoundedRect:r xRadius:3 yRadius:3] fill];
        if (i == _selected && i != _current) {  // where the keyboard is, while the program loads
            [[NSColor colorWithSRGBRed:0.45 green:0.60 blue:1.0 alpha:1] setStroke];
            NSBezierPath* ring = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(r, 1, 1) xRadius:3 yRadius:3];
            ring.lineWidth = 2;
            [ring stroke];
        }
        CGFloat alpha = match ? 1 : 0.22;
        NSString* number = [NSString stringWithFormat:@"%03d", i % 128 + 1];
        NSDictionary* na = @{NSFontAttributeName: numberFont, NSForegroundColorAttributeName: [NSColor colorWithWhite:0.55 alpha:alpha]};
        NSSize ns = [number sizeWithAttributes:na];
        [number drawAtPoint:NSMakePoint(NSMinX(r) + 4, NSMidY(r) - ns.height / 2) withAttributes:na];
        if (i < (int)_names.size()) {
            NSString* name = [NSString stringWithUTF8String:_names[i].c_str()];
            NSDictionary* ta = @{NSFontAttributeName: nameFont, NSForegroundColorAttributeName: [NSColor colorWithWhite:0.95 alpha:alpha],
                                 NSParagraphStyleAttributeName: clip};
            CGFloat x = NSMinX(r) + 8 + ns.width;
            NSSize ts = [name sizeWithAttributes:ta];
            [name drawInRect:NSMakeRect(x, NSMidY(r) - ts.height / 2, NSMaxX(r) - x - 3, ts.height) withAttributes:ta];
        }
    }
}

- (void)mouseMoved:(NSEvent*)event {
    int i = [self indexAt:[self convertPoint:event.locationInWindow fromView:nil]];
    if (i == _hover) return;
    if (_hover >= 0) [self setNeedsDisplayInRect:[self cell:_hover]];
    _hover = i;
    if (_hover >= 0) [self setNeedsDisplayInRect:[self cell:_hover]];
}
- (void)mouseExited:(NSEvent*)event {
    if (_hover >= 0) [self setNeedsDisplayInRect:[self cell:_hover]];
    _hover = -1;
}
- (void)mouseDown:(NSEvent*)event {
    NSPoint at = [self convertPoint:event.locationInWindow fromView:nil];
    for (int bank = 0; bank < 2; bank++)
        if (NSPointInRect(at, [self bankTab:bank])) { [self showBank:bank]; return; }
    _pressed = [self indexAt:[self convertPoint:event.locationInWindow fromView:nil]];
    if (_pressed >= 0) [self setNeedsDisplayInRect:[self cell:_pressed]];
}
- (void)mouseUp:(NSEvent*)event {
    int i = [self indexAt:[self convertPoint:event.locationInWindow fromView:nil]];
    int was = _pressed;
    _pressed = -1;
    if (was >= 0) [self setNeedsDisplayInRect:[self cell:was]];
    if (i < 0 || i != was) return;
    // One click loads the program and leaves the grid open, to try the next; a double click
    // (its second click) closes the grid on the program the first one loaded.
    _selected = i;
    [self.window makeFirstResponder:self];
    if (event.clickCount >= 2) { if (self.close) self.close(); }
    else if (self.pick) self.pick(i);
}
- (void)scrollWheel:(NSEvent*)event {}  // not the dial underneath

@end

// ---------------------------------------------------------------- the NSView

@interface OB12_PANEL_CLASS : NSView <NSWindowDelegate>
- (instancetype)initWithMachine:(ob12mac::MachineRef)machine;
- (float)aspect;
// With a request set, the size menu asks the owner for the new width instead of resizing the view.
- (void)setWidthRequest:(std::function<void(int)>)request;
- (void)setClockTick:(std::function<void()>)tick;
@end

@implementation OB12_PANEL_CLASS {
    Canvas _canvas;
    ob12mac::MachineRef _machine;
    std::unique_ptr<PanelArt> _art;
    NSTimer* _timer;
    std::function<void(int)> _widthRequest;
    std::function<void()> _clockTick;
    int _skinShown;       // the colours last drawn
    LoupeSettings _loupe;
    NSPoint _mouse;          // the pointer, view units
    BOOL _mouseInside;
    NSButton* _loupeButton;
    NSTrackingArea* _tracking;
    NSButton* _lcdButton;
    NSSegmentedControl* _programStep;  // previous / next program: one detent of the data dial
    NSButton* _browserButton;
    NSButton* _settingsButton;  // the preferences page, beside the program buttons
    OB12_BROWSER_CLASS* _browser;
    std::vector<std::pair<int, int>> _keys;  // keypad presses still to make: (bar, bit)
    int _nextProgram;                        // asked for while the last was still being typed
    int _keyPhase;                           // frames left in the current press (down, then up)
    bool _keyDown;
    int _noteFrames;
    NSSegmentedControl* _zoomPick;  // the magnifier's zoom and size, in the strip: no menu needed
    NSSegmentedControl* _sizePick;
    NSPanel* _lcdWindow;
    BOOL _lcdWanted;      // the user's choice, kept: the window comes back with the editor
    BOOL _closingForGood; // the editor goes away: closing the window is not the user turning it off
    id _activationObserver;
    BOOL _dirty;          // something changed: the next frame redraws the whole panel
    BOOL _gripDrag;       // the grip at the bar's right end is being pulled
    CGFloat _gripFromX;   // the mouse on screen and the width when the pull began
    int _gripFromWidth;
    long _tick;
    BOOL _wasShown;       // the view was on screen at the last tick
    long _shownAt;        // the tick it came back on screen
    CGRect _lastLoupe;    // where the magnifier is drawn, with its shadow (empty: nowhere)
    CGPoint _loupeAt;     // its centre, decided by the clock
    CGRect _partDirty;    // controls that moved since the last frame (null: none)
    float _ppm;           // points per millimetre of the screen below, kept
    NSScreen* _ppmScreen;
    pid_t _hostPid;       // the app that was in front when the editor opened: the host (Logic)
    double _lcdAspect;    // the LCD window's content, width over height
}

- (float)aspect { return _art->aspect(); }
- (void)setWidthRequest:(std::function<void(int)>)request { _widthRequest = std::move(request); }
- (void)setClockTick:(std::function<void()>)tick { _clockTick = std::move(tick); }

- (instancetype)initWithMachine:(ob12mac::MachineRef)machine {
    std::unique_ptr<PanelArt> art(new PanelArt(*machine.engine));
    art->load(ob12mac::rom_folder() + "/panel.ob12p");
    art->find_moving();
    art->find_dial();
    art->find_skin();
    art->recolour();  // after the finders: they know the parts by the art's own colours
    art->photo_state = photo_on();
    art->bottom_shown = bottom_on();
    art->build_paths();
    if (const char* page = getenv("OB12_PANEL_PREFS")) art->prefs_open = true;  // study: a picture of the preferences page
    if (const char* n = getenv("OB12_PANEL_SHOT_NOTE")) { art->kb_note = atoi(n) & 127; art->kb_travel[art->kb_note] = 1; art->kb_frozen = true; }  // study: this note shown as held
    int w = load_width();
    int h = (int)lroundf(w / art->aspect());
    self = [super initWithFrame:NSMakeRect(0, 0, w, h + strip_height)];
    if (self) {
        _machine = machine;
        _art = std::move(art);
        _art->width = w;
        _art->height = h;
        _loupe = load_loupe();
        NSImage* glass = [NSImage imageWithSystemSymbolName:@"magnifyingglass" accessibilityDescription:@"Magnifier"];
        _loupeButton = [NSButton buttonWithTitle:@"Magnifier" image:glass target:self action:@selector(toggleLoupe:)];
        [_loupeButton setButtonType:NSButtonTypePushOnPushOff];
        _loupeButton.bezelStyle = NSBezelStyleRounded;
        _loupeButton.controlSize = NSControlSizeSmall;
        _loupeButton.font = [NSFont systemFontOfSize:[NSFont systemFontSizeForControlSize:NSControlSizeSmall]];
        _loupeButton.imagePosition = NSImageLeading;
        _loupeButton.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
        _loupeButton.toolTip = @"Magnifier: hover over the panel to enlarge it. Right click for zoom and size.";
        _loupeButton.state = _loupe.on ? NSControlStateValueOn : NSControlStateValueOff;
        [_loupeButton sizeToFit];
        [self addSubview:_loupeButton];
        NSImage* screen = [NSImage imageWithSystemSymbolName:@"display" accessibilityDescription:@"LCD window"];
        _lcdButton = [NSButton buttonWithTitle:@"LCD ×2" image:screen target:self action:@selector(toggleLCD:)];
        [_lcdButton setButtonType:NSButtonTypePushOnPushOff];
        _lcdButton.bezelStyle = NSBezelStyleRounded;
        _lcdButton.controlSize = NSControlSizeSmall;
        _lcdButton.font = _loupeButton.font;
        _lcdButton.imagePosition = NSImageLeading;
        _lcdButton.appearance = _loupeButton.appearance;
        _lcdButton.toolTip = @"The LCD in a window of its own, twice its size on the panel. Resize the window to taste.";
        _lcdWanted = load_lcd_window();
        _lcdButton.state = _lcdWanted ? NSControlStateValueOn : NSControlStateValueOff;
        [_lcdButton sizeToFit];
        [self addSubview:_lcdButton];
        _programStep = [NSSegmentedControl segmentedControlWithLabels:@[@"◀ Prev", @"Next ▶"] trackingMode:NSSegmentSwitchTrackingMomentary target:self action:@selector(programStepped:)];
        _programStep.controlSize = NSControlSizeSmall;
        _programStep.font = _loupeButton.font;
        _programStep.appearance = _loupeButton.appearance;
        _programStep.toolTip = @"Previous or next program: one step of the data dial (on the PLAY PROGRAM page, the program).";
        [self addSubview:_programStep];
        NSImage* list = [NSImage imageWithSystemSymbolName:@"list.bullet.rectangle" accessibilityDescription:@"Browser"];
        _browserButton = [NSButton buttonWithTitle:@"Browser" image:list target:self action:@selector(toggleBrowser:)];
        [_browserButton setButtonType:NSButtonTypePushOnPushOff];
        _browserButton.bezelStyle = NSBezelStyleRounded;
        _browserButton.controlSize = NSControlSizeSmall;
        _browserButton.font = _loupeButton.font;
        _browserButton.imagePosition = NSImageLeading;
        _browserButton.appearance = _loupeButton.appearance;
        _browserButton.toolTip = @"All 256 programs: click one to try it, double-click to load it and close the list.";
        [_browserButton sizeToFit];
        [self addSubview:_browserButton];
        NSImage* gear = [NSImage imageWithSystemSymbolName:@"gearshape" accessibilityDescription:@"Settings"];
        _settingsButton = [NSButton buttonWithTitle:@"Settings" image:gear target:self action:@selector(togglePrefs:)];
        _settingsButton.bezelStyle = NSBezelStyleRounded;
        _settingsButton.controlSize = NSControlSizeSmall;
        _settingsButton.font = _loupeButton.font;
        _settingsButton.imagePosition = NSImageLeading;
        _settingsButton.appearance = _loupeButton.appearance;
        _settingsButton.toolTip = @"Panel, display, output gain, size, keyboard section, host tempo, files and memory.";
        [_settingsButton sizeToFit];
        [self addSubview:_settingsButton];
        _zoomPick = [NSSegmentedControl segmentedControlWithLabels:@[@"×1.5", @"×2", @"×2.5"] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(zoomPicked:)];
        _sizePick = [NSSegmentedControl segmentedControlWithLabels:@[@"3 cm", @"3.5 cm", @"4 cm", @"5 cm"] trackingMode:NSSegmentSwitchTrackingSelectOne target:self action:@selector(sizePicked:)];
        for (NSSegmentedControl* pick in @[_zoomPick, _sizePick]) {
            pick.controlSize = NSControlSizeSmall;
            pick.font = _loupeButton.font;
            pick.appearance = _loupeButton.appearance;
            [self addSubview:pick];
        }
        _zoomPick.toolTip = @"Magnifier zoom";
        _sizePick.toolTip = @"Magnifier diameter on the screen";
        [self showLoupePicks];
        [self placeStrip];
        _partDirty = CGRectNull;
        __weak OB12_PANEL_CLASS* weak = self;
        _timer = [NSTimer timerWithTimeInterval:1.0 / 60 repeats:YES block:^(NSTimer*) { [weak clockTick]; }];
        [[NSRunLoop mainRunLoop] addTimer:_timer forMode:NSRunLoopCommonModes];
    }
    return self;
}

// The only place the whole panel is redrawn: at most 60 times a second while something moves,
// 30 otherwise (the LCD and the lamps). Mouse, wheel and dial events only mark the panel dirty;
// redrawing at their own rate (up to 120 a second) piled up and froze the editor.
- (void)clockTick {
    if (_skinShown != current_skin()) { _skinShown = current_skin(); _dirty = YES; }
    // The panel's colours, the photo skin and the keyboard section, chosen in any open panel.
    int changed = _art->settings_changed();
    if (changed) _dirty = YES;
    if (changed & 2) [self fitWidth:_art->width];  // the view grows or shrinks by the keyboard section
    CGRect keys = _art->step_keys();
    if (!CGRectIsNull(keys)) _partDirty = CGRectUnion(_partDirty, keys);
    _tick++;
    if (_clockTick) _clockTick();
    // Back on screen after the host hid the window, another window covered it or the app was left and
    // come back to: the system can show the view without asking it to draw, and only the pieces that
    // change (the lamps) would appear, the rest staying blank (seen in Ableton Live). So the whole view
    // is drawn when it comes back, twice more shortly after, and once a second while it is shown.
    BOOL shown = self.window && self.window.isVisible && (self.window.occlusionState & NSWindowOcclusionStateVisible) && !self.isHiddenOrHasHiddenAncestor;
    if (shown && !_wasShown) _shownAt = _tick;
    _wasShown = shown;
    if (shown && (_tick == _shownAt || _tick == _shownAt + 6 || _tick == _shownAt + 30 || _tick % 60 == 0)) _dirty = YES;
    [self pressKeys];
    if (_browser && _tick % 6 == 0) [self refreshBrowser];
    bool lcd = _art->poll_lcd();
    CGRect lamps = _art->poll_leds();
    bool leds = !CGRectIsNull(lamps);
    if (_art->prefs_open) {  // the page changes only with a click
        if (_dirty) [self setNeedsDisplay:YES];
        _dirty = NO;
        _partDirty = CGRectNull;
        _lastLoupe = CGRectZero;
        return;
    }
    CGRect area = CGRectZero;
    if (_loupe.on) {
        NSPoint at = self.window ? [self convertPoint:self.window.mouseLocationOutsideOfEventStream fromView:nil] : _mouse;
        BOOL inside = self.window && self.window.isVisible && NSPointInRect(at, NSMakeRect(0, 0, _art->width, _art->height));
        // Only where the panel itself is under the pointer: not under another window that covers it
        // (a settings window, the LCD window, another app).
        if (inside && [NSWindow windowNumberAtPoint:NSEvent.mouseLocation belowWindowWithWindowNumber:0] != self.window.windowNumber)
            inside = NO;
        if (_browser) inside = NO;  // the program grid covers the panel
        float cx = (float)at.x, cy = (float)at.y;
        bool dragging = _art->drag_center(cx, cy);
        if (dragging || inside) {
            const float r = std::max(20.f, _loupe.mm * [self pointsPerMillimetre] / 2);
            area = CGRectMake(cx - r - 16, cy - r - 16, 2 * r + 32, 2 * r + 32);
            _loupeAt = CGPointMake(cx, cy);
        }
    }
    // Only what changed is redrawn: the whole panel when a control or a lamp did, the LCD when it
    // did, the magnifier where it was and where it goes. A full redraw at every pointer move kept
    // the main thread busy and Logic stalled.
    if (_dirty) [self setNeedsDisplay:YES];
    else {
        bool part = !CGRectIsNull(_partDirty) && !CGRectIsEmpty(_partDirty);
        if (part) [self setNeedsDisplayInRect:_partDirty];
        if (leds) { [self setNeedsDisplayInRect:lamps]; part = true; }
        if (lcd) [self setNeedsDisplayInRect:_art->lcd_rect()];
        if (!CGRectEqualToRect(area, _lastLoupe) || lcd || part) {
            if (!CGRectIsEmpty(_lastLoupe)) [self setNeedsDisplayInRect:_lastLoupe];
            if (!CGRectIsEmpty(area)) [self setNeedsDisplayInRect:area];
        }
    }
    _lastLoupe = area;
    _dirty = NO;
    _partDirty = CGRectNull;
}

- (void)dealloc {
    [_timer invalidate];
    [self forgetActivation];
    if (_lcdWindow) { _lcdWindow.delegate = nil; [(OB12_LCD_CLASS*)_lcdWindow.contentView stop]; [_lcdWindow close]; }
}

- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirty {
    __weak __typeof(self) me = self;
    _canvas.paint(self, dirty, ^(CGRect part) { [me paintDirty:part]; });
}
- (BOOL)isOpaque { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent*)event { return YES; }

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    if (!_art) return;
    _art->width = (int)size.width;
    _art->height = std::max(8, (int)size.height - strip_height);
    _art->art_backing = 0;  // the art is drawn again at the new size
    [self placeStrip];
    [self setNeedsDisplay:YES];  // a host that resizes the view may not ask for it
}

- (void)placeStrip {
    if (!_loupeButton || !_art) return;
    NSSize b = _loupeButton.frame.size;
    [_loupeButton setFrameOrigin:NSMakePoint(10, _art->height + (strip_height - b.height) / 2)];
    if (_lcdButton) {
        NSSize l = _lcdButton.frame.size;
        [_lcdButton setFrameOrigin:NSMakePoint(NSMaxX(_loupeButton.frame) + 8, _art->height + (strip_height - l.height) / 2)];
    }
    NSView* last = _lcdButton ?: _loupeButton;
    for (NSSegmentedControl* pick in @[_zoomPick ?: (id)NSNull.null, _sizePick ?: (id)NSNull.null]) {
        if (![pick isKindOfClass:NSSegmentedControl.class]) continue;
        [pick sizeToFit];
        NSSize p = pick.frame.size;
        [pick setFrameOrigin:NSMakePoint(NSMaxX(last.frame) + 12, _art->height + (strip_height - p.height) / 2)];
        last = pick;
    }
    if (_programStep) {  // at the right end of the bar
        [_programStep sizeToFit];
        NSSize p = _programStep.frame.size;
        [_programStep setFrameOrigin:NSMakePoint(_art->width - p.width - 30, _art->height + (strip_height - p.height) / 2)];  // the grip stands right of it
        if (_browserButton) {
            NSSize q = _browserButton.frame.size;
            [_browserButton setFrameOrigin:NSMakePoint(NSMinX(_programStep.frame) - q.width - 8, _art->height + (strip_height - q.height) / 2)];
        }
        if (_settingsButton) {
            NSSize q = _settingsButton.frame.size;
            [_settingsButton setFrameOrigin:NSMakePoint(NSMinX((_browserButton ?: _programStep).frame) - q.width - 8, _art->height + (strip_height - q.height) / 2)];
        }
    }
    if (_browser) _browser.frame = NSMakeRect(0, 0, _art->width, _art->height);
}

// ---- the LCD window

- (void)openLCD {
    if (_lcdWindow) return;
    float s = _art->sx();
    float w = std::max(240.f, (panel_lcd_x1 - panel_lcd_x0) * s * 2), h = w * (panel_lcd_y1 - panel_lcd_y0) / (panel_lcd_x1 - panel_lcd_x0);
    float m = std::min(w, h) * 0.07f / 0.86f;  // room for the bezel the view draws
    NSSize content = NSMakeSize(w + 2 * m, h + 2 * m);
    NSPanel* win = [[NSPanel alloc] initWithContentRect:NSMakeRect(0, 0, content.width, content.height)
        styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable | NSWindowStyleMaskUtilityWindow
        backing:NSBackingStoreBuffered defer:NO];
    win.title = @"OB-12 LCD";
    win.floatingPanel = YES;
    // In front of everything while the host is the active app (Logic's plug-in windows float too,
    // so the plain floating level let a click on the editor bring the editor over the LCD), hidden
    // while another app is in front: see updateLCDVisibility.
    win.level = NSStatusWindowLevel;
    win.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorIgnoresCycle;
    win.hidesOnDeactivate = NO;
    win.releasedWhenClosed = NO;
    win.becomesKeyOnlyIfNeeded = YES;
    _lcdAspect = content.width / content.height;
    win.contentMinSize = NSMakeSize(content.width / 3, content.height / 3);
    OB12_LCD_CLASS* lcdView = [[OB12_LCD_CLASS alloc] initWithMachine:_machine];
    lcdView.contentAspect = content.width / content.height;
    win.contentView = lcdView;
    win.contentAspectRatio = content;  // where macOS honours it, the resize is constrained live
    win.delegate = self;
    if (![win setFrameUsingName:@"OB12 LCD"]) {  // the first time: just above the editor
        NSRect host = self.window ? self.window.frame : NSMakeRect(200, 200, 0, 0);
        NSRect frame = win.frame;
        frame.origin.x = NSMidX(host) - frame.size.width / 2;
        frame.origin.y = NSMaxY(host) + 12;
        NSRect visible = (self.window.screen ?: NSScreen.mainScreen).visibleFrame;
        if (NSMaxY(frame) > NSMaxY(visible)) frame.origin.y = NSMaxY(visible) - frame.size.height;
        [win setFrame:frame display:NO];
    }
    win.frameAutosaveName = @"OB12 LCD";
    {   // a frame saved earlier keeps its width and gets the LCD's proportions again
        NSRect inner = [win contentRectForFrameRect:win.frame];
        double h = inner.size.width / _lcdAspect;
        if (fabs(inner.size.height - h) > 1) {
            inner.origin.y += inner.size.height - h;  // the top edge stays where it was
            inner.size.height = h;
            [win setFrame:[win frameRectForContentRect:inner] display:NO];
        }
    }
    _lcdWindow = win;
    _lcdButton.state = NSControlStateValueOn;
    __weak OB12_PANEL_CLASS* weak = self;
    _activationObserver = [NSWorkspace.sharedWorkspace.notificationCenter addObserverForName:NSWorkspaceDidActivateApplicationNotification
        object:nil queue:NSOperationQueue.mainQueue usingBlock:^(NSNotification*) { [weak updateLCDVisibility]; }];
    [self updateLCDVisibility];
}

// Shown only while the host (Logic) is the active app; hidden while another app is in front.
- (void)updateLCDVisibility {
    if (!_lcdWindow) return;
    NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
    pid_t pid = front ? front.processIdentifier : 0;
    // Logic may run the plug-in in a hosting process of its own: the host is then not this process
    // but the app that was in front when the editor opened.
    BOOL host = !front || pid == getpid() || (_hostPid && pid == _hostPid) || !_hostPid;
    if (host) [_lcdWindow orderFrontRegardless];
    else [_lcdWindow orderOut:nil];
}

- (void)forgetActivation {
    if (_activationObserver) [NSWorkspace.sharedWorkspace.notificationCenter removeObserver:_activationObserver];
    _activationObserver = nil;
}

- (void)closeLCDForGood:(BOOL)forGood {
    if (!_lcdWindow) return;
    _closingForGood = forGood;
    [(OB12_LCD_CLASS*)_lcdWindow.contentView stop];
    [_lcdWindow close];
    _closingForGood = NO;
}

// Resizing keeps the LCD's proportions: the side the user pulls most leads, the other follows.
- (NSSize)windowWillResize:(NSWindow*)sender toSize:(NSSize)frameSize {
    if (sender != _lcdWindow || _lcdAspect <= 0) return frameSize;
    NSSize now = [sender contentRectForFrameRect:sender.frame].size;
    NSRect want = [sender contentRectForFrameRect:NSMakeRect(0, 0, frameSize.width, frameSize.height)];
    if (fabs(want.size.width - now.width) >= fabs(want.size.height - now.height) * _lcdAspect)
        want.size.height = want.size.width / _lcdAspect;
    else
        want.size.width = want.size.height * _lcdAspect;
    NSSize least = sender.contentMinSize;
    if (want.size.width < least.width) { want.size.width = least.width; want.size.height = least.width / _lcdAspect; }
    return [sender frameRectForContentRect:want].size;
}

- (void)windowWillClose:(NSNotification*)note {
    if (note.object != _lcdWindow) return;
    [self forgetActivation];
    [(OB12_LCD_CLASS*)_lcdWindow.contentView stop];
    _lcdWindow.delegate = nil;
    NSPanel* closing = _lcdWindow;  // let it finish closing before the last reference goes
    dispatch_async(dispatch_get_main_queue(), ^{ (void)closing; });
    _lcdWindow = nil;
    if (!_closingForGood) {  // the user closed it
        _lcdWanted = NO;
        save_lcd_window(false);
        _lcdButton.state = NSControlStateValueOff;
    }
}

- (void)toggleLCD:(id)sender {
    if (_lcdWindow) {
        [self closeLCDForGood:NO];
    } else {
        _lcdWanted = YES;
        save_lcd_window(true);
        [self openLCD];
    }
}

// The window lives with the editor: it goes when the editor closes and comes back with it.
- (void)viewDidMoveToWindow {
    [super viewDidMoveToWindow];
    if (self.window && getenv("OB12_PANEL_BROWSER") && !_browser)  // study: a picture of the browser
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.3 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{ if (self.window && !self->_browser) [self toggleBrowser:nil]; });
    if (self.window) {  // the editor opens: the app in front now is the host
        NSRunningApplication* front = NSWorkspace.sharedWorkspace.frontmostApplication;
        if (front) _hostPid = front.processIdentifier;
    }
    if (!self.window) [self closeLCDForGood:YES];
    else if (_lcdWanted && !_lcdWindow) [self openLCD];
    if (self.window) [self setNeedsDisplay:YES];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_tracking) [self removeTrackingArea:_tracking];
    _tracking = [[NSTrackingArea alloc] initWithRect:NSZeroRect
        options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect
        owner:self userInfo:nil];
    [self addTrackingArea:_tracking];
}

// A move redraws only where the magnifier was and where it goes, not the whole panel: the pointer
// can send 120 moves a second, and a full redraw each time stalled the magnifier.
- (void)loupeMovedTo:(NSPoint)p {
    _mouse = p;
    // Nothing to do here: the clock reads the pointer at each frame and moves the magnifier.
}
- (void)mouseEntered:(NSEvent*)event { _mouseInside = YES; [self loupeMovedTo:[self at:event]]; }
- (void)mouseExited:(NSEvent*)event { _mouseInside = NO; }
- (void)mouseMoved:(NSEvent*)event { _mouseInside = YES; [self loupeMovedTo:[self at:event]]; }

// Points per millimetre on the screen that shows the panel, from the display's physical size.
- (float)pointsPerMillimetre {
    NSScreen* screen = self.window.screen ?: NSScreen.mainScreen;
    if (_ppm > 0 && screen == _ppmScreen) return _ppm;
    _ppmScreen = screen;
    _ppm = [self measurePointsPerMillimetre:screen];
    return _ppm;
}

- (float)measurePointsPerMillimetre:(NSScreen*)screen {
    NSNumber* number = screen.deviceDescription[@"NSScreenNumber"];
    if (number) {
        CGSize mm = CGDisplayScreenSize(number.unsignedIntValue);
        if (mm.width > 50) return (float)(screen.frame.size.width / mm.width);
    }
    return 72.f / 25.4f;
}

- (void)toggleLoupe:(id)sender {
    _loupe.on = !_loupe.on;
    if (!_loupe.on) _art->forget_zoom_layer();
    _loupeButton.state = _loupe.on ? NSControlStateValueOn : NSControlStateValueOff;
    [self showLoupePicks];
    save_loupe(_loupe);
    [self setNeedsDisplay:YES];
}
// The zoom and the size are picked in the strip, not in a context menu: in Logic's hosting
// process a pop-up menu left the editor deaf to the scroll wheel until it was reopened.
- (void)showLoupePicks {
    if (!_zoomPick || !_sizePick) return;
    int z = 1, d = 1;
    for (int i = 0; i < 3; i++) if (std::abs(_loupe.zoom - loupe_zooms[i]) < 0.05f) z = i;
    for (int i = 0; i < 4; i++) if (std::abs(_loupe.mm - loupe_sizes[i]) < 1) d = i;
    _zoomPick.selectedSegment = z;
    _sizePick.selectedSegment = d;
    _zoomPick.enabled = _sizePick.enabled = _loupe.on;
    [self placeStrip];
}
- (void)zoomPicked:(NSSegmentedControl*)pick { _loupe.zoom = loupe_zooms[std::max(0, std::min(2, (int)pick.selectedSegment))]; [self loupePicked]; }
- (void)sizePicked:(NSSegmentedControl*)pick { _loupe.mm = loupe_sizes[std::max(0, std::min(3, (int)pick.selectedSegment))]; [self loupePicked]; }
- (void)loupePicked {
    save_loupe(_loupe);
    [self.window makeFirstResponder:self];
    [self setNeedsDisplay:YES];
}

// The magnifier: a disc of the panel drawn again, enlarged and sharp, where the pointer is, or on
// the control being turned while it is turned.
- (void)drawLoupe:(CGContextRef)c backing:(float)backing dirty:(CGRect)dirty {
    // The pointer is read here, at every frame, not taken from mouse-moved events: in Logic those
    // stop coming after a context menu (the plug-in runs in a hosting process), and the magnifier
    // stayed frozen where the menu had been opened.
    if (CGRectIsEmpty(_lastLoupe) || !CGRectIntersectsRect(_lastLoupe, dirty)) return;
    float cx = (float)_loupeAt.x, cy = (float)_loupeAt.y;
    const float r = _lastLoupe.size.width / 2 - 16, z = _loupe.zoom;
    CGRect disc = CGRectMake(cx - r, cy - r, 2 * r, 2 * r);
    CGRect panel = CGRectMake(0, 0, _art->width, _art->height);

    CGContextSaveGState(c);
    CGContextClipToRect(c, panel);
    CGColorRef shade = CGColorCreateGenericGray(0, 0.7);
    CGContextSetShadowWithColor(c, CGSizeMake(0, 4), 12, shade);
    CGColorRelease(shade);
    CGContextSetRGBFillColor(c, 0.13f, 0.32f, 0.69f, 1);
    CGContextFillEllipseInRect(c, disc);
    CGContextRestoreGState(c);

    CGContextSaveGState(c);
    CGContextClipToRect(c, panel);
    CGContextAddEllipseInRect(c, disc);
    CGContextClip(c);
    // A panel point P shows at z * P - offset, so the pointer's point stays put; the offset is kept
    // on whole device pixels so the copied art stays sharp.
    float ox = roundf(cx * (z - 1) * backing) / backing, oy = roundf(cy * (z - 1) * backing) / backing;
    if (CGLayerRef zoomed = _art->zoomed_art(c, z, backing)) {
        CGContextSaveGState(c);
        CGContextTranslateCTM(c, -ox, -oy);
        CGContextTranslateCTM(c, 0, _art->height * z);
        CGContextScaleCTM(c, 1, -1);
        CGContextDrawLayerAtPoint(c, CGPointZero, zoomed);
        CGContextRestoreGState(c);
    }
    CGContextTranslateCTM(c, -ox, -oy);
    CGContextScaleCTM(c, z, z);
    CGRect seen = CGRectMake((CGRectGetMinX(disc) + ox) / z, (CGRectGetMinY(disc) + oy) / z, 2 * r / z, 2 * r / z);
    _art->draw_dynamic(c, backing * z, true, seen);
    CGContextRestoreGState(c);

    CGContextSaveGState(c);
    CGContextClipToRect(c, panel);
    CGContextSetRGBStrokeColor(c, 0.05f, 0.05f, 0.06f, 0.9f);
    CGContextSetLineWidth(c, 3);
    CGContextStrokeEllipseInRect(c, disc);
    CGContextSetRGBStrokeColor(c, 0.93f, 0.90f, 0.78f, 0.9f);
    CGContextSetLineWidth(c, 1.2f);
    CGContextStrokeEllipseInRect(c, CGRectInset(disc, 2, 2));
    CGContextRestoreGState(c);
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    if (!_art) return;
    _art->art_backing = 0;
    _art->lcd_valid = false;
}

- (void)paintDirty:(NSRect)dirty {
    CGContextRef c = [NSGraphicsContext currentContext].CGContext;
    float backing = self.window ? (float)self.window.backingScaleFactor : 2.f;
    _art->paint(c, backing, dirty);
    if (_loupe.on && !_art->prefs_open) [self drawLoupe:c backing:backing dirty:dirty];
    // The bar under the panel, with the magnifier's button and a hint.
    CGRect bar = CGRectMake(0, _art->height, _art->width, self.bounds.size.height - _art->height);
    CGContextSetRGBFillColor(c, 0.07f, 0.07f, 0.08f, 1);
    CGContextFillRect(c, bar);
    NSString* hint = _loupe.on ? @"Hover over the panel to enlarge it; it stays on a control while you turn it."
                               : @"Small print? Turn the magnifier on.";
    NSDictionary* attrs = @{NSFontAttributeName: [NSFont systemFontOfSize:11], NSForegroundColorAttributeName: [NSColor colorWithWhite:0.62 alpha:1]};
    NSSize size = [hint sizeWithAttributes:attrs];
    CGFloat x = NSMaxX((_sizePick ?: _lcdButton ?: _loupeButton).frame) + 12;
    // Only when it fits before the program buttons.
    if (!_programStep || x + size.width + 12 <= NSMinX((_settingsButton ?: _browserButton ?: _programStep).frame))
        [hint drawAtPoint:NSMakePoint(x, _art->height + (strip_height - size.height) / 2) withAttributes:attrs];
    // The grip: pull it to size the editor.
    CGContextSetRGBStrokeColor(c, 0.62f, 0.62f, 0.64f, 1);
    CGContextSetLineWidth(c, 1.5f);
    CGFloat gx = _art->width - 6, gy = _art->height + strip_height - 6;
    for (int i = 1; i <= 3; i++) {
        CGContextMoveToPoint(c, gx - i * 5, gy);
        CGContextAddLineToPoint(c, gx, gy - i * 5);
    }
    CGContextStrokePath(c);
}

- (NSPoint)at:(NSEvent*)event { return [self convertPoint:event.locationInWindow fromView:nil]; }

- (void)mouseDown:(NSEvent*)event {
    if (event.modifierFlags & NSEventModifierFlagControl) { [self rightMouseDown:event]; return; }
    NSPoint p = [self at:event];
    if (p.y >= _art->height && p.x >= _art->width - 26) {  // the grip
        _gripDrag = YES;
        _gripFromX = NSEvent.mouseLocation.x;
        _gripFromWidth = _art->width;
        return;
    }
    if (p.y >= _art->height) return;  // the bar under the panel
    _dirty = YES;
    if (_art->prefs_open) {
        int percent = _art->prefs_click((float)p.x, (float)p.y);
        if (percent > 0) [self pickPercent:percent];
        else if (percent == -6) [self loadSysex:nil];
        else if (percent == -7) [self saveDump:nil];
        else if (percent == -8) [self resetMemory:nil];
        return;
    }
    if (CGRectContainsPoint(_art->gear_box(), p)) { _art->prefs_open = true; return; }
    _art->mouse_down(p.x, p.y);
}
- (void)mouseDragged:(NSEvent*)event {
    if (_gripDrag) {  // the width follows the mouse in steps, the height goes with it
        int width = std::clamp(_gripFromWidth + (int)lround(NSEvent.mouseLocation.x - _gripFromX), min_width, 6000);
        width -= width % 8;
        if (width != _art->width) [self fitWidth:width];
        return;
    }
    NSPoint p = [self at:event];
    _mouse = p;
    if (_art->prefs_open) return;
    if (_art->bottom_active()) {  // a slide along the keys, a wheel: only the keyboard section is redrawn
        _art->mouse_move(p.x, p.y);
        _partDirty = CGRectUnion(_partDirty, _art->bottom_rect());
        return;
    }
    CGRect before = _art->drag_rect();
    _art->mouse_move(p.x, p.y);
    // Only the control being turned is redrawn while it turns, not the whole panel.
    CGRect now = _art->drag_rect();
    if (CGRectIsNull(now)) return;
    _partDirty = CGRectUnion(CGRectUnion(_partDirty, before), now);
}
- (void)mouseUp:(NSEvent*)event {
    if (_gripDrag) {
        _gripDrag = NO;
        save_width(_art->width);
        _dirty = YES;
        return;
    }
    _mouse = [self at:event];
    _art->mouse_up();
    _dirty = YES;
}

- (void)scrollWheel:(NSEvent*)event {
    // The trackpad's inertia goes on sending events after the fingers lift: it would turn the
    // encoder on its own. Only the gesture itself turns it, and a few detents an event at most.
    if (event.momentumPhase != NSEventPhaseNone || _art->prefs_open) return;
    static float rest = 0;
    if (event.phase == NSEventPhaseBegan) rest = 0;
    rest += event.hasPreciseScrollingDeltas ? event.scrollingDeltaY / 12 : event.scrollingDeltaY;
    int detents = std::max(-2, std::min(2, (int)rest));
    if (!detents) return;
    rest = 0;
    [self turnDial:detents];
}

// ---- the program browser

- (void)toggleBrowser:(id)sender {
    if (_browser) { [self closeBrowser]; return; }
    _browser = [[OB12_BROWSER_CLASS alloc] initWithFrame:NSMakeRect(0, 0, _art->width, _art->height)];
    __weak __typeof(self) me = self;
    _browser.pick = ^(int index) { [me loadProgram:index]; };
    _browser.close = ^{ [me closeBrowser]; };
    [_browser setNames:program_names(*_machine.engine)];
    [self addSubview:_browser];
    _browserButton.state = NSControlStateValueOn;
    [self refreshBrowser];
}

- (void)closeBrowser {
    [_browser removeFromSuperview];
    _browser = nil;
    _browserButton.state = NSControlStateValueOff;
    _dirty = YES;
}

- (void)refreshBrowser {
    if (!_browser) return;
    if (_tick % 120 == 0) [_browser setNames:program_names(*_machine.engine)];  // renamed or stored programs
    int now = _art->lcd_have ? program_on_lcd(_art->lcd_shown) : -1;
    if (now >= 0) [_browser setCurrent:now];
    if (_noteFrames > 0 && (_noteFrames -= 6) <= 0) [_browser setNote:nil];
}

- (void)noteInBrowser:(NSString*)note {
    [_browser setNote:note];
    _noteFrames = 240;
}

// A program is loaded as on the unit: its number on the keypad, then ENTER, on the PLAY PROGRAM
// page; BANK first when it is in the other bank.
- (void)loadProgram:(int)index {
    if (!_keys.empty() || _keyDown || _keyPhase > 0) { _nextProgram = index + 1; return; }  // after this one
    _nextProgram = 0;
    if (!_art->lcd_have || !on_play_page(_art->lcd_shown)) {
        [self noteInBrowser:@"Show the PLAY PROGRAM page on the synth first (ESC), then click again."];
        return;
    }
    int now = program_on_lcd(_art->lcd_shown);
    int bank_now = now >= 0 ? now / 128 : (lcd_cell(_art->lcd_shown, 8) == 0x7a31f463eull ? 1 : 0);
    std::vector<const char*> names;
    if (index / 128 != bank_now) names.push_back("Bank");
    int number = index % 128 + 1;
    static const char* digit[10] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"};
    names.push_back(digit[number / 100]);
    names.push_back(digit[number / 10 % 10]);
    names.push_back(digit[number % 10]);
    names.push_back("Enter");
    for (const char* n : names)
        for (const PanelKey& k : panel_keys)
            if (!strcmp(k.name, n)) _keys.push_back({k.bar, k.bit});
    [_browser setNote:nil];
}

// At the clock's pace: each key down for 3 frames (50 ms), then up for 3.
- (void)pressKeys {
    if (_keys.empty()) {
        if (_keyPhase > 0) { _keyPhase--; return; }  // the last key's release, then the next program
        if (_nextProgram > 0 && _browser) {
            // the PLAY PROGRAM page must show the last program before the next is typed
            if (!_art->lcd_have || program_on_lcd(_art->lcd_shown) < 0) return;
            int next = _nextProgram - 1;
            _nextProgram = 0;
            [self loadProgram:next];
        }
        return;
    }
    if (_keyPhase > 0) { _keyPhase--; return; }
    auto [bar, bit] = _keys.front();
    if (!_keyDown) {
        _machine.engine->key(bar, bit, true);
        _keyDown = true;
    } else {
        _machine.engine->key(bar, bit, false);
        _keyDown = false;
        _keys.erase(_keys.begin());
        if (_keys.empty()) { _keyPhase = 15; return; }  // 250 ms for the unit to take the program
    }
    _keyPhase = 3;
}

- (void)turnDial:(int)detents {
    _machine.engine->turn(detents);
    _art->dial_angle += 15.f * detents;
    _partDirty = CGRectUnion(_partDirty, _art->dial_rect());
}

- (void)programStepped:(NSSegmentedControl*)step {
    [self turnDial:step.selectedSegment == 0 ? -1 : 1];
}

- (void)rightMouseDown:(NSEvent*)event {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@"OB-12"];
    menu.autoenablesItems = NO;
    NSMenuItem* prefs = [menu addItemWithTitle:@"Preferences…" action:@selector(togglePrefs:) keyEquivalent:@""];
    prefs.target = self;
    prefs.state = _art->prefs_open ? NSControlStateValueOn : NSControlStateValueOff;
    NSMenuItem* keyboard = [menu addItemWithTitle:@"Keyboard section" action:@selector(toggleBottom:) keyEquivalent:@""];
    keyboard.target = self;
    keyboard.state = bottom_on() ? NSControlStateValueOn : NSControlStateValueOff;
    [menu addItem:[NSMenuItem separatorItem]];
    [[menu addItemWithTitle:@"Load .syx / .sysex / .mid into MIDI IN…" action:@selector(loadSysex:) keyEquivalent:@""] setTarget:self];
    size_t sent = _machine.engine->sysex_sent();
    NSMenuItem* dump = [menu addItemWithTitle:[NSString stringWithFormat:@"Save MIDI OUT sysex as .syx (%zu bytes)…", sent] action:@selector(saveDump:) keyEquivalent:@""];
    dump.target = self;
    dump.enabled = sent > 0;
    [[menu addItemWithTitle:@"Reset memory to factory…" action:@selector(resetMemory:) keyEquivalent:@""] setTarget:self];
    int now_db = PanelView::output_gain_db();
    NSMenu* gain = [[NSMenu alloc] initWithTitle:@"Output gain"];
    for (int db = 0; db <= 24; db++) {
        NSMenuItem* item = [gain addItemWithTitle:db ? [NSString stringWithFormat:@"+%d dB", db] : @"0 dB" action:@selector(setGain:) keyEquivalent:@""];
        item.target = self;
        item.tag = db;
        item.state = db == now_db ? NSControlStateValueOn : NSControlStateValueOff;
    }
    NSMenuItem* gain_item = [menu addItemWithTitle:[NSString stringWithFormat:@"Output gain (now %@%d dB)", now_db ? @"+" : @"", now_db] action:nil keyEquivalent:@""];
    gain_item.submenu = gain;
    // The panel and the display are chosen on the preferences page, not here.
    [menu addItem:[NSMenuItem separatorItem]];
    for (int percent : scale_percents) {
        NSMenuItem* item = [menu addItemWithTitle:[NSString stringWithFormat:@"%d%%", percent] action:@selector(setScale:) keyEquivalent:@""];
        item.target = self;
        item.tag = percent;
        item.state = std::abs(_art->width - PanelView::base_width * percent / 100) < 4 ? NSControlStateValueOn : NSControlStateValueOff;
    }
    [NSMenu popUpContextMenu:menu withEvent:event forView:self];
    // Back from the menu: take the events again (in the hosting process they may stay with it).
    [self.window makeFirstResponder:self];
    [self updateTrackingAreas];
}

- (void)setGain:(NSMenuItem*)item { write_gain((int)item.tag); }

- (void)setColours:(NSMenuItem*)item {
    if (item.tag >= 0 && item.tag <= panel_colour_count) write_colours((int)item.tag);  // the clock redraws; panel_colour_count: the photo skin
}

- (void)setSkin:(NSMenuItem*)item {
    if (item.tag < 0 || item.tag >= panel_skin_count) return;
    write_skin((int)item.tag);  // the clock sees the change and redraws
}

- (void)setScale:(NSMenuItem*)item { [self pickPercent:(int)item.tag]; }

- (void)pickPercent:(int)percent {
    int width = std::max(min_width, PanelView::base_width * percent / 100);
    save_width(width);
    [self fitWidth:width];
}

// The view at this width, with the height that goes with it: the owner's to give where there is one.
- (void)fitWidth:(int)width {
    if (_widthRequest) { _widthRequest(width); return; }
    [self setFrameSize:NSMakeSize(width, lroundf(width / _art->aspect()) + strip_height)];
    [self setNeedsDisplay:YES];
}

- (void)togglePrefs:(id)sender {
    _art->prefs_open = !_art->prefs_open;
    _dirty = YES;
}

- (void)toggleBottom:(id)sender {
    if (_art->bottom_active()) _art->bottom_up();
    write_bottom(!bottom_on());  // the clock sees the change and gives the view its new height
}

- (void)loadSysex:(id)sender {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.allowedFileTypes = @[@"syx", @"sysex", @"mid", @"midi", @"SYX", @"SYSEX", @"MID", @"MIDI"];
    panel.allowsOtherFileTypes = YES;
    if ([panel runModal] != NSModalResponseOK || !panel.URL) return;
    std::vector<uint8_t> data;
    std::string problem = Engine::read_sysex(panel.URL.path.fileSystemRepresentation, data);
    if (!problem.empty()) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"OB-12";
        alert.informativeText = [NSString stringWithUTF8String:problem.c_str()];
        [alert runModal];
        return;
    }
    _machine.engine->send_sysex(data.data(), (int)data.size());
}

- (void)saveDump:(id)sender {
    NSSavePanel* panel = [NSSavePanel savePanel];
    panel.nameFieldStringValue = @"OB-12 dump.syx";
    panel.allowedFileTypes = @[@"syx"];
    if ([panel runModal] != NSModalResponseOK || !panel.URL) return;
    std::vector<uint8_t> data;
    _machine.engine->sysex_sent(&data);
    std::ofstream f(panel.URL.path.fileSystemRepresentation, std::ios::binary);
    f.write((const char*)data.data(), (std::streamsize)data.size());
}

- (void)resetMemory:(id)sender {
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Delete the stored memory (user programs, timbres, settings)?";
    alert.informativeText = @"The factory memory comes back the next time the plug-in loads.";
    [alert addButtonWithTitle:@"Delete"];
    [alert addButtonWithTitle:@"Cancel"];
    alert.alertStyle = NSAlertStyleWarning;
    if ([alert runModal] == NSAlertFirstButtonReturn) _machine.engine->forget_flash();
}

@end

// ---------------------------------------------------------------- PanelView, for the VST3 editor

// panel_view.h's window on macOS: the parent is the host's NSView. The view finds the art itself
// (ob12mac::rom_folder()); the owner keeps the machine alive while the view lives.
struct PanelView::Impl {
    OB12_PANEL_CLASS* view = nil;
};

PanelView::PanelView(Engine& engine, const std::string&) : impl(new Impl) {
    ob12mac::MachineRef machine;
    machine.engine = &engine;
    impl->view = [[OB12_PANEL_CLASS alloc] initWithMachine:machine];
}
PanelView::~PanelView() {
    detach();
    delete impl;
}
bool PanelView::attach(void* parent) {
    NSView* host = (__bridge NSView*)parent;
    if (!host || !impl->view) return false;
    [impl->view setFrameOrigin:NSZeroPoint];
    [host addSubview:impl->view];
    return true;
}
void PanelView::detach() { [impl->view removeFromSuperview]; }
void PanelView::resize(int width, int height) {
    [impl->view setFrameSize:NSMakeSize(width, height)];
    [impl->view setNeedsDisplay:YES];
}
float PanelView::aspect() const { return [impl->view aspect]; }
int PanelView::extra_height() const { return strip_height; }
void PanelView::on_clock(std::function<void()> tick) { [impl->view setClockTick:std::move(tick)]; }
void PanelView::on_width_request(std::function<void(int)> request) { [impl->view setWidthRequest:std::move(request)]; }

// ---------------------------------------------------------------- the view factory

#ifndef OB12_NO_AU_VIEW  // the VST3 bundle has no Audio Unit in it
@interface OB12_VIEW_FACTORY : NSObject <AUCocoaUIBase>
@end

@implementation OB12_VIEW_FACTORY

- (unsigned)interfaceVersion { return 0; }

- (NSString*)description { return @"OB-12"; }

- (NSView*)uiViewForAudioUnit:(AudioUnit)unit withSize:(NSSize)size {
    void* plugin = nullptr;
    UInt32 bytes = sizeof plugin;
    ob12mac::MachineRef machine;
    if (AudioUnitGetProperty(unit, ob12mac::kPropertyMachine, kAudioUnitScope_Global, 0, &plugin, &bytes) != noErr ||
        !ob12mac::acquire(plugin, machine)) {
        NSTextField* note = [NSTextField labelWithString:@"OB-12: firmware not found.\nPut the rom folder in ~/Library/Application Support/OB12/rom."];
        [note setFrameSize:NSMakeSize(520, 60)];
        return note;
    }
    return [[OB12_PANEL_CLASS alloc] initWithMachine:machine];
}

@end
#endif
