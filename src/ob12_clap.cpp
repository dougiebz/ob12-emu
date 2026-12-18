// OB-12 CLAP instrument: stereo out, MIDI in, the panel as editor. Written against the CLAP headers
// alone. The machine, its feeding thread and the ring are the VST3's (ob12_machine.h); process()
// only reads from the ring.
// Windows and macOS: the editor's window type differs, and Windows has a check of its own for hosts
// that count an editor's size in logical units.
#include "ob12_machine.h"
#include "panel_about.h"
#include "clap/clap.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

const char* const features[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, CLAP_PLUGIN_FEATURE_STEREO, nullptr};

const clap_plugin_descriptor_t descriptor = {
    CLAP_VERSION_INIT,
    "com.github.tuth.ob12",
    "OB-12",
    "Tamas (private)",
    "https://github.com/Tuth/ob12-emu",
    "",
    "https://github.com/Tuth/ob12-emu/issues",
    panel_version,
    "OB-12 hardware emulator: two CPUs and five DSPs running the unit's firmware.",
    features,
};

#ifdef _WIN32
const char* const window_api = CLAP_WINDOW_API_WIN32;
#else
const char* const window_api = CLAP_WINDOW_API_COCOA;
#endif

// How this process's host counts an editor's size: 0 not known yet, 1 in pixels (as CLAP has it on
// Windows), above 1 in logical units of that many pixels. On macOS sizes are logical for everyone.
double seen_host_scale = 0;

struct Plugin {
    clap_plugin_t clap{};
    const clap_host_t* host = nullptr;
    const clap_host_gui_t* host_gui = nullptr;
    std::unique_ptr<Instrument> instrument;
    std::mutex instrument_lock;  // activate and the editor may come in either order; one machine only
    std::unique_ptr<PanelView> view;
    uint32_t width = PanelView::base_width, height = 400;  // pixels, as CLAP has them on Windows
    double host_scale = 1;  // above 1: the host counts in logical units, this many pixels each
    bool host_set_size = false;  // the size in force came from the host, not from the panel or the opening
#ifdef _WIN32
    HWND parent = nullptr;
    UINT_PTR units_timer = 0;
    int units_tries = 0;
#endif
    double rate = 48000;
    std::atomic<bool> offline{false};
    std::vector<float> scratch[2];  // for a host that hands over 64 bit buffers only

    ProjectState project;  // see ob12_machine.h
    Instrument* ensure() {
        std::lock_guard<std::mutex> hold(instrument_lock);
        if (!instrument) {
            auto* fresh = new Instrument;
            if (fresh->start()) { instrument.reset(fresh); project.started(*fresh); }
            else delete fresh;
        }
        return instrument.get();
    }

    uint32_t height_for(uint32_t w) const { return (uint32_t)std::lround(w / view->aspect()) + view->extra_height(); }
    uint32_t to_host(uint32_t pixels) const { return (uint32_t)std::lround(pixels / host_scale); }
    uint32_t from_host(uint32_t units) const { return (uint32_t)std::lround(units * host_scale); }

#ifdef _WIN32
    // A host on a scaled display that takes the editor's size for logical units makes the window that
    // many times too large and leaves the panel in its corner. It shows in the parent's client area:
    // the size in force times the display's scale, where a host counting in pixels has that size
    // itself. Such a host sizes its window after its calls, so a short timer looks. Once seen, sizes
    // are converted both ways, for this editor and the next ones. A size the host had set is taken
    // for its units and the panel fills the window; otherwise the host is asked for the window that
    // fits the panel as it is.
    void check_host_units() {
        if (!view || !parent || seen_host_scale != 0) return;
        double scale = GetDpiForWindow(parent) / 96.0;
        RECT rc;
        if (scale <= 1) seen_host_scale = 1;  // nothing to tell apart on this display
        else if (!GetClientRect(parent, &rc)) return;
        else if (std::abs(rc.right - (long)width) <= 2) seen_host_scale = 1;
        else if (std::abs(rc.right - std::lround(width * scale)) <= 2) seen_host_scale = scale;
        else return;  // the window is not settled yet
        stop_units_timer();
        if (seen_host_scale == 1) return;
        host_scale = seen_host_scale;
        if (host_set_size) set_size(from_host(width), from_host(height));
        else if (host_gui) host_gui->request_resize(host, to_host(width), to_host(height));
    }
    static std::vector<Plugin*>& watching() { static std::vector<Plugin*> list; return list; }
    static void CALLBACK units_tick(HWND, UINT, UINT_PTR id, DWORD) {
        for (Plugin* p : watching()) {
            if (p->units_timer != id) continue;
            if (++p->units_tries > 150) p->stop_units_timer();  // half a minute: leave it
            else p->check_host_units();
            return;
        }
        KillTimer(nullptr, id);
    }
    void start_units_timer() {
        if (units_timer || seen_host_scale != 0) return;
        units_tries = 0;
        units_timer = SetTimer(nullptr, 0, 200, units_tick);
        if (units_timer) watching().push_back(this);
    }
    void stop_units_timer() {
        if (!units_timer) return;
        KillTimer(nullptr, units_timer);
        units_timer = 0;
        auto& list = watching();
        list.erase(std::remove(list.begin(), list.end(), this), list.end());
    }
#else
    void check_host_units() {}
    void start_units_timer() {}
    void stop_units_timer() {}
#endif

