// The unit's 256 programs as a host sees them: their names for its preset list, and a choice from that
// list called up on the unit. Windows and macOS.
#pragma once
#include "ob12_engine.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace ob12programs {

inline const int count = 256;  // 0 to 127 is A-001 to A-128, 128 to 255 is B-001 to B-128
inline const uint32_t flash_base = 0xd0000, record = 158, name_length = 12;  // in the Master's flash, the name first

inline std::string name_of(const uint8_t* raw) {
    std::string n;
    for (uint32_t i = 0; i < name_length; i++) n += raw[i] >= 0x20 && raw[i] < 0x7f ? (char)raw[i] : ' ';
    while (!n.empty() && n.back() == ' ') n.pop_back();
    return n;
}
inline std::string number(int program) {  // "A-001"
    char text[16];
    snprintf(text, sizeof text, "%c-%03d", program < 128 ? 'A' : 'B', program % 128 + 1);
    return text;
}

// The names as "A-001 name": from the running machine, or without one from the files it would start with
// (a host asks for its list before it lets the plug-in run): the factory programs and, over them, the
// stored flash, whose layout is Engine's (set_flash_file). With neither, the numbers alone.
inline std::vector<std::string> names(const Engine* engine, const std::string& rom_dir, const std::string& flash_file) {
    std::vector<uint8_t> raw(count * record, 0);
    if (engine) {
        engine->read_flash(flash_base, raw.data(), raw.size());
    } else {
        std::ifstream factory(rom_dir + "/presets/12prgFS.bin", std::ios::binary);
        factory.read((char*)raw.data(), raw.size());
        std::ifstream stored(flash_file, std::ios::binary);
        char magic[8];
        uint32_t at, size;
        if (stored.read(magic, 8) && !memcmp(magic, "OB12FLSH", 8))
            while (stored.read((char*)&at, 4) && stored.read((char*)&size, 4) && size <= 0x100000) {
                if (at == flash_base && size >= raw.size()) { stored.read((char*)raw.data(), raw.size()); break; }
                stored.seekg(size, std::ios::cur);
            }
    }
    std::vector<std::string> list(count);
    for (int i = 0; i < count; i++) {
        list[i] = number(i);
        std::string name = name_of(&raw[i * record]);
        if (!name.empty()) list[i] += " " + name;
    }
    return list;
}

// A program asked for by the host. Any thread asks; the thread that runs the engine plays it in, once
// the machine has started. A host may repeat the value it has (at a project's start, say), and that must
// not throw away an edited sound: the program already in use is only called up again when again is set.
struct Choice {
    std::atomic<int> wanted{-1};
    void choose(int program, bool again) { if (program >= 0 && program < count) wanted.store(program | (again ? count : 0)); }
    void cancel() { wanted.store(-1); playing = -1; }  // a project's snapshot is in: it holds its own program
    int pending() const { int w = wanted.load(); return w < 0 ? -1 : w % count; }

    // Before each run of 5 ms.
    void step(Engine& engine) {
        if (wanted.load(std::memory_order_relaxed) < 0 && playing < 0) return;
        if (!engine.sounding_ready()) return;
        if (wait > 0) { wait--; return; }
        int w = wanted.exchange(-1);
        if (w >= 0) {
            playing = w % count;
            tries = 3;
            if (w < count && engine.program() == playing) playing = -1;
        } else if (engine.program() == playing) playing = -1;
        // Sent again while the unit does not show it: just after its start it may not listen yet. Not for
        // ever: its own settings may filter program changes or map them to others.
        if (playing >= 0 && tries-- <= 0) playing = -1;
        if (playing < 0) return;
        engine.call_program(playing);
        wait = 200;
    }

private:
    int playing = -1, tries = 0, wait = 0;  // the engine's thread only
};

}  // namespace ob12programs
