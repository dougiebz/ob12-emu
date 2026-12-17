// The machine as a plug-in holds it, shared by the VST3 and the CLAP: where the firmware and the user's
// folder are, the analog output stage, the engine on its own thread filling a ring, and the editor's
// saved width. Windows and macOS: the few system calls differ, marked below.
#pragma once
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>
#else
#include <CoreFoundation/CoreFoundation.h>
#include <pthread.h>
#include <sys/qos.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ob12_mac.h"
#endif
#include "ob12_engine.h"
#include "ob12_programs.h"
#include "panel_view.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
inline HINSTANCE module_handle = nullptr;  // set by the plug-in's DllMain
#endif
inline const int ring_size = 1 << 15;   // frames, a power of two
inline const int lead_frames = 2304;    // 48 ms in the ring

#ifdef _WIN32
inline const char* const sep = "\\";
inline bool file_exists(const std::string& path) { return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES; }
inline void sleep_1ms() { Sleep(1); }

// %LOCALAPPDATA%\OB12: the unit's flash, the editor width, the opt-in log. Empty if there is none.
inline std::string user_folder(bool make) {
    const char* base = getenv("LOCALAPPDATA");
    if (!base) return "";
    std::string folder = std::string(base) + "\\OB12";
    if (make) CreateDirectoryA(folder.c_str(), nullptr);
    return folder;
}

