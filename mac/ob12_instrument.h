// The OB-12 machine for macOS: the engine, its feeding thread, the ring, the analog output stage
// and the resampler, as in the VST3. Shared by the Audio Unit (ob12_au.mm) and the app (ob12_app.mm).
#pragma once
#include <pthread.h>
#include <sys/qos.h>
#include <sys/stat.h>
#include <unistd.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>
#include "ob12_engine.h"
#include "panel_view.h"
#include "ob12_mac.h"

namespace ob12mac {

const int ring_size = 1 << 15;  // frames, a power of two
const int lead_frames = 2304;   // 48 ms in the ring

inline bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

// See ob12_vst3.cpp: PCM1716 DAC, gain 2.375 inverting stage, two DC blocks.
struct AnalogOut {
    static constexpr float gain = 47.5f / 20.0f;
    float x1[2] = {}, y1[2] = {}, x2[2] = {}, y2[2] = {};
    float a1 = 0, a2 = 0;
    AnalogOut() {
        a1 = 1.f / (1.f + 6.2831853f * (1.f / (6.2831853f * 10e-6f * 47e3f)) / 48000.f);
        a2 = 1.f / (1.f + 6.2831853f * (1.f / (6.2831853f * 10e-6f * 10e3f)) / 48000.f);
    }
    float run(int c, float x) {
        float h1 = a1 * (y1[c] + x - x1[c]); x1[c] = x; y1[c] = h1;
        float g = h1 * gain;
        float h2 = a2 * (y2[c] + g - x2[c]); x2[c] = g; y2[c] = h2;
        return h2;
    }
};

// The machine and its feeding thread, as in the VST3.
struct Instrument {
    std::unique_ptr<Engine> engine;
    std::thread feeder;
    std::atomic<bool> stop{false};
    std::vector<float> ring = std::vector<float>(ring_size * 2);
    std::atomic<uint32_t> written{0}, read{0};
    std::atomic<long> underruns{0};
    AnalogOut analog;
    double position = 0, step = 1;
    float last[2] = {}, next[2] = {};

    bool start() {
        std::string rom = ob12mac::rom_folder();
        if (!exists(rom + "/12cpu152-CPU-v1.52-FINAL.bin")) return false;
        try {
            engine.reset(new Engine(rom));
        } catch (...) {
            return false;
        }
        engine->set_flash_file(ob12mac::support_folder(true) + "/flash.bin");
        feeder = std::thread([this]() {
            pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
            pthread_setname_np("OB-12 engine");
            std::vector<int32_t> block(240 * 2);
            while (!stop) {
                uint32_t fill = written.load(std::memory_order_relaxed) - read.load(std::memory_order_acquire);
                bool ready = engine->sounding_ready();
                if (ready && fill >= (uint32_t)lead_frames) { usleep(1000); continue; }
                try {
                    engine->run(block.data(), 240);
                } catch (...) {
                    stop = true;
                    return;  // the firmware hit something unmodelled: silence, not a crashed host
                }
                if (!ready) continue;
                uint32_t w = written.load(std::memory_order_relaxed);
                const float gain = PanelView::output_gain();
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
        stop = true;
        if (feeder.joinable()) feeder.join();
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
                    if (wait && engine->sounding_ready() && !stop) { usleep(1000); continue; }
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

}  // namespace ob12mac
