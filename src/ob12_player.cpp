// Standalone OB-12: the panel in a window, sound on the default device, notes from the MIDI inputs.
// usage: ob12_player [MIDI input number]. Without a number every MIDI input is heard. OB12_ROM names
// the ROM folder, default "rom" beside the program, else "rom" in the current folder, else %LOCALAPPDATA%/OB12/rom.
// A window program without a console; started from one with its output redirected, it still prints.
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>
#include "live_io.h"
#include "ob12_engine.h"
#include "host_clock.h"
#include "panel_view.h"
#pragma comment(lib, "ole32.lib")
#pragma comment(linker, "/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup")

static PanelView* view = nullptr;
static float art_aspect = 3.75f;

static LRESULT CALLBACK frame_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_SIZE:
        if (view) view->resize(LOWORD(lparam), HIWORD(lparam));
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

int main(int argc, char** argv) {
    SetProcessDPIAware();
    // The panel loads its skin images through WIC. COM is held here from first to last: the sound device
    // opens and closes it on its own, and images released after that crashed.
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const char* rom_env = getenv("OB12_ROM");
    std::string rom = rom_env ? rom_env : "rom";
    if (!rom_env) {  // beside the program first: the panel looks for its skin folder beside the rom folder
        char path[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, path, MAX_PATH);
        std::string here = path;
        here = here.substr(0, here.find_last_of("\\/"));
        if (GetFileAttributesA((here + "\\rom\\12cpu152-CPU-v1.52-FINAL.bin").c_str()) != INVALID_FILE_ATTRIBUTES) rom = here + "\\rom";
        else if (GetFileAttributesA("rom\\12cpu152-CPU-v1.52-FINAL.bin") == INVALID_FILE_ATTRIBUTES)
            if (const char* base = getenv("LOCALAPPDATA")) rom = std::string(base) + "\\OB12\\rom";  // the plug-ins' shared copy
    }
    if (GetFileAttributesA((rom + "\\12cpu152-CPU-v1.52-FINAL.bin").c_str()) == INVALID_FILE_ATTRIBUTES) {
        MessageBoxA(nullptr, ("The firmware was not found.\n\nPut the rom folder here and start the program again:\n" + rom).c_str(), "OB-12", MB_OK | MB_ICONERROR);
        return 1;
    }
    Engine engine(rom);
    // The unit's memory, the one the plug-ins use: %LOCALAPPDATA%\OB12\flash.bin.
    if (const char* base = getenv("LOCALAPPDATA")) {
        std::string folder = std::string(base) + "\\OB12";
        CreateDirectoryA(folder.c_str(), nullptr);
        engine.set_flash_file(folder + "\\flash.bin");
    }
    view = new PanelView(engine, rom + "/panel.ob12p");
    art_aspect = view->aspect();

    if (!live_audio_open(6, 480, getenv("OB12_LIVE_SILENT") != nullptr)) {
        puts("no sound device");
        MessageBoxA(nullptr, "No sound device could be opened.", "OB-12", MB_OK | MB_ICONERROR);
        return 1;
    }
    bool midi = false;
    for (int d = 0; d < live_midi_devices(); d++) printf("MIDI in %d: %s\n", d, live_midi_name(d));
    if (argc > 1) midi = live_midi_open(atoi(argv[1]));
    else for (int d = 0; d < live_midi_devices(); d++) midi = live_midi_open(d) || midi;

    std::atomic<bool> stop{false};
    std::thread audio([&]() {
        std::vector<int32_t> frames(480 * 2);
        std::vector<int16_t> block(480 * 2);
        uint8_t bytes[64];
        HostClock clock;
        while (!stop) {
            if (midi) {
                int n = live_midi_read(bytes, sizeof bytes);
                engine.all_channels(PanelView::all_channels());  // a setting of the preferences page
                if (n) engine.midi(bytes, n);
            }
            clock.run(engine, frames.data(), 480, PanelView::host_clock(), 0);
            for (int i = 0; i < 960; i++) block[i] = (int16_t)(frames[i] >> 8);
            if (engine.sounding_ready()) live_audio_write(block.data());
        }
    });

    WNDCLASSW wc = {};
    wc.lpfnWndProc = frame_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));  // src/ob12_player.rc
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"OB12Player";
    RegisterClassW(&wc);
    int width = 1500, height = (int)(width / art_aspect);
    RECT rc = {0, 0, width, height};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND frame = CreateWindowW(L"OB12Player", L"OB-12", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr, wc.hInstance, nullptr);
    view->attach(frame);
    view->on_width_request([frame](int w) {
        art_aspect = view->aspect();  // the keyboard section and the preferences page change the shape
        RECT r = {0, 0, w, (int)(w / art_aspect)};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowPos(frame, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    });
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    stop = true;
    audio.join();
    printf("buffers %ld, underruns %ld\n", live_audio_buffers_sent(), live_audio_underruns());
    live_midi_close();
    live_audio_close();
    delete view;
    CoUninitialize();
    return 0;
}
