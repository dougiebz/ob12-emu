#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <windowsx.h>
#include <atomic>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>
#include "ob12_engine.h"
#include "panel_controls.h"
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")  // the about page opens its links in the browser
#include "panel_about.h"
#include "panel_skins.h"
#include "panel_view.h"
#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

struct Run {
    uint32_t argb;
    uint32_t art_argb = 0;  // as the art file has it: recolour() starts from this
    uint8_t mode;
    float width;
    std::vector<uint8_t> kinds;
    std::vector<float> points;
    ID2D1PathGeometry* geometry = nullptr;
    bool moving = false;  // drawn per frame by its control, not in the static art
};

// The parts of a control that move with its value: a slider's cap, a knob's face marks.
// Found in the vector art at load. Units are the art's own.
struct Moving {
    std::vector<int> runs;
    float cx = 0, cy = 0;   // knob centre
    float rest = 0;         // knob: the art's pointer angle, degrees clockwise from 12 o'clock
    float travel = 0;       // slider: art units from value 0 to full
    float lo = -135, hi = 135;  // knob: angles of its end marks, degrees clockwise from 12 o'clock
    float radius = 0;       // knob: its body's radius, art units
    float bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;  // slider: the cap's box at rest, art units
    bool found = false;
};

constexpr int scale_command = 1000;  // menu id is this plus the percentage
constexpr int shot_command = 1999;
constexpr int bottom_command = 1504;  // the keyboard section under the panel, on or off
constexpr int prefs_command = 1503;  // the preferences page, in place of the panel
constexpr int syx_command = 1500;    // load a .syx or .mid into MIDI IN, as a sequencer would
constexpr int factory_command = 1501;  // forget the stored memory
constexpr int gain_command = 1600;     // plus 0-24: output gain in dB
constexpr int skin_command = 1700;     // plus the index in panel_skins
constexpr int colours_command = 1800;  // plus the index in panel_colour_sets
constexpr int dump_command = 1502;     // save what MIDI OUT sent as system exclusive (a bulk dump)   // hidden: save the panel to OB12_PANEL_SHOT as PNG
constexpr int scale_percents[] = {50, 67, 75, 100, 125, 150, 200};

D2D1_COLOR_F color(uint32_t argb) {
    return D2D1::ColorF(((argb >> 16) & 255) / 255.f, ((argb >> 8) & 255) / 255.f, (argb & 255) / 255.f, (argb >> 24) / 255.f);
}

// The unit's colours, from Thor's photos: a royal blue panel, cream print, black knobs and keys.
// They are panel_colour_sets[0]; the menu offers others, see panel_now() below.

const wchar_t* class_name = L"OB12PanelView";

std::atomic<int> gain_db{-1};  // -1: not read yet
std::string gain_file(bool make_folder) {
    const char* base = getenv("LOCALAPPDATA");
    if (!base) return "";
    std::string folder = std::string(base) + "\\OB12";
    if (make_folder) CreateDirectoryA(folder.c_str(), nullptr);
    return folder + "\\output_gain.txt";
}
int read_gain() {
    int db = 0;
    if (FILE* f = fopen(gain_file(false).c_str(), "r")) { if (fscanf(f, "%d", &db) != 1) db = 0; fclose(f); }
    return std::max(0, std::min(24, db));
}
// Follow the host's tempo, kept as the gain is: 0 or 1.
std::atomic<int> host_clock_on{-1};  // -1: not read yet
std::string host_clock_file(bool make_folder) {
    std::string name = gain_file(make_folder);
    return name.empty() ? name : name.substr(0, name.size() - strlen("output_gain.txt")) + "host_clock.txt";
}
bool current_host_clock() {
    int on = host_clock_on.load();
    if (on < 0) {
        on = 0;
        if (FILE* f = fopen(host_clock_file(false).c_str(), "r")) { if (fscanf(f, "%d", &on) != 1) on = 0; fclose(f); }
        host_clock_on = on = on != 0;
    }
    return on != 0;
}
void write_host_clock(bool on) {
    host_clock_on = on;
    if (FILE* f = fopen(host_clock_file(true).c_str(), "w")) { fprintf(f, "%d\n", (int)on); fclose(f); }
}
// Every MIDI channel plays the unit, kept the same way: 0 or 1, 1 with no file.
std::atomic<int> all_channels_on{-1};  // -1: not read yet
std::string all_channels_file(bool make_folder) {
    std::string name = gain_file(make_folder);
    return name.empty() ? name : name.substr(0, name.size() - strlen("output_gain.txt")) + "all_channels.txt";
}
bool current_all_channels() {
    int on = all_channels_on.load();
    if (on < 0) {
        on = 1;
        if (FILE* f = fopen(all_channels_file(false).c_str(), "r")) { if (fscanf(f, "%d", &on) != 1) on = 1; fclose(f); }
        all_channels_on = on = on != 0;
    }
    return on != 0;
}
void write_all_channels(bool on) {
    all_channels_on = on;
    if (FILE* f = fopen(all_channels_file(true).c_str(), "w")) { fprintf(f, "%d\n", (int)on); fclose(f); }
}
void write_gain(int db) {
    gain_db = db;
    if (FILE* f = fopen(gain_file(true).c_str(), "w")) { fprintf(f, "%d\n", db); fclose(f); }
}

// The display and lamp colours the user chose: an index in panel_skins, kept as the gain is.
std::atomic<int> skin_index{-1};  // -1: not read yet
std::string skin_file(bool make_folder) {
    const char* base = getenv("LOCALAPPDATA");
    if (!base) return "";
    std::string folder = std::string(base) + "\\OB12";
    if (make_folder) CreateDirectoryA(folder.c_str(), nullptr);
    return folder + "\\display_skin.txt";
}
int current_skin() {
    int i = skin_index.load();
    if (i < 0) {
        i = panel_skin_first;
        if (FILE* f = fopen(skin_file(false).c_str(), "r")) { if (fscanf(f, "%d", &i) != 1) i = panel_skin_first; fclose(f); }
        if (i < 0 || i >= panel_skin_count) i = 0;
        skin_index = i;
    }
    return i;
}
void write_skin(int i) {
    skin_index = i;
    if (FILE* f = fopen(skin_file(true).c_str(), "w")) { fprintf(f, "%d\n", i); fclose(f); }
}

// The panel's own colours, chosen and kept the same way.
std::atomic<bool> photo_available{false};  // the photo skin's images are there (set when a panel is made)
std::atomic<int> colours_index{-1};
std::string colours_file(bool make_folder) {
    std::string name = skin_file(make_folder);
    return name.empty() ? name : name.substr(0, name.size() - strlen("display_skin.txt")) + "panel_colours.txt";
}
int current_colours() {
    int i = colours_index.load();
    if (i < 0) {
        const int first = photo_available ? panel_colour_count : 0;  // never chosen: the photo skin, where its images are
        i = first;
        if (FILE* f = fopen(colours_file(false).c_str(), "r")) { if (fscanf(f, "%d", &i) != 1) i = first; fclose(f); }
        if (i < 0 || i > panel_colour_count) i = 0;  // panel_colour_count itself: the photo skin
        colours_index = i;
    }
    return i;
}
void write_colours(int i) {
    colours_index = i;
    if (FILE* f = fopen(colours_file(true).c_str(), "w")) { fprintf(f, "%d\n", i); fclose(f); }
}
// The photo skin: images in a folder named skin beside the rom folder (surface.png, knob.png,
// slider_cap.png, key.png, data_wheel.png). The panel offers it only when they are there; it keeps
// the unit's own colours for the print, which stays the vector art.
bool photo_on() { return photo_available && current_colours() == panel_colour_count; }
// The keyboard section: the part of the unit below the panel, with the two wheels, the ribbon and
// the 49 keys. Shown unless the user turns it off (keyboard_section.txt). bottom_h is its height in
// frame units, under the panel's 687.
constexpr float bottom_h = 440;
std::atomic<int> bottom_index{-1};
std::string bottom_file(bool make_folder) {
    std::string name = skin_file(make_folder);
    return name.empty() ? name : name.substr(0, name.size() - strlen("display_skin.txt")) + "keyboard_section.txt";
}
bool bottom_on() {
    int i = bottom_index.load();
    if (i < 0) {
        i = 1;  // never chosen: shown
        if (FILE* f = fopen(bottom_file(false).c_str(), "r")) { if (fscanf(f, "%d", &i) != 1) i = 1; fclose(f); }
        i = i ? 1 : 0;
        bottom_index = i;
    }
    return i != 0;
}
void write_bottom(bool on) {
    bottom_index = on ? 1 : 0;
    if (FILE* f = fopen(bottom_file(true).c_str(), "w")) { fprintf(f, "%d\n", on ? 1 : 0); fclose(f); }
}
float tall() { return bottom_on() ? 1 + bottom_h / panel_frame_h : 1; }  // the view's height in panels

const PanelColours& panel_now() { return panel_colour_sets[current_colours() < panel_colour_count ? current_colours() : 0]; }
const UINT_PTR frame_timer = 1;

}  // namespace

struct PanelView::Impl {
    Engine& engine;
    HWND window = nullptr;
    ID2D1Factory* factory = nullptr;
    ID2D1RenderTarget* target = nullptr;        // the window's, or a WIC bitmap's for save_image
    ID2D1HwndRenderTarget* hwnd_target = nullptr;
    ID2D1Bitmap* art = nullptr;       // the panel at the current size
    // The photo skin's images, made with the render target, and the surface as a tiling brush.
    std::wstring skin_folder;
    ID2D1Bitmap* photo_surface = nullptr;
    ID2D1Bitmap* photo_knob = nullptr;
    ID2D1Bitmap* photo_cap = nullptr;
    ID2D1Bitmap* photo_key = nullptr;
    ID2D1Bitmap* photo_wheel = nullptr;
    ID2D1BitmapBrush* photo_brush = nullptr;
    ID2D1Bitmap* photo_kb[4] = {};  // optional: white and black keys, at rest and pressed
    ID2D1Bitmap* photo_kb_mid[2] = {};  // optional with them: white and black keys half way down
    bool kb_tried = false;  // the key pictures were looked for with this render target
    ID2D1Bitmap* photo_maker = nullptr;  // optional maker.png: the author's nameplate, a mask filled with the print color
    bool maker_tried = false;
    // More pictures of a key, so that neighbours differ: key_white_2.png, key_white_down_2.png ... up to
    // _4, in the order at rest, down, (black) at rest, down, (white) half way, (black) half way.
    ID2D1Bitmap* photo_kb_more[3][6] = {};
    int kb_whites = 1, kb_blacks = 1;  // how many pictures of a white key and of a black key there are
    bool photo_shown = false;  // the art layer was made for the photo skin
    ID2D1Bitmap* lcd = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    std::vector<Run> runs;
    float art_w = 472, art_h = 126;
    std::function<void(int)> width_request;
    std::function<void()> clock_tick;
    int width = 0, height = 0;

    int pot_value[sizeof panel_pots / sizeof panel_pots[0]];
    Moving moving[sizeof panel_pots / sizeof panel_pots[0]];
    Moving dial;           // the data entry dial: its dimple turns about the centre
    float dial_angle = 0;  // degrees, 15 per detent turned
    std::vector<ID2D1Layer*> live_layers;
    int drag_pot = -1, drag_start_y = 0, drag_start_value = 0, down_key = -1;
    bool drag_dial = false;
    float dial_grab = 0, dial_rest = 0;  // mouse height at the last move (frame units), degrees not yet a detent
    uint8_t lcd_bits[30 * 64];