    void set_size(uint32_t w, uint32_t h) {
        width = w;
        height = h;
        view->resize((int)w, (int)h);
        save_editor_width((int)w);
    }

    // From the panel: a size from its menu, or the same width again when the keyboard section or the
    // preferences page changed the shape.
    void request_width(int w) {
        uint32_t h = height_for((uint32_t)w);
        if (!host_gui) return;
        host_set_size = false;
        host_gui->resize_hints_changed(host);
        if (!host_gui->request_resize(host, to_host((uint32_t)w), to_host(h))) return;
        if (view && (width != (uint32_t)w || height != h)) set_size((uint32_t)w, h);  // not every host calls back
    }
};

Plugin& self(const clap_plugin_t* plugin) { return *(Plugin*)plugin->plugin_data; }

// A message's own length: a host may pad a short one to three bytes, and the padding would run on
// under the running status.
int midi_length(uint8_t status) {
    if (status >= 0xf8 || status == 0xf6) return 1;
    if (status == 0xf1 || status == 0xf3 || (status >= 0xc0 && status < 0xe0)) return 2;
    return 3;
}

bool plugin_init(const clap_plugin_t* plugin) {
    Plugin& p = self(plugin);
    p.host_gui = (const clap_host_gui_t*)p.host->get_extension(p.host, CLAP_EXT_GUI);
    return true;
}
void plugin_destroy(const clap_plugin_t* plugin) {
    Plugin* p = &self(plugin);
    p->stop_units_timer();
    p->view.reset();
    p->instrument.reset();
    delete p;
}
bool plugin_activate(const clap_plugin_t* plugin, double sample_rate, uint32_t, uint32_t max_frames) {
    Plugin& p = self(plugin);
    p.rate = sample_rate;
    for (auto& s : p.scratch) s.assign(max_frames, 0.f);
    p.ensure();  // a plug-in scan never activates, so it never boots the machine
    return true;
}
void plugin_deactivate(const clap_plugin_t*) {}
bool plugin_start_processing(const clap_plugin_t*) { return true; }
void plugin_stop_processing(const clap_plugin_t*) {}
void plugin_reset(const clap_plugin_t*) {}
void plugin_on_main_thread(const clap_plugin_t*) {}

