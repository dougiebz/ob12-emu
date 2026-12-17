// The tempo for the unit as MIDI clock, 24 ticks to a quarter note, with "follow host tempo" on the
// preferences page (PanelView::host_clock). The unit then has its RX CLOCK page on 1X and its arpeggiator
// and phrases stand still without a clock: one note, then silence. So the clock never stops while that is
// set: at the host's tempo, else at the last one it gave, and at 120 where there has been none (the
// players, or a host that gives no tempo).
#pragma once
#include "ob12_engine.h"

struct HostClock {
    double phase = 0;
    float tempo = 120;
    // Runs the machine for the block, frames a multiple of 48: a millisecond at a time, its own step for
    // taking input, so that the ticks reach it evenly. host: the host's tempo, 0 when it gives none.
    void run(Engine& engine, int32_t* block, int frames, bool follow, float host) {
        if (host > 0) tempo = host;
        if (!follow) { phase = 0; engine.run(block, frames); return; }
        for (int at = 0; at < frames; at += 48) {
            phase += 0.001 * tempo / 60 * 24;
            while (phase >= 1) { phase -= 1; const uint8_t tick = 0xf8; engine.midi(&tick, 1); }
            engine.run(block + at * 2, 48);
        }
    }
};