    explicit Impl(Engine& e) : engine(e) {
        for (int& v : pot_value) v = 0x80;
        memset(lcd_bits, 0, sizeof lcd_bits);
    }

    void load(const std::string& path) {
        std::ifstream f(path, std::ios::binary);
        std::vector<char> data((std::istreambuf_iterator<char>(f)), {});
        if (data.size() < 16 || memcmp(data.data(), "OB12", 4)) return;
        const char* p = data.data() + 4;
        auto u32 = [&]() { uint32_t v; memcpy(&v, p, 4); p += 4; return v; };
        auto f32 = [&]() { float v; memcpy(&v, p, 4); p += 4; return v; };
        uint32_t count = u32();
        art_w = f32();
        art_h = f32();
        runs.resize(count);
        for (auto& r : runs) {
            r.argb = u32();
            r.mode = (uint8_t)*p++;
            r.width = f32();
            uint32_t commands = u32();
            r.kinds.reserve(commands);
            for (uint32_t i = 0; i < commands; i++) {
                uint8_t kind = (uint8_t)*p++;
                r.kinds.push_back(kind);
                int n = kind == 2 ? 3 : kind == 3 ? 0 : 1;
                for (int j = 0; j < n * 2; j++) r.points.push_back(f32());
            }
        }
        fix_art();
        for (Run& r : runs) r.art_argb = r.argb;
    }

    // A gradient band (mode 1) is drawn without antialiasing: the bands then tile without the half
    // transparent seams that let the blue panel through a knob or a cap.
    static void fill(ID2D1RenderTarget* t, const Run& run, ID2D1Brush* paint) {
        if (run.mode == 1) t->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
        t->FillGeometry(run.geometry, paint);
        if (run.mode == 1) t->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    }

    // The art is printed black on grey; the unit is cream on blue with black controls.
    int colours_shown = 0;  // the panel colours the runs are in
    void recolour() {
        const float k = art_w / panel_frame_w;
        colours_shown = current_colours();
        const int lift = panel_now().lift;
        for (Run& r : runs) {
            r.argb = r.art_argb;
            if (r.mode >= 4 || r.points.empty()) continue;
            int cr = (r.argb >> 16) & 255, cg = (r.argb >> 8) & 255, cb = r.argb & 255;
            if (std::abs(cr - cg) > 12 || std::abs(cg - cb) > 12) continue;  // LEDs and anything coloured
            int v = (cr + cg + cb) / 3;
            float x0, y0, x1, y1;
            box(r, x0, y0, x1, y1);
            float w = (x1 - x0) / k, h = (y1 - y0) / k;
            int figures = (int)std::count(r.kinds.begin(), r.kinds.end(), (uint8_t)0);
            uint32_t a = r.argb & 0xff000000;
            if (r.argb == 0xff6d6e71 && r.mode == 2) { r.argb = a | 0xd6d6d4; continue; }  // a knob's pointer
            if (r.argb == 0xffbcbec0 && r.mode == 2 && w < 30 && r.moving) { r.argb = a | 0xd6d6d4; continue; }  // its light fill
            if (v > 0xf0 && figures == 1 && w < 1 && h > 40) { r.argb = a | 0x0c0c0e; continue; }  // a slot's highlight: black on the unit
            if (v > 0xf0) { r.argb = a | 0xdcdcd8; continue; }
            if (v < 0x40 && r.mode == 1 && !r.moving && w < 8 && h < 3) { r.argb = a | (panel_now().print & 0xffffff); continue; }  // a slider's tick  // index lines and highlights on caps and knobs
            if (v < 0x40 && r.mode != 1) {  // print; mode 1 is a gradient band, shading
                if (r.mode == 3 && figures >= 60) { int g = 0x3a + lift; r.argb = a | (uint32_t)(g << 16 | g << 8 | (g + 2)); continue; }  // a knob's knurled ring
                bool plain_block = r.mode != 3 && r.kinds.size() <= 6 && (w > 40 || h > 40);  // slots, the LCD bezel
                r.argb = plain_block ? (a | 0x0c0c0e) : (a | (panel_now().print & 0xffffff));
                continue;
            }
            int d = 0x12 + std::max(0, v - 0x30) * 30 / 100;  // greys of knobs, caps and keys, kept as shading on black
            if (d > 0x58) d = 0x58;
            d += lift;
            r.argb = a | (uint32_t)(d << 16 | d << 8 | d);
        }
    }

    // Two faults of the service drawing the art comes from (Thor's screenshots):
    // - its numbered callouts sit outside the panel, their leader lines reach in: short ticks at the
    //   edges, and one (x 1036) up to the Phrase REC key. A line that starts outside the panel is dropped.
    // - the LFO1 frame has no top edge between its corners (frame units 40.5 to 186.1 at y 20.1).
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
            // the frame line itself (width 0.49), not the thin twin drawn under its corners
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

    // The data dial: a large gradient disc and a dimple drawn in its own clip. The dimple's clip run and
    // everything up to its pop turn with the encoder.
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
        const float k = art_w / panel_frame_w;  // frame units to art units
        int count = sizeof panel_pots / sizeof panel_pots[0];
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            Moving& m = moving[i];
            float px = p.x * k, py = p.y * k;
            int first = -1, last = -1;
            std::vector<int> picked;
            if (p.slider) {
                // The cap: below the track, within the cap's width, not the ticks left of the track.
                for (int r = 0; r < (int)runs.size(); r++) {
                    if (runs[r].mode >= 4 || runs[r].points.empty()) continue;
                    float x0, y0, x1, y1;
                    box(runs[r], x0, y0, x1, y1);
                    if (x0 >= px - 14 * k && x1 <= px + 14 * k && y0 >= py + 36 * k && y1 <= py + 92 * k) picked.push_back(r);
                }
                m.travel = 88 * k;
            } else {
                // The body: a grey fill whose box centre is the knob centre.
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
                    // Some knobs (Osc2 Range) have no body fill: take the centre from the knurled ring.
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
                float radius = (by1 - by0) / 2;  // the height: Bezier handles widen the box sideways
                m.radius = radius;
                double sx = 0, sy = 0;  // the face marks' fill centroid points where the knob points
                long sn = 0;
                for (int r = 0; r < (int)runs.size(); r++) {
                    const Run& run = runs[r];
                    if (r == body || run.mode >= 4 || run.points.empty()) continue;  // the light pointer line turns too
                    int figures = (int)std::count(run.kinds.begin(), run.kinds.end(), (uint8_t)0);
                    if (figures > 8) continue;  // the knurled ring
                    bool inside = true;  // every point of the shape on the knob's face
                    for (size_t j = 0; j + 1 < run.points.size() && inside; j += 2)
                        if (std::hypot(run.points[j] - m.cx, run.points[j + 1] - m.cy) > radius * 1.02f) inside = false;
                    if (!inside) continue;
                    picked.push_back(r);
                    // the pointer's dark fill only
                    if (run.mode == 2 && run.argb == 0xff6d6e71) for (size_t j = 0; j + 1 < run.points.size(); j += 2) { sx += run.points[j] - m.cx; sy += run.points[j + 1] - m.cy; sn++; }
                }
                // The scale's end marks: the small dark fills just outside the knob, below its centre.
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
                if (!sn) for (int r : picked) if (runs[r].mode == 2)  // no dark pointer: any face fill
                    for (size_t j = 0; j + 1 < runs[r].points.size(); j += 2) { sx += runs[r].points[j] - m.cx; sy += runs[r].points[j + 1] - m.cy; sn++; }
                if (sn) m.rest = (float)(atan2(sx, -sy) * 180 / 3.14159265);
            }
            if (picked.empty()) continue;
            first = picked.front(); last = picked.back();
            // Clip pairs nested between them belong to the part too; an unmatched push or pop belongs to
            // an outer clip and stays in the static art, so its layers stay balanced.
            for (int r : picked) { runs[r].moving = true; m.runs.push_back(r); }
            std::vector<int> open;
            for (int r = first; r <= last; r++) {
                if (runs[r].mode == 4) open.push_back(r);
                else if (runs[r].mode == 5 && !open.empty()) {
                    int push = open.back();
                    open.pop_back();
                    bool whole = true;  // only a clip whose whole content moves goes with it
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
            if (getenv("OB12_PANEL_DEBUG")) fprintf(stderr, "%-18s runs %3zu centre %.1f %.1f rest %.0f range %.0f..%.0f\n", p.name, m.runs.size(), m.cx / k, m.cy / k, m.rest, m.lo, m.hi);
        }
    }