clap_process_status plugin_process(const clap_plugin_t* plugin, const clap_process_t* process) {
    Plugin& p = self(plugin);
    Instrument* inst = p.instrument.get();
    if (inst) {
        const clap_event_transport_t* t = process->transport;
        inst->host_tempo.store(!t ? 0.f : !(t->flags & CLAP_TRANSPORT_IS_PLAYING) ? -1.f : (t->flags & CLAP_TRANSPORT_HAS_TEMPO) ? (float)t->tempo : 0.f, std::memory_order_relaxed);
    }
    if (inst && inst->engine && process->in_events) {
        // A MIDI bridge: each message keeps its channel, as on the unit's MIDI IN. The host hands the
        // events over in sample order; they go to the Master's MIDI input at the start of the block.
        uint32_t count = process->in_events->size(process->in_events);
        for (uint32_t i = 0; i < count; i++) {
            const clap_event_header_t* e = process->in_events->get(process->in_events, i);
            if (!e || e->space_id != CLAP_CORE_EVENT_SPACE_ID) continue;
            if (e->type == CLAP_EVENT_NOTE_ON || e->type == CLAP_EVENT_NOTE_OFF || e->type == CLAP_EVENT_NOTE_CHOKE) {
                auto* n = (const clap_event_note_t*)e;
                if (n->key < 0 || n->key > 127) continue;  // a wildcard: nothing a MIDI input knows
                bool on = e->type == CLAP_EVENT_NOTE_ON;
                int velocity = (int)std::lround(n->velocity * 127);
                uint8_t bytes[3] = {(uint8_t)((on ? 0x90 : 0x80) | (std::max<int>(n->channel, 0) & 15)), (uint8_t)n->key,
                                    (uint8_t)(on ? std::clamp(velocity, 1, 127) : e->type == CLAP_EVENT_NOTE_CHOKE ? 0 : std::clamp(velocity, 0, 127))};
                inst->engine->midi(bytes, 3);
            } else if (e->type == CLAP_EVENT_MIDI) {
                auto* m = (const clap_event_midi_t*)e;
                if (m->data[0] >= 0x80 && m->data[0] != 0xf0 && m->data[0] != 0xf7) inst->engine->midi(m->data, midi_length(m->data[0]));
            } else if (e->type == CLAP_EVENT_MIDI_SYSEX) {
                auto* s = (const clap_event_midi_sysex_t*)e;
                if (s->buffer && s->size) inst->engine->midi(s->buffer, (int)s->size);
            }
        }
    }
    uint32_t n = process->frames_count;
    if (!n || process->audio_outputs_count < 1 || !process->audio_outputs || process->audio_outputs[0].channel_count < 1) return CLAP_PROCESS_CONTINUE;
    clap_audio_buffer_t& out = process->audio_outputs[0];
    bool wide = !out.data32;
    if (wide && (!out.data64 || p.scratch[0].size() < n)) return CLAP_PROCESS_ERROR;
    bool stereo = out.channel_count > 1;
    float* l = wide ? p.scratch[0].data() : out.data32[0];
    float* r = !stereo ? nullptr : wide ? p.scratch[1].data() : out.data32[1];
    bool silent = !inst || !inst->engine;
    if (silent) {
        memset(l, 0, n * sizeof(float));
        if (r) memset(r, 0, n * sizeof(float));
    } else {
        inst->step = 48000.0 / p.rate;
        inst->render(l, r, (int)n, p.offline);
    }
    if (wide) {
        for (uint32_t i = 0; i < n; i++) out.data64[0][i] = l[i];
        if (r) for (uint32_t i = 0; i < n; i++) out.data64[1][i] = r[i];
    }
    out.constant_mask = silent ? (stereo ? 3 : 1) : 0;
    return CLAP_PROCESS_CONTINUE;
}

