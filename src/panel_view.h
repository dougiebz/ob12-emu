// The front panel as a child window, drawn by Direct2D. Shared by the player and the VST3 editor.
#pragma once
#include <functional>
#include <string>

class Engine;

class PanelView {
public:
    PanelView(Engine& engine, const std::string& art_file);
    ~PanelView();
    bool attach(void* parent_hwnd);
    void detach();
    void resize(int width, int height);
    float aspect() const;  // width over height of the art
    int extra_height() const;  // what the view adds under the art at any size: 0, or the macOS panel's bar
    // The right click menu offers sizes; the owner resizes the window and calls resize().
    void on_clock(std::function<void()> tick);  // called at the panel's own clock while it is open, on the window's thread
    void on_width_request(std::function<void(int width)> request);
    static constexpr int base_width = 1500;  // the 100% size
    // Output gain, 0 to +24 dB in whole dB, after the analog stage at the very end of the chain. A user
    // setting (%LOCALAPPDATA%\OB12\output_gain.txt), set from the panel menu, read by the plug-in.
    static int output_gain_db();
    static float output_gain();  // as a factor
    // Follow the host's tempo: a user setting (host_clock.txt, off as it comes), set on the preferences
    // page. On: the plug-in sends the tempo as MIDI clock, and the page sets the unit to follow it.
    static bool host_clock();
    // Every MIDI channel plays the unit: a user setting (all_channels.txt, on as it comes), set on the
    // preferences page. On: the plug-in puts notes and controllers of any channel on channel 1.
    static bool all_channels();

private:
    struct Impl;
    Impl* impl;
};