    // A control's moving parts at its value, drawn over the static art.
    void draw_moving(float scale) {
        int count = sizeof panel_pots / sizeof panel_pots[0];
        ID2D1SolidColorBrush* paint = brush;
        // The art's rails stop where the resting cap hides them; carry each down to as far below the
        // bottom tick as the rail reaches above the top one, with its slot. Frame units, then scaled.
        const float f = scale * art_w / panel_frame_w;
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            if (!p.slider || !moving[i].found) continue;
            // On the unit a slider is a plain black slit: cover the art's drawn slot frame (x +-3.7, the
            // art's slot from y -43.7, carried down to the bottom tick) with the panel and lay the slit.
            float top = p.y - 44.6f, bottom = p.y + 81;
            paint->SetColor(color(panel_now().panel));
            target->FillRectangle(D2D1::RectF((p.x - 5.2f) * f, top * f, (p.x + 5.2f) * f, (bottom + 0.9f) * f), paint);
            paint->SetColor(color(0xff0c0c0e));
            target->FillRectangle(D2D1::RectF((p.x - 0.9f) * f, (p.y - 43.6f) * f, (p.x + 0.8f) * f, (bottom - 2.1f) * f), paint);
        }
        for (int i = 0; i < count; i++) {
            const Moving& m = moving[i];
            if (!m.found) continue;
            float value = pot_value[i] / 255.f;
            D2D1::Matrix3x2F place = panel_pots[i].slider
                ? D2D1::Matrix3x2F::Translation(0, -value * m.travel)
                : D2D1::Matrix3x2F::Rotation(m.lo + value * (m.hi - m.lo) - m.rest, D2D1::Point2F(m.cx, m.cy));
            target->SetTransform(place * D2D1::Matrix3x2F::Scale(scale, scale) * shift());
            size_t depth = 0;
            for (int r : m.runs) {
                const Run& run = runs[r];
                if (run.mode == 4) {
                    if (depth == live_layers.size()) { ID2D1Layer* l = nullptr; target->CreateLayer(&l); live_layers.push_back(l); }
                    target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), run.geometry), live_layers[depth++]);
                } else if (run.mode == 5) {
                    if (depth) { target->PopLayer(); depth--; }
                } else {
                    paint->SetColor(color(run.argb));
                    if (run.mode == 3) target->DrawGeometry(run.geometry, paint, run.width);
                    else fill(target, run, paint);
                }
            }
            while (depth) { target->PopLayer(); depth--; }
        }
        if (dial.found) {  // the dial's dimple, turned by the encoder
            target->SetTransform(D2D1::Matrix3x2F::Rotation(dial_angle, D2D1::Point2F(dial.cx, dial.cy)) * D2D1::Matrix3x2F::Scale(scale, scale) * shift());
            size_t depth = 0;
            for (int r : dial.runs) {
                const Run& run = runs[r];
                if (run.mode == 4) {
                    if (depth == live_layers.size()) { ID2D1Layer* l = nullptr; target->CreateLayer(&l); live_layers.push_back(l); }
                    target->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), run.geometry), live_layers[depth++]);
                } else if (run.mode == 5) {
                    if (depth) { target->PopLayer(); depth--; }
                } else {
                    paint->SetColor(color(run.argb));
                    if (run.mode == 3) target->DrawGeometry(run.geometry, paint, run.width);
                    else fill(target, run, paint);
                }
            }
            while (depth) { target->PopLayer(); depth--; }
        }
        target->SetTransform(shift());
    }

    void build_geometry() {
        for (auto& r : runs) {
            if (r.geometry || r.mode == 5) continue;
            factory->CreatePathGeometry(&r.geometry);
            ID2D1GeometrySink* sink = nullptr;
            r.geometry->Open(&sink);
            sink->SetFillMode(r.mode == 2 ? D2D1_FILL_MODE_ALTERNATE : D2D1_FILL_MODE_WINDING);
            const float* q = r.points.data();
            bool open = false;
            D2D1_FIGURE_BEGIN begin = r.mode == 3 ? D2D1_FIGURE_BEGIN_HOLLOW : D2D1_FIGURE_BEGIN_FILLED;
            for (uint8_t kind : r.kinds) {
                switch (kind) {
                case 0:
                    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    sink->BeginFigure(D2D1::Point2F(q[0], q[1]), begin);
                    open = true;
                    q += 2;
                    break;
                case 1:
                    sink->AddLine(D2D1::Point2F(q[0], q[1]));
                    q += 2;
                    break;
                case 2:
                    sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(q[0], q[1]), D2D1::Point2F(q[2], q[3]), D2D1::Point2F(q[4], q[5])));
                    q += 6;
                    break;
                case 3:
                    if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    open = false;
                    break;
                }
            }
            if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            sink->Release();
        }
    }

    ID2D1Bitmap* load_image(const wchar_t* name) {
        ID2D1Bitmap* bitmap = nullptr;
        IWICImagingFactory* wic = nullptr;
        IWICBitmapDecoder* decoder = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* converter = nullptr;
        std::wstring path = skin_folder + L"\\" + name;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder)) &&
            SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&converter)) &&
            SUCCEEDED(converter->Initialize(frame, GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeMedianCut)))
            target->CreateBitmapFromWicBitmap(converter, nullptr, &bitmap);
        release(converter); release(frame); release(decoder); release(wic);
        return bitmap;
    }

    // The images are made once per render target. One missing: the vector panel is drawn instead.
    bool photo_ready() {
        if (!photo_on() || !target) return false;
        if (!photo_surface) {
            photo_surface = load_image(L"surface.png");
            photo_knob = load_image(L"knob.png");
            photo_cap = load_image(L"slider_cap.png");
            photo_key = load_image(L"key.png");
            photo_wheel = load_image(L"data_wheel.png");
            if (photo_surface)
                target->CreateBitmapBrush(photo_surface, D2D1::BitmapBrushProperties(D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_WRAP), &photo_brush);
        }
        return photo_brush && photo_knob && photo_cap && photo_key && photo_wheel;
    }

    // The photographed keys go with every panel but the unit's own colours, whose keys are drawn.
    bool keys_ready() {
        if (!photo_available || current_colours() == 0 || !target) return false;
        if (!kb_tried) {
            kb_tried = true;
            photo_kb[0] = load_image(L"key_white.png");
            photo_kb[1] = load_image(L"key_white_down.png");
            photo_kb[2] = load_image(L"key_black.png");
            photo_kb[3] = load_image(L"key_black_down.png");
            photo_kb_mid[0] = load_image(L"key_white_mid.png");
            photo_kb_mid[1] = load_image(L"key_black_mid.png");
            static const wchar_t* names[6] = {L"key_white", L"key_white_down", L"key_black", L"key_black_down", L"key_white_mid", L"key_black_mid"};
            kb_whites = kb_blacks = 1;
            for (int v = 0; v < 3; v++) {
                for (int k = 0; k < 6; k++) photo_kb_more[v][k] = load_image((std::wstring(names[k]) + L"_" + std::to_wstring(v + 2) + L".png").c_str());
                if (kb_whites == v + 1 && photo_kb_more[v][0] && photo_kb_more[v][1]) kb_whites = v + 2;
                if (kb_blacks == v + 1 && photo_kb_more[v][2] && photo_kb_more[v][3]) kb_blacks = v + 2;
            }
        }
        return photo_kb[0] && photo_kb[1] && photo_kb[2] && photo_kb[3];
    }

    // The surface tile covers 1400 frame units, so its grain keeps its size against the controls.
    void aim_surface(float s, float dx) {
        float k = 1400 * s / photo_surface->GetSize().width;
        photo_brush->SetTransform(D2D1::Matrix3x2F::Scale(k, k) * D2D1::Matrix3x2F::Translation(dx, 0));
    }

    // The photo skin's controls, in place of draw_moving: the vector bodies stay in the art below and
    // each image covers its own. Frame units times s, under shift().
    void draw_photo(float s) {
        const float kf = art_w / panel_frame_w;  // art units a frame unit
        D2D1::Matrix3x2F keep;
        target->GetTransform(&keep);
        auto shadow = [&](float cx, float cy, float w, float h, bool round) {
            for (int pass = 0; pass < 2; pass++) {
                float grow = pass ? 1.04f : 1.12f, drop = (pass ? 0.05f : 0.10f) * h;
                brush->SetColor(D2D1::ColorF(0, 0, 0, 0.20f));
                if (round) target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + drop), w * grow / 2, h * grow / 2), brush);
                else target->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - w * grow / 2, cy - h * grow / 2 + drop, cx + w * grow / 2, cy + h * grow / 2 + drop), h * 0.2f, h * 0.2f), brush);
            }
        };
        auto image = [&](ID2D1Bitmap* b, float cx, float cy, float w, float h, float angle) {
            if (angle != 0) target->SetTransform(D2D1::Matrix3x2F::Rotation(angle, D2D1::Point2F(cx, cy)) * keep);
            target->DrawBitmap(b, D2D1::RectF(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            if (angle != 0) target->SetTransform(keep);
        };
        int count = sizeof panel_pots / sizeof panel_pots[0];
        // A slider's slot: the surface over the art's slot frame, then the slit, as draw_moving lays them.
        aim_surface(s, -left());
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            if (!p.slider) continue;
            float top = p.y - 44.6f, bottom = p.y + 81;
            target->FillRectangle(D2D1::RectF((p.x - 5.2f) * s, top * s, (p.x + 5.2f) * s, (bottom + 0.9f) * s), photo_brush);
            brush->SetColor(color(0xff0c0c0e));
            target->FillRectangle(D2D1::RectF((p.x - 1.4f) * s, (p.y - 43.6f) * s, (p.x + 1.4f) * s, (bottom - 2.1f) * s), brush);
        }
        const float key_w = 46 * s, key_h = key_w * photo_key->GetSize().height / photo_key->GetSize().width;
        for (const PanelKey& k : panel_keys) {
            bool cursor = k.x > 1700 && k.x < 1800 && k.y > 490 && k.y < 580;  // the cursor pad keeps its own shapes
            if (cursor) continue;
            float kx = k.x, ky = k.y;
            spot(kx, ky);
            shadow(kx * s, ky * s, key_w, key_h, true);
            image(photo_key, kx * s, ky * s, key_w, key_h, 0);
        }
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            const Moving& m = moving[i];
            float value = pot_value[i] / 255.f;
            if (p.slider) {
                float travel = m.found ? m.travel / kf : 88;
                float cy = (m.found ? (m.by0 + m.by1) / 2 / kf : p.y + 44) - value * travel;
                float w = 34 * s, h = w * photo_cap->GetSize().height / photo_cap->GetSize().width;
                shadow(p.x * s, cy * s, w, h, false);
                image(photo_cap, p.x * s, cy * s, w, h, 0);
            } else {
                float r = (m.found && m.radius > 0 ? m.radius / kf : 27) * 1.16f * s;
                float angle = m.found ? m.lo + value * (m.hi - m.lo) : -135 + value * 270;
                shadow(p.x * s, p.y * s, 2 * r, 2 * r, true);
                image(photo_knob, p.x * s, p.y * s, 2 * r, 2 * r, angle);
            }
        }
        float r = panel_dial_r * 1.04f * s;
        shadow(panel_dial_x * s, panel_dial_y * s, 2 * r, 2 * r, true);
        image(photo_wheel, panel_dial_x * s, panel_dial_y * s, 2 * r, 2 * r, dial_angle != 0 ? dial_angle : 0.001f);
    }

    void render_art() {
        release(art);
        if (!target || width < 8 || height < 8) return;
        photo_shown = photo_ready();
        ID2D1BitmapRenderTarget* layer = nullptr;
        if (FAILED(target->CreateCompatibleRenderTarget(D2D1::SizeF((float)width, (float)height), &layer))) return;
        ID2D1SolidColorBrush* paint = nullptr;
        layer->CreateSolidColorBrush(D2D1::ColorF(0), &paint);
        layer->BeginDraw();
        layer->Clear(color(panel_now().panel));
        if (photo_shown) {
            aim_surface(sx(), 0);
            layer->FillRectangle(D2D1::RectF(0, 0, (float)width, (float)height), photo_brush);
        }
        float scale = art_scale();
        layer->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) * shift());
        std::vector<ID2D1Layer*> clips;
        size_t depth = 0;
        for (auto& r : runs) {
            if (r.moving) continue;
            if (r.mode == 4) {
                if (depth == clips.size()) {
                    ID2D1Layer* l = nullptr;
                    layer->CreateLayer(&l);
                    clips.push_back(l);
                }
                layer->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), r.geometry), clips[depth++]);
            } else if (r.mode == 5) {
                layer->PopLayer();
                depth--;
            } else {
                paint->SetColor(color(r.argb));
                if (r.mode == 3) layer->DrawGeometry(r.geometry, paint, r.width);
                else fill(layer, r, paint);
            }
        }
        draw_panel_c(layer, paint);
        layer->EndDraw();
        for (auto* l : clips) l->Release();
        layer->GetBitmap(&art);
        paint->Release();
        layer->Release();
    }

    // Panel C, drawn in the art's style (cream frames and print, black keys) from the service
    // manual's sheet and Thor's photos: WHEEL MODE, KEYBOARD SENSE, and the ribbon's two keys.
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

    void draw_panel_c(ID2D1RenderTarget* t, ID2D1SolidColorBrush* paint) {
        float s = sx();
        t->SetTransform(shift());
        auto P = [&](float x, float y) { spot(x, y); return D2D1::Point2F(x * s, y * s); };
        const float x0 = -226, x1 = -12, line = 2.7f * s;
        paint->SetColor(color(panel_now().print));
        struct Box { float y0, y1, bar; bool title_top; const wchar_t* title; };
        const Box boxes[] = {{20, 230, 38, true, L"WHEEL MODE"}, {250, 440, 422, false, L"KEYBOARD SENSE"}, {460, 667, 649, false, L"RIBBON"}};
        IDWriteFactory* dw = nullptr;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dw);
        IDWriteTextFormat* title = nullptr, *label = nullptr;
        if (dw) {
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_CONDENSED, 13.5f * s, L"", &title);
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_CONDENSED, 10.5f * s, L"", &label);
            for (auto* f : {title, label}) if (f) { f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
        }
        auto text = [&](IDWriteTextFormat* f, const wchar_t* str, float cx, float cy) {
            spot(cx, cy);
            if (f) t->DrawText(str, (UINT32)wcslen(str), f, D2D1::RectF((cx - 110) * s, (cy - 10) * s, (cx + 110) * s, (cy + 10) * s), paint);
        };
        for (const Box& b : boxes) {
            if (bottom_on() && &b == &boxes[2]) continue;  // on the unit the ribbon's keys stand free
            D2D1_POINT_2F a = P(x0, b.y0), c = P(x1, b.y1);
            float corner = (bottom_on() ? 9 : 15) * s;
            t->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(a.x, a.y, c.x, c.y), corner, corner), paint, line);
            t->DrawLine(P(x0, b.bar), P(x1, b.bar), paint, line);
            text(title, b.title, (x0 + x1) / 2, b.title_top ? (b.y0 + b.bar) / 2 : (b.bar + b.y1) / 2);
        }
        text(label, L"STND", -195, 82);
        text(label, L"M.MORPH", -145, 82);
        text(label, L"AFTERTOUCH", -68, 96);
        text(label, L"EXCHANGE", -68, 111);
        text(label, L"VELOCITY", -170, 372);
        text(label, L"AFTERTOUCH", -68, 372);
        text(label, L"RELATIVE", -170, 592);
        text(label, L"HOLD", -68, 592);
        for (const PanelLed& led : panel_leds) {  // the small indicators' unlit dots
            if (led.x >= 0 || led.lamp) continue;
            paint->SetColor(color(0xff0c0c0e));
            t->FillEllipse(D2D1::Ellipse(P(led.x, led.y), 3.4f * s, 3.4f * s), paint);
            paint->SetColor(color(panel_now().print));
            t->DrawEllipse(D2D1::Ellipse(P(led.x, led.y), 3.6f * s, 3.6f * s), paint, 0.9f * s);
        }
        for (const PanelKey& k : panel_keys) {  // black keys like the art's
            if (k.x >= 0) continue;
            paint->SetColor(color(0xff141416));
            t->FillEllipse(D2D1::Ellipse(P(k.x, k.y), 21 * s, 12 * s), paint);
            paint->SetColor(color(0xff3a3a3e));
            t->FillEllipse(D2D1::Ellipse(P(k.x - 3, k.y - 4), 13 * s, 5 * s), paint);
        }
        if (bottom_on()) {
            // As on the unit: a line joins the ribbon's two keys and runs on from HOLD, round the
            // corner, to the ribbon's end; the model's name stands under the ribbon.
            const float ky = panel_frame_h + 238, ry = panel_frame_h + 319;
            paint->SetColor(color(panel_now().print));
            t->DrawLine(P(366 + 24, ky), P(457 - 24, ky), paint, line * 0.7f);
            t->DrawLine(P(457 + 24, ky), P(534, ky), paint, line * 0.7f);
            t->DrawLine(P(534, ky), P(534, ry), paint, line * 0.7f);
            t->DrawLine(P(534, ry), P(509, ry), paint, line * 0.7f);
            IDWriteTextFormat* name = nullptr;
            if (dw) dw->CreateTextFormat(L"Times New Roman", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 62 * s, L"", &name);
            if (name) {
                name->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                name->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                t->DrawText(L"OB•12", 5, name, D2D1::RectF(250 * s, (panel_frame_h + 350) * s, 540 * s, (panel_frame_h + 428) * s), paint);
                name->Release();
            }
            // Left of it, where the unit carries its maker's name, the emulator's author: a heavy serif
            // wordmark of our own drawing, on the model name's baseline.
            // With maker.png in the skin folder it is that nameplate (emblem and lettering), 46 units high, on the middle line of the model's name.
            if (photo_available && target && !maker_tried) { maker_tried = true; photo_maker = load_image(L"maker.png"); }
            IDWriteTextFormat* maker = nullptr;
            if (photo_maker) {
                D2D1_SIZE_F size = photo_maker->GetSize();
                float h = 46, w = h * size.width / std::max(1.f, size.height);
                D2D1_RECT_F to = D2D1::RectF((290 - w) * s, (panel_frame_h + 391.5f - h / 2) * s, 290 * s, (panel_frame_h + 391.5f + h / 2) * s);
                t->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);  // an opacity mask asks for it
                t->FillOpacityMask(photo_maker, paint, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &to, nullptr);
                t->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            } else if (dw) dw->CreateTextFormat(L"Georgia", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 46 * s, L"", &maker);
            if (maker) {
                maker->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
                maker->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                t->DrawText(L"Tuth", 4, maker, D2D1::RectF(100 * s, (panel_frame_h + 360) * s, 300 * s, (panel_frame_h + 428) * s), paint);
                maker->Release();
            }
        }
        if (label) label->Release();
        if (title) title->Release();
        if (dw) dw->Release();
    }

    void make_target() {
        if (target || !window) return;
        RECT rc;
        GetClientRect(window, &rc);
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
        props.dpiX = props.dpiY = 96;  // one unit is one pixel
        if (FAILED(factory->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(window, D2D1::SizeU(rc.right, rc.bottom)), &hwnd_target))) return;
        target = hwnd_target;
        target->CreateSolidColorBrush(D2D1::ColorF(0), &brush);
        lcd_valid = false;  // the LCD bitmap is made at its device size in draw_lcd
        render_art();
    }

    void drop_target() {
        for (auto* l : live_layers) l->Release();
        live_layers.clear();
        for (auto& b : photo_kb) release(b);
        for (auto& b : photo_kb_mid) release(b);
        for (auto& row : photo_kb_more) for (auto& b : row) release(b);
        release(photo_maker);
        maker_tried = false;
        kb_tried = false;
        release(photo_brush); release(photo_surface); release(photo_knob); release(photo_cap); release(photo_key); release(photo_wheel);
        release(art); release(lcd); release(brush); release(target);
        hwnd_target = nullptr;
    }

    void scale_menu(LPARAM at) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING | (prefs_open ? MF_CHECKED : 0), prefs_command, L"Preferences...");
        AppendMenuW(menu, MF_STRING | (bottom_on() ? MF_CHECKED : 0), bottom_command, L"Keyboard section");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, syx_command, L"Load .syx / .mid into MIDI IN...");
        size_t sent = engine.sysex_sent();
        wchar_t dump_text[96];
        swprintf(dump_text, 96, L"Save MIDI OUT sysex as .syx (%zu bytes)...", sent);
        AppendMenuW(menu, MF_STRING | (sent ? 0 : MF_GRAYED), dump_command, dump_text);
        AppendMenuW(menu, MF_STRING, factory_command, L"Reset memory to factory...");
        HMENU gain = CreatePopupMenu();
        int now_db = PanelView::output_gain_db();
        for (int db = 0; db <= 24; db++) {
            wchar_t text[16];
            swprintf(text, 16, db ? L"+%d dB" : L"0 dB", db);
            AppendMenuW(gain, MF_STRING | (db == now_db ? MF_CHECKED : 0), gain_command + db, text);
        }
        wchar_t gain_text[48];
        swprintf(gain_text, 48, L"Output gain (now %ls%d dB)", now_db ? L"+" : L"", now_db);
        AppendMenuW(menu, MF_POPUP, (UINT_PTR)gain, gain_text);
        // The panel and the display are chosen on the preferences page, not here.
        if (width_request) AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (width_request) for (int percent : scale_percents) {
            wchar_t text[16];
            swprintf(text, 16, L"%d%%", percent);
            bool now = std::abs(width - PanelView::base_width * percent / 100) < 4;
            AppendMenuW(menu, MF_STRING | (now ? MF_CHECKED : 0), scale_command + percent, text);
        }
        POINT p = {GET_X_LPARAM(at), GET_Y_LPARAM(at)};
        ClientToScreen(window, &p);
        TrackPopupMenu(menu, TPM_RIGHTBUTTON, p.x, p.y, 0, window, nullptr);
        DestroyMenu(menu);
    }

    void load_sysex() {
        wchar_t name[MAX_PATH] = {};
        OPENFILENAMEW ofn = {sizeof ofn};
        ofn.hwndOwner = window;
        ofn.lpstrFilter = L"System exclusive (*.syx, *.mid)\0*.syx;*.mid\0All files\0*.*\0";
        ofn.lpstrFile = name;
        ofn.nMaxFile = MAX_PATH;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
        if (!GetOpenFileNameW(&ofn)) return;
        std::vector<uint8_t> data;
        std::string problem = Engine::read_sysex(name, data);
        if (!problem.empty()) { MessageBoxA(window, problem.c_str(), "OB-12", MB_ICONWARNING); return; }
        engine.send_sysex(data.data(), (int)data.size());
    }
    void save_dump() {
        wchar_t name[MAX_PATH] = L"OB-12 dump.syx";
        OPENFILENAMEW ofn = {sizeof ofn};
        ofn.hwndOwner = window;
        ofn.lpstrFilter = L"System exclusive (*.syx)\0*.syx\0";
        ofn.lpstrFile = name;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrDefExt = L"syx";
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
        if (!GetSaveFileNameW(&ofn)) return;
        std::vector<uint8_t> data;
        engine.sysex_sent(&data);
        std::ofstream f(name, std::ios::binary);
        f.write((const char*)data.data(), data.size());
    }
    void reset_memory() {
        if (MessageBoxW(window, L"Delete the stored memory (user programs, timbres, settings)?\n"
                                L"The factory memory comes back the next time the plug-in loads.",
                        L"OB-12", MB_OKCANCEL | MB_ICONWARNING) == IDOK)
            engine.forget_flash();
    }

    // The LCD as a dot matrix, like the EII panel: every pixel a dot of the same size with a gap,
    // computed at the exact device size and drawn 1:1, so no column is doubled by scaling.
    // A pixel's colour is the area of each dot it covers, so dots stay even at any scale.
    std::vector<uint32_t> lcd_pixels;
    uint8_t lcd_shown[30 * 64] = {};
    int lcd_w = 0, lcd_h = 0;
    int lcd_skin = 0;  // the colours the bitmap was made in
    bool lcd_valid = false;

    // Per device column (or row): which LCD cells it overlaps and by how much of a dot.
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

    void draw_lcd(float s) {
        int x0 = (int)lroundf(panel_lcd_x0 * s), y0 = (int)lroundf(panel_lcd_y0 * s);
        int w = (int)lroundf(panel_lcd_x1 * s) - x0, h = (int)lroundf(panel_lcd_y1 * s) - y0;
        if (w < 8 || h < 4) return;
        bool fresh = engine.lcd(lcd_bits);
        if (!fresh && !lcd_valid) return;
        bool changed = fresh && memcmp(lcd_bits, lcd_shown, sizeof lcd_bits) != 0;
        const PanelSkin& skin = panel_skins[current_skin()];
        if (lcd_skin != current_skin()) { lcd_skin = current_skin(); lcd_valid = false; }  // chosen in any open panel
        if (!lcd || w != lcd_w || h != lcd_h) {
            release(lcd);
            if (FAILED(target->CreateBitmap(D2D1::SizeU(w, h), D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &lcd))) return;
            lcd_w = w; lcd_h = h;
            changed = true;
        }
        if (changed || !lcd_valid) {
            if (fresh) memcpy(lcd_shown, lcd_bits, sizeof lcd_bits);
            std::vector<int> fx, fy;
            std::vector<float> cx, cy;
            dot_cover(w, 240, fx, cx);
            dot_cover(h, 64, fy, cy);
            // A set bit is background. Gap, unlit dot and lit dot colours, R G B.
            // The unit's blue-white backlight with blue-violet dots (Thor's photo of the SYSTEM READY page)
            // is panel_skins[0]; the menu offers others.
            const float* gap = skin.gap; const float* off = skin.off; const float* on = skin.on;
            lcd_pixels.assign((size_t)w * h, 0);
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
                uint32_t c = 0xff000000;
                for (int k = 0; k < 3; k++) {
                    float v = gap[k] * rest + off[k] * unlit + on[k] * lit;
                    c |= (uint32_t)std::min(255.f, v + 0.5f) << (16 - 8 * k);
                }
                lcd_pixels[(size_t)py * w + px] = c;
            }
            lcd->CopyFromMemory(nullptr, lcd_pixels.data(), w * 4);
            lcd_valid = true;
        }
        target->DrawBitmap(lcd, D2D1::RectF((float)x0, (float)y0, (float)(x0 + w), (float)(y0 + h)), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    }

    // The panel drawn into a WIC bitmap and saved as PNG, off screen: for checking it by eye.
    bool save_image(const char* path) {
        if (const char* a = getenv("OB12_PANEL_SHOT_DIAL")) dial_angle = (float)atof(a);  // study: dial angle for a shot
        if (const char* v = getenv("OB12_PANEL_SHOT_VALUE"))  // study: every pot at this value, 0-255
            for (int& value : pot_value) value = atoi(v);
        if (const char* k = getenv("OB12_PANEL_SHOT_KEY")) down_key = atoi(k);  // study: this key of panel_keys shown as held
        if (const char* n = getenv("OB12_PANEL_SHOT_NOTE")) {  // study: this note of the keyboard section shown as held
            kb_note = atoi(n);
            const char* t = getenv("OB12_PANEL_SHOT_TRAVEL");  // and this far down, 0 to 1
            kb_travel[kb_note & 127] = t ? (float)atof(t) : 1.f;
            kb_frozen = true;
        }
        drop_target();
        IWICImagingFactory* wic = nullptr;
        IWICBitmap* bitmap = nullptr;
        bool ok = false;
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic))) &&
            SUCCEEDED(wic->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap))) {
            D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
            if (SUCCEEDED(factory->CreateWicBitmapRenderTarget(bitmap, props, &target))) {
                target->CreateSolidColorBrush(D2D1::ColorF(0), &brush);
                lcd_valid = false;
                render_art();
                paint();
                drop_target();
                wchar_t wide[MAX_PATH];
                MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, MAX_PATH);
                IWICStream* stream = nullptr;
                IWICBitmapEncoder* encoder = nullptr;
                IWICBitmapFrameEncode* frame = nullptr;
                if (SUCCEEDED(wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(wide, GENERIC_WRITE)) &&
                    SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) && SUCCEEDED(encoder->Initialize(stream, WICBitmapEncoderNoCache)) &&
                    SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr))) {
                    frame->SetSize(width, height);
                    WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
                    frame->SetPixelFormat(&format);
                    ok = SUCCEEDED(frame->WriteSource(bitmap, nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
                }
                release(frame); release(encoder); release(stream);
            }
        }
        release(bitmap); release(wic);
        if (window) InvalidateRect(window, nullptr, FALSE);
        return ok;
    }

    // The canvas: Panel C's column (panel_c_w frame units), then the art. art_scale is pixels per art
    // unit, sx pixels per frame unit, left the column's width in whole pixels.
    // Panel C has its column only without the keyboard section; with it, it sits left of the keys.
    float col_w() const { return bottom_on() ? 0 : panel_c_w; }
    float art_scale() const { return std::min(width / (art_w * (1 + col_w() / panel_frame_w)), height / (art_h * tall())); }
    float sx() const { return art_scale() * art_w / panel_frame_w; }
    float left() const { return roundf(col_w() * sx()); }
    D2D1::Matrix3x2F shift() const { return D2D1::Matrix3x2F::Translation(left(), 0); }

    // ---------------------------------------------------------------- the keyboard section
    // Under the panel, as on the unit: pitch and modulation wheels, the ribbon and 49
    // keys, C2 to C6. The keys and the wheels go to the Master's MIDI input on channel 1, as a
    // keyboard on MIDI IN would. Frame units from the window's left edge; the panel ends at 687.
    bool bottom_shown = false;
    int kb_note = -1;         // the key held by the mouse, a MIDI note
    float kb_travel[128] = {};  // how far down each key is drawn, 0 to 1: about 45 ms each way
    ULONGLONG kb_tick = 0;      // when the travel was last moved on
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
    bool bottom_down(float x, float y) {  // frame units; false: not on the keyboard section
        if (!bottom_on() || y < panel_frame_h) return false;
        SetCapture(window);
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
        ReleaseCapture();
    }

    void draw_bottom(float s) {
        // The ground is the art layer's: Panel C is drawn on it, right of the wheels.
        auto rect = [&](float x0, float y0, float x1, float y1) { return D2D1::RectF(x0 * s, y0 * s, x1 * s, y1 * s); };
        // The wheels stand where MIDI IN last put them, unless the mouse holds one.
        if (!wheel_drag) {
            pitch_pos = std::max(-1.f, (engine.wheel(0) - 8192) / 8191.f);
            mod_pos = engine.wheel(1) / 127.f;
        }
        // The wheels in their wells, the ribbon.
        for (int i = 0; i < 2; i++) {
            float x = i ? mod_x : pitch_x, at = i ? mod_pos : (pitch_pos + 1) / 2;
            brush->SetColor(color(0xff09090b));
            target->FillRoundedRectangle(D2D1::RoundedRect(rect(x - 6, wy0 - 8, x + wheel_w + 6, wy1 + 8), 8 * s, 8 * s), brush);
            brush->SetColor(color(0xff232428));
            target->FillRoundedRectangle(D2D1::RoundedRect(rect(x, wy0, x + wheel_w, wy1), 14 * s, 14 * s), brush);
            brush->SetColor(color(0xff34363b));
            for (int k = 1; k < 12; k++) {  // the grip ribs move with the wheel
                float y = wy0 + fmodf(k * (wy1 - wy0) / 12 + (0.5f - at) * 60 + 600, wy1 - wy0);
                target->DrawLine(D2D1::Point2F((x + 6) * s, y * s), D2D1::Point2F((x + wheel_w - 6) * s, y * s), brush, 2 * s);
            }
            float y = wy1 - at * (wy1 - wy0);
            brush->SetColor(color(0xffd6d6d4));
            target->FillRectangle(rect(x + 8, y - 2.5f, x + wheel_w - 8, y + 2.5f), brush);
        }
        brush->SetColor(color(0xff09090b));
        target->FillRoundedRectangle(D2D1::RoundedRect(rect(120, panel_frame_h + 296, 507, panel_frame_h + 342), 4 * s, 4 * s), brush);
        if (ribbon_at >= 0) {  // where the finger is
            float fx = rib_x0 + 10 + ribbon_at * (rib_x1 - rib_x0 - 20);
            brush->SetColor(D2D1::ColorF(1, 1, 1, 0.16f));
            target->FillRoundedRectangle(D2D1::RoundedRect(rect(fx - 16, rib_y0 + 4, fx + 16, rib_y1 - 4), 6 * s, 6 * s), brush);
            brush->SetColor(D2D1::ColorF(1, 1, 1, 0.30f));
            target->FillRoundedRectangle(D2D1::RoundedRect(rect(fx - 6, rib_y0 + 8, fx + 6, rib_y1 - 8), 4 * s, 4 * s), brush);
        }
        IDWriteFactory* dw = nullptr;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dw);
        IDWriteTextFormat* label = nullptr;
        if (dw) dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_CONDENSED, 13.5f * s, L"", &label);
        if (label) {
            label->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            brush->SetColor(color(panel_now().print));
            target->DrawText(L"PITCH", 5, label, rect(pitch_x - 30, wy1 + 14, pitch_x + wheel_w + 30, wy1 + 34), brush);
            target->DrawText(L"MODULATION", 10, label, rect(mod_x - 30, wy1 + 14, mod_x + wheel_w + 30, wy1 + 34), brush);
        }
        release(label); release(dw);
        // The keys on their bed: whites, then the sharps over them.
        const float ww = (kx1 - kx0) / 29;
        // Above the keys the case falls away to them in a narrow bevel, as wide as the margin between
        // the frames' bottom line and the bevel itself; the far ends of the keys show in it, the whites
        // light and the sharps dark. Left of the keys the same bevel runs down the side of their well.
        const float by0 = panel_h, by1 = ky0 - 1, bx0 = kx0 - 6 - (by1 - by0);
        auto bevel = [&](const D2D1_RECT_F& r) {
            if (photo_shown) { aim_surface(s, 0); target->FillRectangle(r, photo_brush); }
            else { brush->SetColor(color(panel_now().panel)); target->FillRectangle(r, brush); }
            brush->SetColor(D2D1::ColorF(0, 0, 0, 0.30f));
            target->FillRectangle(r, brush);
        };
        bevel(rect(bx0, by0, kx1 + 6, by1));
        bevel(rect(bx0, by1, kx0 - 6, panel_h + bottom_h));
        brush->SetColor(D2D1::ColorF(1, 1, 1, 0.16f));  // its upper edge catches the light
        target->FillRectangle(rect(bx0, by0, kx1 + 6, by0 + 1.2f), brush);
        target->FillRectangle(rect(bx0, by0, bx0 + 1.2f, panel_h + bottom_h), brush);
        brush->SetColor(D2D1::ColorF(1, 1, 1, 0.10f));
        for (int w = 0; w < 29; w++)
            for (int i = 0; i < 2; i++)
                target->FillRectangle(rect(kx0 + w * ww + 3 + i * 4, by0 + 3 + i * 2, kx0 + (w + 1) * ww - 3 - i * 4, by1), brush);
        brush->SetColor(D2D1::ColorF(0, 0, 0, 0.34f));
        for (int w = 0; w < 28; w++)
            if (sharp_after(w)) target->FillRectangle(rect(kx0 + (w + 1) * ww - ww * 0.3f, by0 + 3, kx0 + (w + 1) * ww + ww * 0.3f, by1), brush);
        brush->SetColor(color(0xff0b0b0d));
        target->FillRectangle(rect(kx0 - 6, by1, kx1 + 6, ky1), brush);
        const bool photo_keys = keys_ready();
        // A key goes down and comes up in about 45 ms, through its half way picture.
        ULONGLONG now = GetTickCount64();
        float step = kb_frozen ? 0 : std::min(1.f, (float)(now - kb_tick) / 45.f);
        kb_tick = now;
        for (int n = 36; n <= 84; n++)
            kb_travel[n] = std::max(0.f, std::min(1.f, kb_travel[n] + (kb_note == n || engine.note_held(n) ? step : -step)));
        // A key has three pictures: at rest, half way down, down. Between two of them it is the upper
        // one with the lower one faded over it; without the middle picture, between the outer two.
        // Neighbouring keys take different pictures where the skin has more than one of a key.
        auto variant = [](int w, int count) { return count > 1 ? (w * 3 + w / 7) % count : 0; };
        auto key_image = [&](int up, float travel, const D2D1_RECT_F& box, int v) {
            ID2D1Bitmap* from = v ? photo_kb_more[v - 1][up] : photo_kb[up];
            ID2D1Bitmap* to = v ? photo_kb_more[v - 1][up + 1] : photo_kb[up + 1];
            if (ID2D1Bitmap* mid = v ? photo_kb_more[v - 1][4 + up / 2] : photo_kb_mid[up / 2]) {
                if (travel < 0.5f) { to = mid; travel *= 2; } else { from = mid; travel = travel * 2 - 1; }
            }
            if (travel < 1) target->DrawBitmap(from, box, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            if (travel > 0) target->DrawBitmap(to, box, travel, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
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
            brush->SetColor(color(shade(0xfff3f1e9, 0xffcfccc2, travel)));
            target->FillRectangle(rect(x0, ky0, x1, ky1), brush);
            brush->SetColor(D2D1::ColorF(0, 0, 0, 0.05f));  // its right edge turns away from the light
            target->FillRectangle(rect(x1 - 3, ky0, x1, ky1), brush);
            for (int i = 0; i < 3 && travel > 0; i++) {  // going down, its neighbours shade both its edges
                brush->SetColor(D2D1::ColorF(0, 0, 0, 0.09f * travel));
                target->FillRectangle(rect(x0, ky0, x0 + 3 + i * 3, ky1), brush);
                target->FillRectangle(rect(x1 - 3 - i * 3, ky0, x1, ky1), brush);
            }
        }
        for (int w = 0; w < 28; w++) {
            if (!sharp_after(w)) continue;
            float cx = kx0 + (w + 1) * ww, y1 = ky0 + (ky1 - ky0) * 0.62f;
            float travel = kb_travel[white_note(w) + 1];
            if (photo_keys) {
                // Its shadow on the whites, to the right and below: long while it stands high, short when it is down.
                brush->SetColor(D2D1::ColorF(0, 0, 0, 0.42f - 0.30f * travel));
                target->FillRoundedRectangle(D2D1::RoundedRect(rect(cx - ww * 0.26f, ky0, cx + ww * (0.40f - 0.09f * travel), y1 + 9 - 8 * travel), 3 * s, 3 * s), brush);
                key_image(2, travel, rect(cx - ww * 0.3f, ky0, cx + ww * 0.3f, y1), variant(w, kb_blacks));
                continue;
            }
            // A drawn sharp from above: its shadow on the whites, its foot, and its top face, narrower
            // than the foot, with the sloped front below it. Going down, the shadow shortens and the
            // top darkens and reaches further over the front.
            brush->SetColor(D2D1::ColorF(0, 0, 0, 0.40f - 0.30f * travel));
            target->FillRectangle(rect(cx - ww * 0.26f, ky0, cx + ww * (0.40f - 0.09f * travel), y1 + 9 - 8 * travel), brush);
            brush->SetColor(color(shade(0xff4a4b53, 0xff1d1e21, travel)));  // the sides and the front catch the light
            target->FillRectangle(rect(cx - ww * 0.3f, ky0, cx + ww * 0.3f, y1), brush);
            brush->SetColor(color(shade(0xff1d1e22, 0xff0d0d0f, travel)));
            target->FillRectangle(rect(cx - ww * 0.3f + 3, ky0, cx + ww * 0.3f - 3, y1 - 18 + 12 * travel), brush);
        }
        // The bevel stands over the keys' far ends and shades them.
        for (int i = 0; i < 5; i++) {
            brush->SetColor(D2D1::ColorF(0, 0, 0, 0.10f));
            target->FillRectangle(rect(kx0 - 6, ky0 - 1, kx1 + 6, ky0 + 3 + i * 4.f), brush);
        }
    }

    // ---------------------------------------------------------------- the preferences page
    // The choices of the menu (panel, display and lamps, output gain, size) on a page of their own,
    // drawn in place of the panel. Opened from the menu or the gear in the top right corner; every
    // choice takes effect at once and is kept as the menu keeps it. The page is 1000 units wide.
    bool prefs_open = false;
    struct PrefsHit { D2D1_RECT_F box; int kind, value; };  // kind: 0 panel, 1 display, 2 gain, 3 size, 4 done
    std::vector<PrefsHit> prefs_hits;

    D2D1_RECT_F gear_box() const {
        float g = std::max(15.f, 24 * sx());
        return D2D1::RectF(width - g - 4, 4, width - 4.f, g + 4);
    }

    void draw_gear() {
        D2D1_RECT_F b = gear_box();
        D2D1_POINT_2F c = D2D1::Point2F((b.left + b.right) / 2, (b.top + b.bottom) / 2);
        float r = (b.right - b.left) / 2;
        brush->SetColor(D2D1::ColorF(0, 0, 0, 0.45f));
        target->FillEllipse(D2D1::Ellipse(c, r, r), brush);
        brush->SetColor(D2D1::ColorF(0.93f, 0.93f, 0.9f, 0.95f));
        for (int i = 0; i < 8; i++) {
            float a = i * 3.14159265f / 4;
            target->DrawLine(D2D1::Point2F(c.x + cosf(a) * r * 0.42f, c.y + sinf(a) * r * 0.42f), D2D1::Point2F(c.x + cosf(a) * r * 0.74f, c.y + sinf(a) * r * 0.74f), brush, r * 0.26f);
        }
        target->DrawEllipse(D2D1::Ellipse(c, r * 0.44f, r * 0.44f), brush, r * 0.24f);
    }

    // Who made what, under the preferences: each credit with a link that opens in the browser.
    void open_link(int index) {
        if (index < 0 || index >= (int)(sizeof panel_credits / sizeof panel_credits[0])) return;
        std::wstring url = L"https://";
        for (const char* p = panel_credits[index].link; *p; p++) url += (wchar_t)*p;
        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    void draw_credits(float top) {
        const float u = width / 1000.f;
        IDWriteFactory* dw = nullptr;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dw);
        IDWriteTextFormat* name = nullptr, *body = nullptr;
        if (dw) {
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 8.5f * u, L"", &name);
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 8.5f * u, L"", &body);
        }
        auto box = [&](float x, float y, float w, float h) { return D2D1::RectF(x * u, y * u, (x + w) * u, (y + h) * u); };
        auto text = [&](IDWriteTextFormat* f, const char* str, float x, float y, float w, float h, uint32_t argb) {
            if (!f) return;
            wchar_t wide[256];
            swprintf(wide, 256, L"%hs", str);
            brush->SetColor(color(argb));
            target->DrawText(wide, (UINT32)wcslen(wide), f, box(x, y, w, h), brush);
        };
        float y = top;
        int index = 0;
        for (const PanelCredit& c : panel_credits) {
            text(name, c.who, 22, y, 150, 12, 0xfff6c416);
            if (c.link[0]) {
                text(body, c.link, 172, y, 205, 12, 0xff7db4ff);
                prefs_hits.push_back({box(172, y - 2, 205, 15), 11, index});
            }
            text(body, c.what, 382, y, 600, 12, 0xffe6e7ea);
            y += 17;
            index++;
        }
        release(name); release(body); release(dw);
    }

    // The preferences page is drawn at the keyboard section's shape whether that is shown or not, so
    // its lower part always has room for the credits: opening or closing it asks the owner for the
    // same width again, which gives the height that goes with it.
    void set_prefs(bool open) {
        if (open == prefs_open) return;
        prefs_open = open;
        if (!bottom_on() && width_request) width_request(width);
        InvalidateRect(window, nullptr, FALSE);
    }

    void draw_prefs() {
        prefs_hits.clear();
        const float u = width / 1000.f;
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        target->Clear(D2D1::ColorF(0x141518));
        IDWriteFactory* dw = nullptr;
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&dw);
        IDWriteTextFormat* title = nullptr, *head = nullptr, *label = nullptr;
        if (dw) {
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 15 * u, L"", &title);
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 8.5f * u, L"", &head);
            dw->CreateTextFormat(L"Arial", nullptr, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_CONDENSED, 8 * u, L"", &label);
            if (label) { label->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER); label->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }
        }
        auto box = [&](float x, float y, float w, float h) { return D2D1::RectF(x * u, y * u, (x + w) * u, (y + h) * u); };
        auto text = [&](IDWriteTextFormat* f, const wchar_t* str, float x, float y, float w, float h, uint32_t argb) {
            if (!f) return;
            brush->SetColor(color(argb));
            target->DrawText(str, (UINT32)wcslen(str), f, box(x, y, w, h), brush);
        };
        auto name_of = [](const char* name, wchar_t* out) { swprintf(out, 40, L"%hs", name); };
        const uint32_t ink = 0xffe6e7ea, dim = 0xff8d9097, accent = 0xfff6c416;
        auto chosen = [&](float x, float y, float w, float h, bool on) {
            brush->SetColor(color(on ? accent : 0xff3a3c42));
            target->DrawRoundedRectangle(D2D1::RoundedRect(box(x - 2, y - 2, w + 4, h + 4), 5 * u, 5 * u), brush, (on ? 2.2f : 1.f) * u);
        };
        text(title, L"OB-12  Preferences", 22, 10, 400, 22, ink);
        wchar_t version[64];
        swprintf(version, 64, L"version %hs", panel_version);
        text(head, version, 190, 16, 300, 12, dim);

        // The panel: its colours, and the photo skin when its images are there.
        text(head, L"PANEL", 22, 38, 200, 12, dim);
        const float tw = 108, th = 62;
        int panels = panel_colour_count + (photo_available ? 1 : 0);
        for (int i = 0; i < panels; i++) {
            const float tw = std::min(108.f, 606.f / panels - 12);  // the row keeps clear of the right-hand column
            float x = 22 + i * (tw + 12), y = 54;
            bool photo = i == panel_colour_count;
            const PanelColours& c = panel_colour_sets[photo ? 0 : i];
            D2D1_ROUNDED_RECT tile = D2D1::RoundedRect(box(x, y, tw, th), 4 * u, 4 * u);
            brush->SetColor(color(c.panel));
            target->FillRoundedRectangle(tile, brush);
            if (photo && photo_ready()) { aim_surface(sx(), 0); target->FillRoundedRectangle(tile, photo_brush); }
            brush->SetColor(color(c.print));
            target->DrawRoundedRectangle(D2D1::RoundedRect(box(x + 6, y + 6, tw - 12, th - 26), 3 * u, 3 * u), brush, 0.9f * u);
            int g = 0x14 + c.lift;
            for (int k = 0; k < 3; k++) {  // three knobs, as the panel wears them
                D2D1_POINT_2F at = D2D1::Point2F((x + tw * (0.24f + 0.26f * k)) * u, (y + 24) * u);
                if (photo && photo_knob) target->DrawBitmap(photo_knob, D2D1::RectF(at.x - 9 * u, at.y - 9 * u, at.x + 9 * u, at.y + 9 * u), 1.f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                else {
                    brush->SetColor(D2D1::ColorF(g / 255.f, g / 255.f, (g + 2) / 255.f));
                    target->FillEllipse(D2D1::Ellipse(at, 8 * u, 8 * u), brush);
                    brush->SetColor(color(0xffd6d6d4));
                    target->DrawLine(at, D2D1::Point2F(at.x, at.y - 7 * u), brush, 1.2f * u);
                }
            }
            wchar_t name[40];
            if (photo) wcscpy(name, L"Photo"); else name_of(c.name, name);
            text(label, name, x, y + th - 19, tw, 16, c.print);
            chosen(x, y, tw, th, current_colours() == i);
            prefs_hits.push_back({box(x, y, tw, th), 0, i});
        }

        // The display and the lamps.
        text(head, L"DISPLAY AND LAMPS", 22, 128, 300, 12, dim);
        for (int i = 0; i < panel_skin_count; i++) {
            const float tw = std::min(108.f, 606.f / panel_skin_count - 12);  // the row keeps clear of the right-hand column
            const int place = i == panel_skin_count - 1 ? 0 : i + 1;  // the last, LCD green, stands first; the stored numbers stay
            float x = 22 + place * (tw + 12), y = 144;
            const PanelSkin& k = panel_skins[i];
            brush->SetColor(color(0xff222327));
            target->FillRoundedRectangle(D2D1::RoundedRect(box(x, y, tw, th), 4 * u, 4 * u), brush);
            brush->SetColor(D2D1::ColorF(k.off[0] / 255, k.off[1] / 255, k.off[2] / 255));
            target->FillRectangle(box(x + 8, y + 8, tw - 38, th - 30), brush);
            if (label) {
                brush->SetColor(D2D1::ColorF(k.on[0] / 255, k.on[1] / 255, k.on[2] / 255));
                target->DrawText(L"OB-12", 5, label, box(x + 8, y + 8, tw - 38, th - 30), brush);
            }
            D2D1_POINT_2F lamp = D2D1::Point2F((x + tw - 15) * u, (y + 24) * u);
            brush->SetColor(D2D1::ColorF(k.glow[0], k.glow[1], k.glow[2], 0.28f));
            target->FillEllipse(D2D1::Ellipse(lamp, 9 * u, 9 * u), brush);
            brush->SetColor(D2D1::ColorF(k.lamp[0], k.lamp[1], k.lamp[2]));
            target->FillEllipse(D2D1::Ellipse(lamp, 5.5f * u, 5.5f * u), brush);
            wchar_t name[40];
            name_of(k.name, name);
            text(label, name, x, y + th - 19, tw, 16, ink);
            chosen(x, y, tw, th, current_skin() == i);
            prefs_hits.push_back({box(x, y, tw, th), 1, i});
        }

        // Output gain, 0 to +24 dB.
        const float rx = 640, rw = 338;
        wchar_t gain_text[48];
        int now_db = PanelView::output_gain_db();
        swprintf(gain_text, 48, L"OUTPUT GAIN   %ls%d dB", now_db ? L"+" : L"", now_db);
        text(head, gain_text, rx, 38, rw, 12, dim);
        for (int db = 0; db <= 24; db++) {
            float x = rx + db * (rw / 25), w = rw / 25 - 1.6f;
            brush->SetColor(color(db <= now_db ? accent : 0xff2f3136));
            target->FillRectangle(box(x, 56, w, 20), brush);
            prefs_hits.push_back({box(x, 52, rw / 25, 28), 2, db});
        }
        text(label, L"0", rx - 4, 78, 16, 12, dim);
        text(label, L"+12", rx + 12 * (rw / 25) - 4, 78, 22, 12, dim);
        text(label, L"+24", rx + 24 * (rw / 25) - 6, 78, 22, 12, dim);

        // Size, where the host lets the editor ask for one.
        if (width_request) {
            text(head, L"SIZE", rx, 104, rw, 12, dim);
            int n = sizeof scale_percents / sizeof scale_percents[0];
            for (int i = 0; i < n; i++) {
                float x = rx + i * (rw / n), w = rw / n - 5;
                bool on = std::abs(width - PanelView::base_width * scale_percents[i] / 100) < 4;
                brush->SetColor(color(on ? accent : 0xff2f3136));
                target->FillRoundedRectangle(D2D1::RoundedRect(box(x, 120, w, 22), 3 * u, 3 * u), brush);
                wchar_t t[16];
                swprintf(t, 16, L"%d%%", scale_percents[i]);
                text(label, t, x, 120, w, 22, on ? 0xff141518 : ink);
                prefs_hits.push_back({box(x, 120, w, 22), 3, scale_percents[i]});
            }
        }

        // The keyboard section under the panel.
        // A checkbox, a row below the sizes; its name is part of it.
        {
            const float cy = 172;
            bool on = bottom_on();
            D2D1_ROUNDED_RECT tick = D2D1::RoundedRect(box(rx, cy, 14, 14), 2.5f * u, 2.5f * u);
            brush->SetColor(color(on ? accent : 0xff2f3136));
            target->FillRoundedRectangle(tick, brush);
            if (on) {
                brush->SetColor(color(0xff141518));
                target->DrawLine(D2D1::Point2F((rx + 3.2f) * u, (cy + 7.4f) * u), D2D1::Point2F((rx + 6) * u, (cy + 10.2f) * u), brush, 1.8f * u);
                target->DrawLine(D2D1::Point2F((rx + 6) * u, (cy + 10.2f) * u), D2D1::Point2F((rx + 11) * u, (cy + 3.8f) * u), brush, 1.8f * u);
            } else {
                brush->SetColor(color(0xff5a5d65));
                target->DrawRoundedRectangle(tick, brush, 1.f * u);
            }
            text(head, L"KEYBOARD SECTION", rx + 22, cy + 2, 150, 12, on ? ink : dim);
            prefs_hits.push_back({box(rx - 4, cy - 4, 150, 22), 5, on ? 0 : 1});
        }
        // Follow the host's tempo, beside it: the clock to the unit, and the unit set to follow.
        {
            const float cy = 172, cx = rx + 170;
            bool on = current_host_clock();
            D2D1_ROUNDED_RECT tick = D2D1::RoundedRect(box(cx, cy, 14, 14), 2.5f * u, 2.5f * u);
            brush->SetColor(color(on ? accent : 0xff2f3136));
            target->FillRoundedRectangle(tick, brush);
            if (on) {
                brush->SetColor(color(0xff141518));
                target->DrawLine(D2D1::Point2F((cx + 3.2f) * u, (cy + 7.4f) * u), D2D1::Point2F((cx + 6) * u, (cy + 10.2f) * u), brush, 1.8f * u);
                target->DrawLine(D2D1::Point2F((cx + 6) * u, (cy + 10.2f) * u), D2D1::Point2F((cx + 11) * u, (cy + 3.8f) * u), brush, 1.8f * u);
            } else {
                brush->SetColor(color(0xff5a5d65));
                target->DrawRoundedRectangle(tick, brush, 1.f * u);
            }
            text(head, L"FOLLOW HOST TEMPO", cx + 22, cy + 2, 160, 12, on ? ink : dim);
            prefs_hits.push_back({box(cx - 4, cy - 4, 180, 22), 12, on ? 0 : 1});
        }
        // Every MIDI channel plays the unit, a row below: off, only channel 1 does.
        {
            const float cy = 193;
            bool on = current_all_channels();
            D2D1_ROUNDED_RECT tick = D2D1::RoundedRect(box(rx, cy, 14, 14), 2.5f * u, 2.5f * u);
            brush->SetColor(color(on ? accent : 0xff2f3136));
            target->FillRoundedRectangle(tick, brush);
            if (on) {
                brush->SetColor(color(0xff141518));
                target->DrawLine(D2D1::Point2F((rx + 3.2f) * u, (cy + 7.4f) * u), D2D1::Point2F((rx + 6) * u, (cy + 10.2f) * u), brush, 1.8f * u);
                target->DrawLine(D2D1::Point2F((rx + 6) * u, (cy + 10.2f) * u), D2D1::Point2F((rx + 11) * u, (cy + 3.8f) * u), brush, 1.8f * u);
            } else {
                brush->SetColor(color(0xff5a5d65));
                target->DrawRoundedRectangle(tick, brush, 1.f * u);
            }
            text(head, L"ALL MIDI CHANNELS", rx + 22, cy + 2, 150, 12, on ? ink : dim);
            prefs_hits.push_back({box(rx - 4, cy - 4, 180, 20), 13, on ? 0 : 1});
        }

        // The rest of the menu: files into and out of the unit's MIDI, its memory, and the about page.
        {
            size_t sent = engine.sysex_sent();
            wchar_t dump[64];
            swprintf(dump, 64, L"SAVE MIDI OUT SYSEX (%zu BYTES)...", sent);
            struct Act { const wchar_t* text; int kind; float x, w; };
            const Act acts[] = {{L"LOAD .SYX / .MID INTO MIDI IN...", 6, 22, 190}, {dump, 7, 220, 200}, {L"RESET MEMORY TO FACTORY...", 8, 428, 180}};
            for (const Act& a : acts) {
                bool off = a.kind == 7 && !sent;
                brush->SetColor(color(0xff2f3136));
                target->FillRoundedRectangle(D2D1::RoundedRect(box(a.x, 214, a.w, 22), 3 * u, 3 * u), brush);
                text(label, a.text, a.x, 214, a.w, 22, off ? dim : ink);
                if (!off) prefs_hits.push_back({box(a.x, 214, a.w, 22), a.kind, 0});
            }
        }

        // Back to the panel: at the bottom right of the upper part, as high as every other button.
        brush->SetColor(color(accent));
        target->FillRoundedRectangle(D2D1::RoundedRect(box(rx + rw - 110, 214, 110, 22), 3 * u, 3 * u), brush);
        text(label, L"DONE", rx + rw - 110, 214, 110, 22, 0xff141518);
        prefs_hits.push_back({box(rx + rw - 110, 214, 110, 22), 4, 0});

        // Under a rule, who made what.
        brush->SetColor(color(0xff2f3136));
        target->FillRectangle(box(22, 248, 956, 0.8f), brush);
        text(head, L"ABOUT", 22, 258, 200, 12, dim);
        release(title); release(head); release(label); release(dw);
        draw_credits(276);
    }

    // The view grows or shrinks by the keyboard section: the owner is asked for the same width again,
    // and gives the height that goes with it.
    void set_bottom(bool on) {
        if (on == bottom_on()) return;
        if (kb_note >= 0 || wheel_drag) bottom_up();
        write_bottom(on);
        if (width_request) width_request(width);
        InvalidateRect(window, nullptr, FALSE);
    }

    void prefs_click(float x, float y) {
        int kind = -1, value = 0;  // taken out first: a dialog below lets the page be drawn again
        for (const PrefsHit& h : prefs_hits) {
            if (x < h.box.left || x > h.box.right || y < h.box.top || y > h.box.bottom) continue;
            kind = h.kind;
            value = h.value;
            break;
        }
        if (kind == 0) write_colours(value);
        else if (kind == 1) write_skin(value);
        else if (kind == 2) write_gain(value);
        else if (kind == 3) { if (width_request) width_request(PanelView::base_width * value / 100); }
        else if (kind == 4) set_prefs(false);
        else if (kind == 5) set_bottom(value != 0);
        else if (kind == 6) load_sysex();
        else if (kind == 7) save_dump();
        else if (kind == 8) reset_memory();
        else if (kind == 11) open_link(value);
        else if (kind == 12) { write_host_clock(value != 0); engine.follow_clock(value != 0); }
        else if (kind == 13) { write_all_channels(value != 0); engine.all_channels(value != 0); }
        InvalidateRect(window, nullptr, FALSE);
    }

    void paint() {
        make_target();
        if (!target) return;
        if (colours_shown != current_colours() || photo_shown != photo_on() || bottom_shown != bottom_on()) { bottom_shown = bottom_on(); recolour(); render_art(); }  // chosen in any open panel
        target->BeginDraw();
        target->Clear(color(panel_now().panel));
        if (prefs_open) {
            draw_prefs();
            if (target->EndDraw() == D2DERR_RECREATE_TARGET) drop_target();
            return;
        }
        if (art) target->DrawBitmap(art);
        float s = sx();
        target->SetTransform(shift());  // all below in frame units from the art's origin; Panel C at x < 0

        draw_lcd(s);

        if (getenv("OB12_PANEL_BARE")) { target->EndDraw(); return; }  // study: the art alone, for finding controls
        // Caps and knob faces move with their values; a red mark only where the art had none found.
        if (photo_shown) draw_photo(s);
        else draw_moving(art_scale());
        // Lamps: lit from the Master's LED latches. A soft glow, then the lamp, then a highlight.
        uint8_t latches[16];
        engine.leds(latches);
        const PanelSkin& skin = panel_skins[current_skin()];
        for (const PanelLed& led : panel_leds) {
            if (!(latches[led.latch] >> led.bit & 1)) continue;
            float lx = led.x, ly = led.y;
            spot(lx, ly);
            D2D1_POINT_2F c = D2D1::Point2F(lx * s, ly * s);
            float r = led.lamp ? 5.6f : 3.1f;  // a key's lamp, or a small indicator beside a label
            brush->SetColor(D2D1::ColorF(skin.glow[0], skin.glow[1], skin.glow[2], 0.28f));
            target->FillEllipse(D2D1::Ellipse(c, r * 1.6f * s, r * 1.6f * s), brush);
            brush->SetColor(D2D1::ColorF(skin.lamp[0], skin.lamp[1], skin.lamp[2]));
            target->FillEllipse(D2D1::Ellipse(c, r * s, r * s), brush);
            brush->SetColor(D2D1::ColorF(skin.shine[0], skin.shine[1], skin.shine[2], 0.85f));
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x - r * 0.29f * s, c.y - r * 0.32f * s), r * 0.32f * s, r * 0.25f * s), brush);
        }
        brush->SetColor(D2D1::ColorF(0.85f, 0.1f, 0.1f));
        int count = sizeof panel_pots / sizeof panel_pots[0];
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            if (moving[i].found || photo_shown) continue;
            float value = pot_value[i] / 255.f;
            if (p.slider) {
                float y = (p.y + 44 - value * 88) * s;  // the art's track is 88 units long
                target->DrawLine(D2D1::Point2F((p.x - 12) * s, y), D2D1::Point2F((p.x + 12) * s, y), brush, std::max(1.5f, 4 * s));
            } else {
                float angle = (-135 + value * 270) * 3.14159265f / 180;
                float r = 22 * s;
                target->DrawLine(D2D1::Point2F(p.x * s, p.y * s), D2D1::Point2F(p.x * s + r * sinf(angle), p.y * s - r * cosf(angle)), brush, std::max(1.5f, 3.5f * s));
            }
        }
        if (down_key >= 0) {
            const PanelKey& k = panel_keys[down_key];
            brush->SetColor(D2D1::ColorF(skin.lamp[0], skin.lamp[1], skin.lamp[2], 0.45f));  // in the lamps' colour
            float kx = k.x, ky = k.y;
            spot(kx, ky);
            target->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx * s, ky * s), 21 * s, 12 * s), brush);
        }
        target->SetTransform(D2D1::Matrix3x2F::Identity());
        if (bottom_shown) draw_bottom(sx());
        draw_gear();
        if (target->EndDraw() == D2DERR_RECREATE_TARGET) drop_target();
    }

    void set_pot(int i, int value) {
        value = std::max(0, std::min(255, value));
        pot_value[i] = value;
        engine.set_pot(panel_pots[i].channel, panel_pots[i].mux, value);
    }

    void mouse_down(int x, int y) {
        if (prefs_open) { prefs_click((float)x, (float)y); return; }
        D2D1_RECT_F gear = gear_box();
        if (x >= gear.left && x <= gear.right && y >= gear.top && y <= gear.bottom) {
            set_prefs(true);
            return;
        }
        if (bottom_down(x / sx(), y / sx())) { InvalidateRect(window, nullptr, FALSE); return; }
        float s = sx();
        float fx = (x - left()) / s, fy = y / s;
        SetCapture(window);
        int count = sizeof panel_pots / sizeof panel_pots[0];
        for (int i = 0; i < count; i++) {
            const PanelPot& p = panel_pots[i];
            bool hit = p.slider ? fabsf(fx - p.x) < 20 && fabsf(fy - p.y) < 62 : hypotf(fx - p.x, fy - p.y) < 30;
            if (hit) { drag_pot = i; drag_start_y = y; drag_start_value = pot_value[i]; return; }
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
            dial_grab = fy;
            dial_rest = 0;
        }
    }

    // The dial is dragged up and down, as the knobs are: up turns it clockwise, value up. Every 15
    // degrees is one encoder detent, and 10 frame units of travel are one detent at any size.
    void mouse_move(int x, int y) {
        if (kb_note >= 0 || wheel_drag) { bottom_move(x / sx(), y / sx()); InvalidateRect(window, nullptr, FALSE); return; }
        if (drag_pot >= 0) set_pot(drag_pot, drag_start_value + (drag_start_y - y) * 256 / std::max(60, height / 3));
        if (drag_dial) {
            float s = sx();
            float a = y / s;
            float d = (dial_grab - a) * 1.5f;
            dial_grab = a;
            dial_angle += d;
            dial_rest += d;
            int detents = (int)(dial_rest / 15);
            if (detents) { engine.turn(detents); dial_rest -= detents * 15.f; }
            InvalidateRect(window, nullptr, FALSE);
        }
    }

    void mouse_up() {
        if (kb_note >= 0 || wheel_drag) { bottom_up(); InvalidateRect(window, nullptr, FALSE); return; }
        if (down_key >= 0) engine.key(panel_keys[down_key].bar, panel_keys[down_key].bit, false);
        down_key = drag_pot = -1;
        drag_dial = false;
        ReleaseCapture();
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = (Impl*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (self) switch (message) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            BeginPaint(hwnd, &ps);
            self->paint();
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_TIMER:
            InvalidateRect(hwnd, nullptr, FALSE);
            if (self->clock_tick) self->clock_tick();
            return 0;
        case WM_LBUTTONDOWN: self->mouse_down(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)); return 0;
        case WM_MOUSEMOVE: self->mouse_move(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)); return 0;
        case WM_LBUTTONUP: self->mouse_up(); return 0;
        case WM_RBUTTONUP: self->scale_menu(lparam); return 0;
        case WM_COMMAND: {
            // Only our own menu's commands (lParam 0, not a control's notification): a host's command
            // reaching this window must not be taken for a size or a gain.
            if (lparam != 0 || HIWORD(wparam) != 0) break;
            int percent = (int)LOWORD(wparam) - scale_command;
            if (LOWORD(wparam) == bottom_command) { self->set_bottom(!bottom_on()); return 0; }
            if (LOWORD(wparam) == prefs_command) { self->set_prefs(!self->prefs_open); return 0; }
            if (LOWORD(wparam) == syx_command) { self->load_sysex(); return 0; }
            if (LOWORD(wparam) == factory_command) { self->reset_memory(); return 0; }
            if (LOWORD(wparam) == dump_command) { self->save_dump(); return 0; }
            if (LOWORD(wparam) >= gain_command && LOWORD(wparam) <= gain_command + 24) { write_gain(LOWORD(wparam) - gain_command); return 0; }
            if (LOWORD(wparam) >= skin_command && LOWORD(wparam) < skin_command + panel_skin_count) { write_skin(LOWORD(wparam) - skin_command); return 0; }
            if (LOWORD(wparam) >= colours_command && LOWORD(wparam) <= colours_command + panel_colour_count) { write_colours(LOWORD(wparam) - colours_command); return 0; }
            if (LOWORD(wparam) == shot_command) { if (const char* path = getenv("OB12_PANEL_SHOT")) self->save_image(path); return 0; }
            bool listed = false;
            for (int p : scale_percents) listed |= p == percent;
            if (listed && self->width_request) self->width_request(PanelView::base_width * percent / 100);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            int detents = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
            self->engine.turn(detents);
            self->dial_angle += 15.f * detents;  // the dial turns with the encoder
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        }
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
};