uint32_t audio_ports_count(const clap_plugin_t*, bool is_input) { return is_input ? 0 : 1; }
bool audio_ports_get(const clap_plugin_t*, uint32_t index, bool is_input, clap_audio_port_info_t* info) {
    if (is_input || index) return false;
    *info = {};
    info->id = 0;
    strncpy(info->name, "Main Out", CLAP_NAME_SIZE - 1);
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
const clap_plugin_audio_ports_t audio_ports = {audio_ports_count, audio_ports_get};

uint32_t note_ports_count(const clap_plugin_t*, bool is_input) { return is_input ? 1 : 0; }
bool note_ports_get(const clap_plugin_t*, uint32_t index, bool is_input, clap_note_port_info_t* info) {
    if (!is_input || index) return false;
    *info = {};
    info->id = 0;
    info->supported_dialects = CLAP_NOTE_DIALECT_MIDI | CLAP_NOTE_DIALECT_CLAP;
    info->preferred_dialect = CLAP_NOTE_DIALECT_MIDI;  // controllers, bend and pressure come with it
    strncpy(info->name, "MIDI In", CLAP_NAME_SIZE - 1);
    return true;
}
const clap_plugin_note_ports_t note_ports = {note_ports_count, note_ports_get};

// An offline render waits for the machine, as the VST3 does in its offline mode.
bool render_hard_realtime(const clap_plugin_t*) { return false; }
bool render_set(const clap_plugin_t* plugin, clap_plugin_render_mode mode) {
    self(plugin).offline = mode == CLAP_RENDER_OFFLINE;
    return true;
}
const clap_plugin_render_t render = {render_hard_realtime, render_set};

bool gui_is_api_supported(const clap_plugin_t*, const char* api, bool is_floating) { return !is_floating && api && !strcmp(api, window_api); }
bool gui_get_preferred_api(const clap_plugin_t*, const char** api, bool* is_floating) {
    *api = window_api;
    *is_floating = false;
    return true;
}
bool gui_create(const clap_plugin_t* plugin, const char* api, bool is_floating) {
    Plugin& p = self(plugin);
    if (!gui_is_api_supported(plugin, api, is_floating) || p.view) return false;
    Instrument* inst = p.ensure();
    if (!inst) { firmware_notice(); return false; }
    p.view.reset(new PanelView(*inst->engine, rom_folder() + sep + "panel.ob12p"));
    p.width = (uint32_t)load_editor_width();
    p.height = p.height_for(p.width);
    p.host_scale = seen_host_scale > 1 ? seen_host_scale : 1;
    p.host_set_size = false;
    p.view->on_width_request([&p](int w) { p.request_width(w); });
    return true;
}
void gui_destroy(const clap_plugin_t* plugin) {
    Plugin& p = self(plugin);
    p.stop_units_timer();
    p.view.reset();
#ifdef _WIN32
    p.parent = nullptr;
#endif
}
bool gui_set_scale(const clap_plugin_t*, double) { return false; }  // sizes are pixels; the user picks the size
bool gui_get_size(const clap_plugin_t* plugin, uint32_t* width, uint32_t* height) {
    Plugin& p = self(plugin);
    if (!p.view) return false;
    *width = p.to_host(p.width);
    *height = p.to_host(p.height);
    return true;
}
bool gui_can_resize(const clap_plugin_t*) { return true; }
bool gui_get_resize_hints(const clap_plugin_t* plugin, clap_gui_resize_hints_t* hints) {
    Plugin& p = self(plugin);
    if (!p.view) return false;
    hints->can_resize_horizontally = true;
    hints->can_resize_vertically = true;
    hints->preserve_aspect_ratio = p.view->extra_height() == 0;  // the macOS panel has a bar of fixed height under it
    hints->aspect_ratio_width = PanelView::base_width;
    hints->aspect_ratio_height = p.height_for(PanelView::base_width);
    return true;
}
bool gui_adjust_size(const clap_plugin_t* plugin, uint32_t* width, uint32_t* height) {
    Plugin& p = self(plugin);
    if (!p.view) return false;
    uint32_t w = std::clamp<uint32_t>(p.from_host(*width), min_editor_width, 6000);
    *width = p.to_host(w);
    *height = p.to_host(p.height_for(w));
    return true;
}
bool gui_set_size(const clap_plugin_t* plugin, uint32_t width, uint32_t height) {
    Plugin& p = self(plugin);
    if (!p.view) return false;
    // A host should come here with a size from adjust_size. One that lets its window be dragged freely
    // does not: the panel keeps its shape, taking the width when that changed and the height otherwise,
    // and the host is asked for the window that fits.
    uint32_t w = p.from_host(width), h = p.from_host(height);
    if (std::abs((long)h - (long)p.height_for(w)) > 2) {
        if (w == p.width) w = (uint32_t)std::lround(((long)h - (long)(p.height_for(w) - (uint32_t)std::lround(w / p.view->aspect()))) * p.view->aspect());
        w = std::clamp<uint32_t>(w, min_editor_width, 6000);
        h = p.height_for(w);
        p.set_size(w, h);
        p.host_set_size = false;
        if (p.host_gui) p.host_gui->request_resize(p.host, p.to_host(w), p.to_host(h));
        return true;
    }
    p.set_size(w, h);
    p.host_set_size = true;
    p.check_host_units();
    return true;
}
bool gui_set_parent(const clap_plugin_t* plugin, const clap_window_t* window) {
    Plugin& p = self(plugin);
    if (!p.view || !window || !window->ptr) return false;
    if (!p.view->attach(window->ptr)) return false;
#ifdef _WIN32
    p.parent = (HWND)window->win32;
#endif
    p.view->resize((int)p.width, (int)p.height);
    p.start_units_timer();
    p.check_host_units();
    return true;
}
bool gui_set_transient(const clap_plugin_t*, const clap_window_t*) { return false; }
void gui_suggest_title(const clap_plugin_t*, const char*) {}
bool gui_show(const clap_plugin_t* plugin) {
    self(plugin).check_host_units();  // a host may size the parent only now
    return true;
}
bool gui_hide(const clap_plugin_t*) { return true; }
const clap_plugin_gui_t gui = {gui_is_api_supported, gui_get_preferred_api, gui_create, gui_destroy, gui_set_scale, gui_get_size, gui_can_resize,
                               gui_get_resize_hints, gui_adjust_size, gui_set_size, gui_set_parent, gui_set_transient, gui_suggest_title, gui_show, gui_hide};

// The project's state is the machine as it stands: see ProjectState in ob12_machine.h.
bool state_save(const clap_plugin_t* plugin, const clap_ostream_t* stream) {
    Plugin& p = self(plugin);
    std::vector<uint8_t> bytes;
    Instrument* now;
    { std::lock_guard<std::mutex> hold(p.instrument_lock); now = p.instrument.get(); }
    p.project.get(now, bytes);
    for (size_t at = 0; at < bytes.size();) {
        int64_t wrote = stream->write(stream, bytes.data() + at, bytes.size() - at);
        if (wrote <= 0) return false;
        at += (size_t)wrote;
    }
    return true;
}
bool state_load(const clap_plugin_t* plugin, const clap_istream_t* stream) {
    Plugin& p = self(plugin);
    std::vector<uint8_t> bytes, chunk(1 << 16);
    for (;;) {
        int64_t got = stream->read(stream, chunk.data(), chunk.size());
        if (got < 0) return false;
        if (got == 0 || bytes.size() > (64u << 20)) break;
        bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + got);
    }
    // Nothing at all is what an instance that never ran saved; anything else must be one of ours.
    if (!bytes.empty() && !Engine::is_state(bytes.data(), bytes.size())) return false;
    std::lock_guard<std::mutex> hold(p.instrument_lock);
    p.project.set(bytes.data(), bytes.size(), p.instrument.get());
    return true;
}
const clap_plugin_state_t state = {state_save, state_load};

