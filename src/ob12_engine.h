// The instrument as a library: two CPUs and five DSPs behind a small live interface.
// One thread calls run(). Any thread may call the input functions; they take effect at the next
// millisecond. ob12_system.cpp stays the research tool; this is what the player and plugin use.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

class Engine {
public:
    explicit Engine(const std::string& rom_dir);
    ~Engine();

    // Runs the machine until n frames at 48 kHz are out. 24 bit values, left and right interleaved.
    void run(int32_t* frames, int n);

    void midi(const uint8_t* bytes, int count);          // into the Master's MIDI input  (31250 baud, a .syx whole)
    // Channel messages of every channel go in on channel 1 (off as the engine comes): for a host that
    // keeps the keyboard's own channel while the unit hears one.
    void all_channels(bool on);
    // The wheels as MIDI IN last moved them, for a display: 0 the pitch wheel, 0 to 16383 with 8192 at
    // rest; 1 the modulation wheel, 0 to 127. Any channel.
    int wheel(int which) const;
    bool note_held(int note) const;                      // a note on has come in on any channel and no note off yet: for a keyboard display

    // The Master's flash (29F800, 1 MB) is the unit's only memory that survives switching off:
    // the SRAM has no battery. Call before the first run(): sectors stored in the file replace
    // the factory image; after the firmware writes flash and goes quiet for a second, the
    // sectors that differ from the factory image are saved there again, and at the end.
    void set_flash_file(const std::string& path);
    long flash_writes() const;                           // erases and words programmed so far

    // A .syx (or the sysex of a .mid) as a sequencer plays it into MIDI IN: one message at a time,
    // the next after the previous has gone out on the line and gap_ms has passed. The factory
    // files carry about 100 ms between messages; the firmware writes flash in those gaps.
    void send_sysex(const uint8_t* bytes, int count, int gap_ms = 100);
    int sysex_waiting() const;                           // messages not yet sent
    // The sysex of a .syx file, or of a Standard MIDI File's F0 events, as F0 ... F7 messages.
    // A file name as the system's file dialogs give it: UTF-16 on Windows, UTF-8 elsewhere.
#ifdef _WIN32
    using Path = std::wstring;
#else
    using Path = std::string;
#endif
    static std::string read_sysex(const Path& path, std::vector<uint8_t>& out);
    // Back to the factory memory: the stored flash is deleted and no longer written this session.
    void forget_flash();
    // A copy of the Master's flash as the firmware last wrote it: count bytes from offset (0 to
    // 1 MB). Read while the machine runs, so a write in progress may show half done; read again.
    bool read_flash(uint32_t offset, uint8_t* out, size_t count) const;
    // MIDI OUT's system exclusive since the last take, as F0 ... F7 messages: a bulk dump from
    // SYSTEM, BULK DUMP lands here. With take, the bytes move into it and the store empties.
    size_t sysex_sent(std::vector<uint8_t>* take = nullptr);
    void set_pot(int channel, int mux, int value);       // ADC channel 0-7, mux 0-7, value 0-255
    void key(int bar, int bit, bool down);               // button bar 0-11, BUT bit 0-7; bar 16, 17: Arpeggio, Phrase tap tempo
    void turn(int detents);                              // data encoder
    // The unit's own setting for incoming MIDI clock, made as a user makes it: SYSTEM, 3 (MIDI SYNC), F4
    // (RX CLOCK), the dial down to OFF and, to follow, up five steps to 1X, for ARPEGGIO and for PHRASE
    // REC., then PROGRAM to leave. It takes about seven seconds and shows on the display meanwhile.
    void follow_clock(bool follow);

    // The whole machine as it stands between two run() calls, for a host's project: both CPUs with their
    // memory, the five DSPs with theirs, the display, the bytes under way between them. Not the flash:
    // the stored programs stay the unit's own (set_flash_file). load_state takes a snapshot made by
    // the same build with the same firmware, into a machine at any point, a new one included, and
    // returns false, with nothing changed, for anything else. Both are for the thread that calls run().
    void save_state(std::vector<uint8_t>& out);
    // A snapshot expects the flash the firmware has formatted at its first start: true once that is so,
    // from the stored file or after the start-up. Before that, let the machine start and load then.
    bool memory_ready() const;
    bool load_state(const uint8_t* bytes, size_t count);
    bool sounding_ready() const;                         // the Slave has reported in
    // The program in use, 0 to 127 for bank A and 128 to 255 for bank B, as the firmware keeps it at
    // EC110A, whether it was called up by MIDI, the dial or the keypad; -1 until the machine has started. The second is the
    // same for a snapshot that no machine has loaded yet, -1 for anything else.
    int program() const;
    void call_program(int program);                      // calls one up: a program change, with its bank
    static int program_in_state(const uint8_t* bytes, size_t count);
    static bool is_state(const uint8_t* bytes, size_t count);  // a snapshot of this engine, whatever its layout or firmware
    // 240 x 64, one bit per pixel, 30 bytes a row. False until the Master has set up the LCD.
    bool lcd(uint8_t* bitmap) const;
    // The 16 LED latch bytes the Master last wrote (CS2, 68FF80-8F).
    void leds(uint8_t* latches) const;

private:
    struct Impl;
    Impl* impl;
};