PanelView::PanelView(Engine& engine, const std::string& art_file) : impl(new Impl(engine)) {
    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &impl->factory);
    impl->load(art_file);
    if (const char* page = getenv("OB12_PANEL_PREFS")) impl->prefs_open = true;  // study: a shot of the preferences page
    {  // the photo skin's folder: beside the rom folder the art file is in
        std::string folder = art_file.substr(0, art_file.find_last_of("\\/"));
        folder = folder.substr(0, folder.find_last_of("\\/")) + "\\skin";
        impl->skin_folder.assign(folder.begin(), folder.end());
        bool all = true;
        for (const char* name : {"surface.png", "knob.png", "slider_cap.png", "key.png", "data_wheel.png"})
            all = all && GetFileAttributesA((folder + "\\" + name).c_str()) != INVALID_FILE_ATTRIBUTES;
        if (all) photo_available = true;
    }
    impl->find_moving();
    impl->find_dial();
    impl->recolour();  // after the finders: they know the parts by the art's own colours
    impl->build_geometry();
}

PanelView::~PanelView() {
    detach();
    for (auto& r : impl->runs) release(r.geometry);
    release(impl->factory);
    delete impl;
}

bool PanelView::attach(void* parent) {
    static bool registered = false;
    HMODULE module = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&Impl::proc, &module);
    if (!registered) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = Impl::proc;
        wc.hInstance = module;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = class_name;
        RegisterClassW(&wc);
        registered = true;
    }
    RECT rc;
    GetClientRect((HWND)parent, &rc);
    impl->window = CreateWindowExW(0, class_name, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, rc.right, rc.bottom, (HWND)parent, nullptr, module, nullptr);
    if (!impl->window) return false;
    SetWindowLongPtrW(impl->window, GWLP_USERDATA, (LONG_PTR)impl);
    impl->width = rc.right;
    impl->height = rc.bottom;
    SetTimer(impl->window, frame_timer, 33, nullptr);
    return true;
}