// The unit's programs as presets inside the plug-in: the provider lists them for the host's browser, the
// load key is the program's number ("A-001"), and loading one calls it up on the unit.
bool preset_from_location(const clap_plugin_t* plugin, uint32_t kind, const char* location, const char* key) {
    Plugin& p = self(plugin);
    auto* host = (const clap_host_preset_load_t*)p.host->get_extension(p.host, CLAP_EXT_PRESET_LOAD);
    if (!host) host = (const clap_host_preset_load_t*)p.host->get_extension(p.host, CLAP_EXT_PRESET_LOAD_COMPAT);
    for (int i = 0; kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN && key && i < ob12programs::count; i++) {
        if (ob12programs::number(i) != key) continue;
        Instrument* inst = p.ensure();
        if (!inst) break;
        inst->program.choose(i, true);
        if (host && host->loaded) host->loaded(p.host, kind, location, key);
        return true;
    }
    if (host && host->on_error) host->on_error(p.host, kind, location, key, 0, "not a program of the unit, or no firmware");
    return false;
}
const clap_plugin_preset_load_t preset_load = {preset_from_location};

const clap_preset_discovery_provider_descriptor_t provider_descriptor = {CLAP_VERSION_INIT, "com.github.tuth.ob12.programs", "OB-12 programs", "Tamas (private)"};
bool provider_init(const clap_preset_discovery_provider_t* provider) {
    auto* indexer = (const clap_preset_discovery_indexer_t*)provider->provider_data;
    const clap_preset_discovery_location_t place = {CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT, "OB-12 programs", CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr};
    return indexer->declare_location(indexer, &place);
}
void provider_destroy(const clap_preset_discovery_provider_t* provider) { delete provider; }
bool provider_get_metadata(const clap_preset_discovery_provider_t*, uint32_t kind, const char*, const clap_preset_discovery_metadata_receiver_t* to) {
    if (kind != CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN) return false;
    const clap_universal_plugin_id_t id = {"clap", descriptor.id};
    std::vector<std::string> names = program_names(nullptr);
    for (int i = 0; i < ob12programs::count; i++) {
        if (!to->begin_preset(to, names[i].c_str(), ob12programs::number(i).c_str())) return true;
        to->add_plugin_id(to, &id);
        to->set_flags(to, CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT);
    }
    return true;
}
const void* provider_get_extension(const clap_preset_discovery_provider_t*, const char*) { return nullptr; }
uint32_t provider_count(const clap_preset_discovery_factory_t*) { return 1; }
const clap_preset_discovery_provider_descriptor_t* provider_get_descriptor(const clap_preset_discovery_factory_t*, uint32_t index) { return index ? nullptr : &provider_descriptor; }
const clap_preset_discovery_provider_t* provider_create(const clap_preset_discovery_factory_t*, const clap_preset_discovery_indexer_t* indexer, const char* id) {
    if (!indexer || !id || strcmp(id, provider_descriptor.id)) return nullptr;
    return new clap_preset_discovery_provider_t{&provider_descriptor, (void*)indexer, provider_init, provider_destroy, provider_get_metadata, provider_get_extension};
}
const clap_preset_discovery_factory_t preset_factory = {provider_count, provider_get_descriptor, provider_create};

