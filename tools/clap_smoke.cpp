// Loads the CLAP as a host would, plays one note through process() and opens the editor.
// usage: clap_smoke <path to OB12.clap>
#define NOMINMAX
#include <windows.h>
#include "clap/clap.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// A host's side of the editor; calls back set_size when it is that kind of host.
static const clap_plugin_t* plugin = nullptr;
static const clap_plugin_gui_t* gui = nullptr;
static bool calls_back = true;
static int requests = 0, hint_changes = 0;
static HWND parent = nullptr;
static double host_units = 1;  // above 1: this host counts in logical units, as some do on a scaled display

static void gui_hints_changed(const clap_host_t*) { hint_changes++; }
static bool gui_request_resize(const clap_host_t*, uint32_t width, uint32_t height) {
    requests++;
    if (parent) SetWindowPos(parent, nullptr, 0, 0, (int)std::lround(width * host_units), (int)std::lround(height * host_units), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (calls_back) gui->set_size(plugin, width, height);
    return true;
}
static bool gui_request_show(const clap_host_t*) { return false; }
static bool gui_request_hide(const clap_host_t*) { return false; }
static void gui_closed(const clap_host_t*, bool) {}
static const clap_host_gui_t host_gui = {gui_hints_changed, gui_request_resize, gui_request_show, gui_request_hide, gui_closed};

static const void* host_get_extension(const clap_host_t*, const char* id) { return !strcmp(id, CLAP_EXT_GUI) ? &host_gui : nullptr; }
static void host_request(const clap_host_t*) {}
static const clap_host_t host = {CLAP_VERSION_INIT, nullptr, "clap_smoke", "", "", "1", host_get_extension, host_request, host_request, host_request};

// One block's events, as a host hands them over.
static std::vector<clap_event_midi_t> midi;
static uint32_t events_size(const clap_input_events_t*) { return (uint32_t)midi.size(); }
static const clap_event_header_t* events_get(const clap_input_events_t*, uint32_t i) { return &midi[i].header; }
static bool events_push(const clap_output_events_t*, const clap_event_header_t*) { return true; }
static const clap_input_events_t in_events = {nullptr, events_size, events_get};
static const clap_output_events_t out_events = {nullptr, events_push};

static void send(uint8_t a, uint8_t b, uint8_t c) {
    clap_event_midi_t e{};
    e.header = {sizeof e, 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
    e.data[0] = a; e.data[1] = b; e.data[2] = c;
    midi.push_back(e);
}

static void test_editor() {
    gui = (const clap_plugin_gui_t*)plugin->get_extension(plugin, CLAP_EXT_GUI);
    if (!gui || !gui->is_api_supported(plugin, CLAP_WINDOW_API_WIN32, false) || !gui->create(plugin, CLAP_WINDOW_API_WIN32, false)) { puts("no editor"); return; }
    uint32_t w = 0, h = 0;
    gui->get_size(plugin, &w, &h);
    clap_gui_resize_hints_t hints{};
    gui->get_resize_hints(plugin, &hints);
    printf("editor opens at %u x %u, resizable %d, aspect %u : %u\n", w, h, (int)gui->can_resize(plugin), hints.aspect_ratio_width, hints.aspect_ratio_height);
    parent = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, (int)w, (int)h, nullptr, nullptr, nullptr, nullptr);
    clap_window_t window{};
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = parent;
    gui->set_parent(plugin, &window);
    gui->show(plugin);
    HWND child = FindWindowExW(parent, nullptr, nullptr, nullptr);
    for (int percent : {50, 67, 200, 100}) {
        calls_back = percent != 67;
        SendMessageW(child, WM_COMMAND, 1000 + percent, 0);
        RECT rc;
        GetClientRect(child, &rc);
        gui->get_size(plugin, &w, &h);
        printf("%d%%%s: view %u x %u, window %ld x %ld\n", percent, calls_back ? "" : " (host silent)", w, h, rc.right, rc.bottom);
    }
    uint32_t aw = 1000, ah = 1000;
    gui->adjust_size(plugin, &aw, &ah);
    printf("a 1000 x 1000 drag is adjusted to %u x %u\n", aw, ah);
    // A host that never asks adjust_size and sets what the drag gave: wider only, then taller only.
    for (int pass = 0; pass < 2; pass++) {
        gui->get_size(plugin, &w, &h);
        uint32_t sw = pass ? w : w + 300, sh = pass ? h + 200 : h;
        int before = requests;
        calls_back = false;
        gui->set_size(plugin, sw, sh);
        RECT rc;
        GetClientRect(child, &rc);
        uint32_t nw = 0, nh = 0;
        gui->get_size(plugin, &nw, &nh);
        printf("host sets %u x %u from %u x %u: view %u x %u, window %ld x %ld, %d request\n", sw, sh, w, h, nw, nh, rc.right, rc.bottom, requests - before);
    }
    calls_back = true;
    if (const char* p = getenv("OB12_PANEL_SHOT_PERCENT")) SendMessageW(child, WM_COMMAND, 1000 + atoi(p), 0);
    if (getenv("OB12_PANEL_SHOT")) SendMessageW(child, WM_COMMAND, 1999, 0);  // the panel saves itself, off screen
    SendMessageW(child, WM_COMMAND, 1000 + 75, 0);
    gui->destroy(plugin);
    gui->create(plugin, CLAP_WINDOW_API_WIN32, false);
    gui->get_size(plugin, &w, &h);
    printf("reopens at %u x %u, %d requests, %d hint changes\n", w, h, requests, hint_changes);
    gui->destroy(plugin);
    DestroyWindow(parent);
    parent = nullptr;
}

static void pump(int ms) {
    DWORD until = GetTickCount() + ms;
    MSG m;
    while (GetTickCount() < until) {
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(10);
    }
}

// A host that takes the editor's size for logical units on a scaled display, and sizes its window
// after its calls (a JUCE host with its own CLAP hosting does both): the window comes out that many
// times too large. The plug-in has to see it and make panel and window agree. Run in a process of
// its own (clap_smoke <file> logical): the plug-in remembers what kind of host a process is.
static void test_logical_host() {
    gui = (const clap_plugin_gui_t*)plugin->get_extension(plugin, CLAP_EXT_GUI);
    parent = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, nullptr, nullptr);
    host_units = GetDpiForWindow(parent) / 96.0;
    if (host_units <= 1) { puts("logical host: the display is at 100%, not tested"); return; }
    clap_window_t window{};
    window.api = CLAP_WINDOW_API_WIN32;
    window.win32 = parent;
    auto report = [&](const char* what) {
        RECT rc, prc;
        GetClientRect(FindWindowExW(parent, nullptr, nullptr, nullptr), &rc);
        GetClientRect(parent, &prc);
        uint32_t lw = 0, lh = 0;
        gui->get_size(plugin, &lw, &lh);
        printf("logical host at %.2f, %s: panel %ld x %ld in a window of %ld x %ld, size reported %u x %u, %d requests\n", host_units, what, rc.right, rc.bottom, prc.right, prc.bottom, lw, lh, requests);
    };
    auto size_window = [&](uint32_t w, uint32_t h) { SetWindowPos(parent, nullptr, 0, 0, (int)std::lround(w * host_units), (int)std::lround(h * host_units), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE); };
    uint32_t w = 0, h = 0;
    // The host limits its window to half the width asked for, says so, and only then sizes the window.
    gui->create(plugin, CLAP_WINDOW_API_WIN32, false);
    gui->get_size(plugin, &w, &h);
    printf("opened at %u x %u\n", w, h);
    gui->set_parent(plugin, &window);
    gui->show(plugin);
    gui->set_size(plugin, w / 2, h / 2);
    size_window(w / 2, h / 2);
    pump(700);
    report("window limited to half");
    // A size from the panel's menu, then the editor closed and opened again.
    SendMessageW(FindWindowExW(parent, nullptr, nullptr, nullptr), WM_COMMAND, 1000 + 50, 0);
    pump(300);
    report("50% from the menu");
    gui->destroy(plugin);
    gui->create(plugin, CLAP_WINDOW_API_WIN32, false);
    gui->get_size(plugin, &w, &h);
    size_window(w, h);
    gui->set_parent(plugin, &window);
    gui->show(plugin);
    pump(300);
    report("opened again");
    gui->destroy(plugin);
    DestroyWindow(parent);
    parent = nullptr;
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    char temp[MAX_PATH];
    GetTempPathA(MAX_PATH, temp);
    SetEnvironmentVariableA("LOCALAPPDATA", temp);  // keep the user's saved size out of this
    HMODULE dll = LoadLibraryA(argv[1]);
    if (!dll) { puts("load failed"); return 1; }
    auto* entry = (const clap_plugin_entry_t*)GetProcAddress(dll, "clap_entry");
    if (!entry || !entry->init(argv[1])) { puts("no entry"); return 1; }
    auto* factory = (const clap_plugin_factory_t*)entry->get_factory(CLAP_PLUGIN_FACTORY_ID);
    const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, 0);
    printf("plugin %s, id %s, version %s, clap %u.%u.%u\n", desc->name, desc->id, desc->version, desc->clap_version.major, desc->clap_version.minor, desc->clap_version.revision);
    plugin = factory->create_plugin(factory, &host, desc->id);
    if (!plugin || !plugin->init(plugin)) { puts("create failed"); return 1; }
    auto* audio_ports = (const clap_plugin_audio_ports_t*)plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS);
    auto* note_ports = (const clap_plugin_note_ports_t*)plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS);
    clap_audio_port_info_t out_port{};
    clap_note_port_info_t note_port{};
    audio_ports->get(plugin, 0, false, &out_port);
    note_ports->get(plugin, 0, true, &note_port);
    printf("audio: %u in, %u out (%s, %u channels); notes: %u in (dialects %u, prefers %u), %u out\n", audio_ports->count(plugin, true), audio_ports->count(plugin, false),
           out_port.port_type, out_port.channel_count, note_ports->count(plugin, true), note_port.supported_dialects, note_port.preferred_dialect, note_ports->count(plugin, false));
    plugin->activate(plugin, 44100, 1, 512);  // not the machine's rate, on purpose
    plugin->start_processing(plugin);

    std::vector<float> l(512), r(512);
    float* channels[2] = {l.data(), r.data()};
    clap_audio_buffer_t bus{};
    bus.data32 = channels;
    bus.channel_count = 2;
    clap_process_t data{};
    data.frames_count = 512;
    data.audio_outputs = &bus;
    data.audio_outputs_count = 1;
    data.in_events = &in_events;
    data.out_events = &out_events;

    // Blocks are paced by the wall clock, as a sound card would.
    LARGE_INTEGER freq, start, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    auto seconds = [&]() { QueryPerformanceCounter(&now); return (double)(now.QuadPart - start.QuadPart) / freq.QuadPart; };
    double block = 512 / 44100.0, next = 0, sum = 0, first_sound = -1;
    long frames = 0, zero_blocks = 0, blocks = 0;
    bool sent = false, bent = false;
    while (next < 17) {
        while (seconds() < next) Sleep(1);
        next += block;
        midi.clear();
        if (!bent && next >= 14.5) { send(0xE0, 0x7f, 0x7f); bent = true; }
        if (!sent && next >= 11) { send(0x90, 72, 102); sent = true; }
        if (plugin->process(plugin, &data) == CLAP_PROCESS_ERROR) { puts("process failed"); return 1; }
        data.steady_time += 512;
        double s = 0;
        for (float v : l) s += v * v;
        if (s > 0 && first_sound < 0) first_sound = next;
        if (next > 13) {
            sum += s;
            frames += 512;
            blocks++;
            if (s == 0) zero_blocks++;
        }
    }
    printf("first sound at %.2f s; rms %.4f over %ld frames, %ld of %ld blocks empty\n", first_sound, sqrt(sum / frames), frames, zero_blocks, blocks);
    if (argc > 2 && !strcmp(argv[2], "logical")) test_logical_host();
    else test_editor();
    plugin->stop_processing(plugin);
    plugin->deactivate(plugin);
    plugin->destroy(plugin);
    entry->deinit();
    return 0;
}