inline std::string rom_folder() {
    if (const char* env = getenv("OB12_ROM")) return env;
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module_handle, path, MAX_PATH);
    std::string here = path;
    here = here.substr(0, here.find_last_of("\\/"));
    std::string beside = here + "\\rom";
    if (file_exists(beside + "\\12cpu152-CPU-v1.52-FINAL.bin")) return beside;
    // One copy for the VST3, the CLAP and the player: %LOCALAPPDATA%\OB12\rom, with skin beside it.
    if (const char* base = getenv("LOCALAPPDATA")) {
        std::string shared = std::string(base) + "\\OB12\\rom";
        if (file_exists(shared + "\\12cpu152-CPU-v1.52-FINAL.bin")) return shared;
    }
    return "F:\\Claude\\OB-12\\rom";
}
// No firmware: said once in a process, when the host asks for the editor.
inline void firmware_notice() {
    static std::atomic<bool> said{false};
    if (said.exchange(true)) return;
    const char* base = getenv("LOCALAPPDATA");
    std::string place = base ? std::string(base) + "\\OB12\\rom" : std::string("a folder named rom beside the plug-in");
    MessageBoxA(nullptr, ("The firmware was not found.\n\nPut the rom folder here and load the plug-in again:\n" + place).c_str(),
                "OB-12", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
}
#else
inline const char* const sep = "/";
inline bool file_exists(const std::string& path) { struct stat st; return stat(path.c_str(), &st) == 0; }
inline void sleep_1ms() { usleep(1000); }
// ~/Library/Application Support/OB12, and the rom folder inside the bundle: see mac/ob12_mac.h.
inline std::string user_folder(bool make) { return ob12mac::support_folder(make); }
inline std::string rom_folder() { return ob12mac::rom_folder(); }
// No firmware: said once in a process, when the host asks for the editor. The call does not wait.
inline void firmware_notice() {
    static std::atomic<bool> said{false};
    if (said.exchange(true)) return;
    CFUserNotificationDisplayNotice(0, kCFUserNotificationCautionAlertLevel, nullptr, nullptr, nullptr, CFSTR("OB-12"),
        CFSTR("The firmware was not found.\n\nPut the rom folder in ~/Library/Application Support/OB12/rom and load the plug-in again."), nullptr);
}
#endif

// The analog output channel of the main board (service manual, "OUTPUT STEREO CHANNEL" and "ANALOG
// OUTPUTs", sheets 1/15 and 11/15): PCM1716 DAC, 3.1 Vpp at digital full scale; an MFB low pass with
// gain 1 (R150 / R143 = 2K55 / 2K55); an inverting stage with gain 2.375 (R149 / R146 = 47K5 / 20K0),
// 7.35 Vpp; C80 10u into R141 47K and C25 10u into R54 10K couple it. The op amps run on +-12 V, far
// from 7.35 Vpp, so the path is linear: a gain and two DC blocks. The low passes (47 kHz, 70.5 kHz)
// take about 0.5 dB at 20 kHz and are left out. The plug-in's full scale stays the DAC's, so the jack
// level comes out 7.5 dB above it.
struct AnalogOut {
    static constexpr float gain = 47.5f / 20.0f;
    float x1[2] = {}, y1[2] = {}, x2[2] = {}, y2[2] = {};
    float a1 = 0, a2 = 0;  // one pole high pass coefficients at 48 kHz
    AnalogOut() {
        a1 = 1.f / (1.f + 6.2831853f * (1.f / (6.2831853f * 10e-6f * 47e3f)) / 48000.f);  // 0.34 Hz
        a2 = 1.f / (1.f + 6.2831853f * (1.f / (6.2831853f * 10e-6f * 10e3f)) / 48000.f);  // 1.6 Hz
    }
    float run(int c, float x) {
        float h1 = a1 * (y1[c] + x - x1[c]); x1[c] = x; y1[c] = h1;
        float g = h1 * gain;
        float h2 = a2 * (y2[c] + g - x2[c]); x2[c] = g; y2[c] = h2;
        return h2;
    }
};

// The machine and its feeding thread.
struct Instrument {
    std::unique_ptr<Engine> engine;
    std::thread feeder;
    std::atomic<bool> stop{false};
    std::vector<float> ring = std::vector<float>(ring_size * 2);
    std::atomic<uint32_t> written{0}, read{0};
    std::atomic<long> underruns{0};
    AnalogOut analog;
    double position = 0, step = 1;  // resampling, frames of 48 kHz per host frame
    float last[2] = {}, next[2] = {};

    // The host's tempo goes to the unit as MIDI clock, 24 ticks to a quarter note; 0: no clock. The unit
    // follows it where its SYSTEM, MIDI SYNC, RX CLOCK page says so (Arpeggio, Phrase Rec., Auto Morph:
    // OFF as it comes, 1X to follow). The block runs a millisecond at a time, the machine's own step for
    // taking input, so the ticks reach it evenly. Only when the user has set "follow host tempo" on the
    // preferences page (PanelView::host_clock), which also sets the unit's page.
    std::atomic<float> host_tempo{0};
    double clock_phase = 0;
    ob12programs::Choice program;  // from the host's list
    void run_block(int32_t* block) {
        if (!state_work.load(std::memory_order_acquire)) program.step(*engine);
        engine->all_channels(PanelView::all_channels());  // a setting of the preferences page
        float tempo = PanelView::host_clock() ? host_tempo.load(std::memory_order_relaxed) : 0;
        if (tempo <= 0) { clock_phase = 0; engine->run(block, 240); return; }
        for (int part = 0; part < 5; part++) {
            clock_phase += 0.001 * tempo / 60 * 24;
            while (clock_phase >= 1) { clock_phase -= 1; const uint8_t tick = 0xf8; engine->midi(&tick, 1); }
            engine->run(block + part * 96, 48);
        }
    }
    bool start() {
        std::string rom = rom_folder();
        if (!file_exists(rom + sep + "12cpu152-CPU-v1.52-FINAL.bin")) return false;
#ifdef _WIN32
        timeBeginPeriod(1);
#endif
        engine.reset(new Engine(rom));
        // The unit's memory, one for every project, as on a unit: flash.bin in the user folder.
        std::string folder = user_folder(true);
        if (!folder.empty()) engine->set_flash_file(folder + sep + "flash.bin");
        feeder = std::thread([this]() {
#ifdef __APPLE__
            pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
            pthread_setname_np("OB-12 engine");
#endif
            std::vector<int32_t> block(240 * 2);
            // A host that stops asking for audio (transport stopped, no device, a frozen track) would
            // leave the ring full and the machine standing: keys, the display and MIDI dead. After
            // 200 ms without a read the machine goes on at its own pace, 240 frames every 5 ms, and
            // that sound is dropped; the first read brings the ring back.
            using clock = std::chrono::steady_clock;
            uint32_t read_seen = 0;
            clock::time_point read_at = clock::now();
            while (!stop) {
                state_step();
                uint32_t taken = read.load(std::memory_order_acquire);
                uint32_t fill = written.load(std::memory_order_relaxed) - taken;
                bool ready = engine->sounding_ready();
                if (ready && fill >= (uint32_t)lead_frames) {
                    clock::time_point now = clock::now();
                    if (taken != read_seen) { read_seen = taken; read_at = now; }
                    if (now - read_at < std::chrono::milliseconds(200)) { sleep_1ms(); continue; }
                    run_block(block.data());
                    while (!stop && clock::now() - now < std::chrono::milliseconds(5)) sleep_1ms();
                    continue;
                }
                read_seen = taken;
                read_at = clock::now();
                run_block(block.data());
                if (!ready) continue;
                uint32_t w = written.load(std::memory_order_relaxed);
                const float gain = PanelView::output_gain();  // the user's final gain, after the analog stage
                for (int i = 0; i < 240; i++, w++) {
                    ring[(w & (ring_size - 1)) * 2] = analog.run(0, block[i * 2] / 8388608.f) * gain;
                    ring[(w & (ring_size - 1)) * 2 + 1] = analog.run(1, block[i * 2 + 1] / 8388608.f) * gain;
                }
                written.store(w, std::memory_order_release);
            }
        });
        return true;
    }
    ~Instrument() {
#ifdef _WIN32
        timeEndPeriod(1);
#endif
        stop = true;
        if (feeder.joinable()) feeder.join();
        if (getenv("OB12_VST_LOG")) printf("written %u read %u underruns %ld\n", written.load(), read.load(), underruns.load());
    }
    // The host's project state is a snapshot of the machine (Engine::save_state). The feeder takes and
    // loads it between two runs; other threads ask and wait. A snapshot to load waits until the
    // machine's memory is ready: at once with a stored memory file, else after the start-up.
    std::mutex state_lock;
    std::condition_variable state_made;
    std::vector<uint8_t> state_in, state_out;
    bool state_asked = false, state_answered = false;
    std::atomic<bool> state_work{false};
    void state_step() {  // the feeder, between two runs
        if (!state_work.load(std::memory_order_acquire)) return;
        std::unique_lock<std::mutex> hold(state_lock);
        if (!state_in.empty() && engine->memory_ready()) {
            if (engine->load_state(state_in.data(), state_in.size())) program.cancel();  // one it cannot take leaves the machine as it is
            state_in.clear();
        }
        if (state_asked) {
            engine->save_state(state_out);
            state_asked = false;
            state_answered = true;
            state_made.notify_all();
        }
        state_work.store(!state_in.empty(), std::memory_order_release);
    }
    void load_state(const uint8_t* bytes, size_t count) {
        std::lock_guard<std::mutex> hold(state_lock);
        state_in.assign(bytes, bytes + count);
        state_work.store(true, std::memory_order_release);
    }
    bool save_state(std::vector<uint8_t>& out) {
        if (!engine || !feeder.joinable()) return false;
        std::unique_lock<std::mutex> hold(state_lock);
        if (!state_in.empty()) { out = state_in; return true; }  // not in the machine yet: it is the state all the same
        state_asked = true;
        state_answered = false;
        state_work.store(true, std::memory_order_release);
        if (!state_made.wait_for(hold, std::chrono::seconds(2), [this]() { return state_answered; })) { state_asked = false; return false; }
        out.swap(state_out);
        return true;
    }
    // The program in use; -1 while the machine starts or a project's snapshot waits to be loaded.
    int unit_program() const {
        if (!engine || state_work.load(std::memory_order_acquire)) return -1;
        int asked = program.pending();
        return asked >= 0 ? asked : engine->program();
    }
    bool pull() {
        uint32_t r = read.load(std::memory_order_relaxed);
        if (written.load(std::memory_order_acquire) == r) return false;
        last[0] = next[0];
        last[1] = next[1];
        next[0] = ring[(r & (ring_size - 1)) * 2];
        next[1] = ring[(r & (ring_size - 1)) * 2 + 1];
        read.store(r + 1, std::memory_order_release);
        return true;
    }
    void render(float* l, float* r, int n, bool wait) {
        for (int i = 0; i < n; i++) {
            position += step;
            bool held = false;
            while (position >= 1) {
                while (!pull()) {
                    if (wait && engine->sounding_ready()) { sleep_1ms(); continue; }
                    held = true;
                    break;
                }
                if (held) break;
                position -= 1;
            }
            if (held) { underruns++; position = 0; l[i] = 0; if (r) r[i] = 0; continue; }
            float a = (float)position;
            l[i] = last[0] + (next[0] - last[0]) * a;
            if (r) r[i] = last[1] + (next[1] - last[1]) * a;
        }
    }
};

// A plug-in instance's project state. A host may set it before the machine exists (state first, then
// activate) and ask for it when there is none: then it is kept and handed on as it came.
struct ProjectState {
    std::mutex lock;
    std::vector<uint8_t> bytes;
    void set(const uint8_t* data, size_t count, Instrument* instrument) {
        { std::lock_guard<std::mutex> hold(lock); bytes.assign(data, data + count); }
        if (instrument && count) instrument->load_state(data, count);
    }
    void started(Instrument& instrument) {
        std::lock_guard<std::mutex> hold(lock);
        if (!bytes.empty()) instrument.load_state(bytes.data(), bytes.size());
    }
    bool get(Instrument* instrument, std::vector<uint8_t>& out) {
        bool fresh = instrument && instrument->save_state(out);
        std::lock_guard<std::mutex> hold(lock);
        if (fresh) bytes = out; else out = bytes;
        return !out.empty();
    }
};

// The programs' names for the host's list, with or without a machine.
inline std::vector<std::string> program_names(const Instrument* instrument) {
    std::string folder = user_folder(false);
    return ob12programs::names(instrument ? instrument->engine.get() : nullptr, rom_folder(), folder.empty() ? "" : folder + sep + "flash.bin");
}

constexpr int min_editor_width = 600;

// The chosen size is the user's, so it lives per user, not in the project.
inline std::string editor_width_file(bool make_folder) {
    std::string folder = user_folder(make_folder);
    if (folder.empty()) return "";
    return folder + sep + "editor_width.txt";
}

inline int load_editor_width() {
    int width = PanelView::base_width;
    if (FILE* f = fopen(editor_width_file(false).c_str(), "r")) {
        if (fscanf(f, "%d", &width) != 1) width = PanelView::base_width;
        fclose(f);
    }
    return std::clamp(width, min_editor_width, 6000);
}

inline void save_editor_width(int width) {
    if (FILE* f = fopen(editor_width_file(true).c_str(), "w")) {
        fprintf(f, "%d\n", width);
        fclose(f);
    }
}