const void* plugin_get_extension(const clap_plugin_t*, const char* id) {
    if (!strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &audio_ports;
    if (!strcmp(id, CLAP_EXT_NOTE_PORTS)) return &note_ports;
    if (!strcmp(id, CLAP_EXT_RENDER)) return &render;
    if (!strcmp(id, CLAP_EXT_GUI)) return &gui;
    if (!strcmp(id, CLAP_EXT_STATE)) return &state;
    if (!strcmp(id, CLAP_EXT_PRESET_LOAD) || !strcmp(id, CLAP_EXT_PRESET_LOAD_COMPAT)) return &preset_load;
    return nullptr;
}

uint32_t factory_count(const clap_plugin_factory_t*) { return 1; }
const clap_plugin_descriptor_t* factory_descriptor(const clap_plugin_factory_t*, uint32_t index) { return index ? nullptr : &descriptor; }
const clap_plugin_t* factory_create(const clap_plugin_factory_t*, const clap_host_t* host, const char* plugin_id) {
    if (!host || !clap_version_is_compatible(host->clap_version) || !plugin_id || strcmp(plugin_id, descriptor.id)) return nullptr;
    auto* p = new Plugin;
    p->host = host;
    p->clap = {&descriptor, p, plugin_init, plugin_destroy, plugin_activate, plugin_deactivate, plugin_start_processing, plugin_stop_processing,
               plugin_reset, plugin_process, plugin_get_extension, plugin_on_main_thread};
    return &p->clap;
}
const clap_plugin_factory_t factory = {factory_count, factory_descriptor, factory_create};

bool entry_init(const char*) { return true; }
void entry_deinit() {}
const void* entry_get_factory(const char* factory_id) {
    if (!strcmp(factory_id, CLAP_PLUGIN_FACTORY_ID)) return &factory;
    if (!strcmp(factory_id, CLAP_PRESET_DISCOVERY_FACTORY_ID) || !strcmp(factory_id, CLAP_PRESET_DISCOVERY_FACTORY_ID_COMPAT)) return &preset_factory;
    return nullptr;
}

}  // namespace

extern "C" {
#ifdef _WIN32
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) module_handle = instance;
    return TRUE;
}
#endif
CLAP_EXPORT extern const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, entry_init, entry_deinit, entry_get_factory};
}