void PanelView::detach() {
    if (!impl->window) return;
    KillTimer(impl->window, frame_timer);
    impl->drop_target();
    DestroyWindow(impl->window);
    impl->window = nullptr;
}

void PanelView::resize(int width, int height) {
    impl->width = width;
    impl->height = height;
    if (!impl->window) return;
    SetWindowPos(impl->window, nullptr, 0, 0, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
    if (impl->hwnd_target) {
        impl->hwnd_target->Resize(D2D1::SizeU(width, height));
        impl->render_art();
    }
    InvalidateRect(impl->window, nullptr, FALSE);
}

int PanelView::output_gain_db() {
    int db = gain_db.load();
    if (db < 0) { db = read_gain(); gain_db = db; }
    return db;
}
float PanelView::output_gain() { return powf(10.f, output_gain_db() / 20.f); }
bool PanelView::host_clock() { return current_host_clock(); }
bool PanelView::all_channels() { return current_all_channels(); }

float PanelView::aspect() const {
    if (impl->prefs_open) return impl->art_w / (impl->art_h * (1 + bottom_h / panel_frame_h));  // the preferences page: the shape with the keyboard section
    return impl->art_w * (1 + impl->col_w() / panel_frame_w) / (impl->art_h * tall());
}
int PanelView::extra_height() const { return 0; }

void PanelView::on_clock(std::function<void()> tick) { impl->clock_tick = std::move(tick); }
void PanelView::on_width_request(std::function<void(int)> request) { impl->width_request = std::move(request); }
