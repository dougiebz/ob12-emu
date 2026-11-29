// OB-12 as a standalone macOS app: the same machine and panel as the Audio Unit, with Core Audio
// output and Core MIDI input. The Mac counterpart of ob12_player.exe.
//
// Audio: the default output (or one chosen in Audio/MIDI Settings), float stereo at the device's
// own rate; the machine's 48 kHz is resampled as in the AU. MIDI: every source by default, or one.
// An output limiter (title bar button, Audio menu, Cmd+L) keeps loud programs under full scale.
// Settings live with the rest of the user data, in ~/Library/Application Support/OB12/standalone.txt.
#import <AppKit/AppKit.h>
#import <AudioToolbox/AudioToolbox.h>
#import <CoreAudio/CoreAudio.h>
#import <CoreMIDI/CoreMIDI.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "ob12_instrument.h"

#ifndef OB12_PANEL_CLASS
#define OB12_PANEL_CLASS OB12_PanelView_0A00
#endif

@interface OB12_PANEL_CLASS : NSView
- (instancetype)initWithMachine:(ob12mac::MachineRef)machine;
- (void)turnDial:(int)detents;
@end

namespace {

using ob12mac::Instrument;

// ---------------------------------------------------------------- settings

struct Settings {
    std::string output;    // device UID; empty: the system's default output
    std::string midi = "all";  // "all", or a source's unique ID
    int buffer = 256;      // frames
    bool limiter = true;   // the output limiter, on unless turned off

    static std::string file() { return ob12mac::support_folder(true) + "/standalone.txt"; }
    void load() {
        std::ifstream f(file());
        std::string line;
        while (std::getline(f, line)) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "output") output = v;
            else if (k == "midi") midi = v.empty() ? "all" : v;
            else if (k == "buffer") buffer = std::clamp(atoi(v.c_str()), 32, 2048);
            else if (k == "limiter") limiter = v != "0";
        }
    }
    void save() const {
        std::ofstream f(file());
        f << "output=" << output << "\nmidi=" << midi << "\nbuffer=" << buffer << "\nlimiter=" << (limiter ? 1 : 0) << "\n";
    }
};

// ---------------------------------------------------------------- Core Audio helpers

AudioObjectPropertyAddress address(AudioObjectPropertySelector selector, AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, 0 /* main element */};
}

AudioDeviceID default_output() {
    AudioDeviceID id = 0;
    UInt32 size = sizeof id;
    auto a = address(kAudioHardwarePropertyDefaultOutputDevice);
    AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, &id);
    return id;
}

std::string cf_string(CFStringRef s) {
    if (!s) return "";
    char buffer[512];
    if (!CFStringGetCString(s, buffer, sizeof buffer, kCFStringEncodingUTF8)) return "";
    return buffer;
}

std::string device_string(AudioDeviceID id, AudioObjectPropertySelector selector) {
    CFStringRef s = nullptr;
    UInt32 size = sizeof s;
    auto a = address(selector);
    if (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, &s) != noErr || !s) return "";
    std::string out = cf_string(s);
    CFRelease(s);
    return out;
}

int output_channels(AudioDeviceID id) {
    auto a = address(kAudioDevicePropertyStreamConfiguration, kAudioDevicePropertyScopeOutput);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(id, &a, 0, nullptr, &size) != noErr || !size) return 0;
    std::vector<uint8_t> raw(size);
    AudioBufferList* list = (AudioBufferList*)raw.data();
    if (AudioObjectGetPropertyData(id, &a, 0, nullptr, &size, list) != noErr) return 0;
    int channels = 0;
    for (UInt32 i = 0; i < list->mNumberBuffers; i++) channels += list->mBuffers[i].mNumberChannels;
    return channels;
}

struct Device {
    AudioDeviceID id;
    std::string uid, name;
};

std::vector<Device> output_devices() {
    std::vector<Device> out;
    auto a = address(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &a, 0, nullptr, &size) != noErr) return out;
    std::vector<AudioDeviceID> ids(size / sizeof(AudioDeviceID));
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &a, 0, nullptr, &size, ids.data()) != noErr) return out;
    for (AudioDeviceID id : ids)
        if (output_channels(id) > 0)
            out.push_back({id, device_string(id, kAudioDevicePropertyDeviceUID), device_string(id, kAudioObjectPropertyName)});
    return out;
}

AudioDeviceID device_for(const std::string& uid) {
    if (!uid.empty())
        for (const Device& d : output_devices())
            if (d.uid == uid) return d.id;
    return default_output();
}

// ---------------------------------------------------------------- the output limiter

// The OB-12's programs come out at very different levels, some well over full scale. A look-ahead
// peak limiter, stereo-linked, keeps every sample at or under the ceiling: the gain applied to a
// sample is the average, over the look-ahead, of gains each no higher than that sample needs, so it
// never lets a peak through. Release about 120 ms. Latency: the look-ahead, about 1.5 ms.
struct Limiter {
    static constexpr int max_look = 512;
    static constexpr float ceiling = 0.98855f;  // -0.1 dBFS
    int look = 64;
    float release = 0.9998f;
    float dl[max_look] = {}, dr[max_look] = {};  // the delayed signal
    float need[max_look] = {};                   // the gain each recent sample needs
    float smooth[max_look] = {};                 // the released envelope, for the average
    double sum = 0;
    float env = 1;
    int pos = 0;
    std::atomic<float> reduction{1};             // the lowest gain of the last block, for the button

    void reset(double rate) {
        look = std::clamp((int)lround(rate * 0.0015), 16, max_look);
        release = (float)exp(-1.0 / (0.12 * rate));
        for (int i = 0; i < max_look; i++) { dl[i] = dr[i] = 0; need[i] = 1; smooth[i] = 1; }
        sum = look;
        env = 1;
        pos = 0;
    }

    void run(float* l, float* r, int n) {
        float lowest = 1;
        for (int i = 0; i < n; i++) {
            float a = l[i], b = r ? r[i] : a;
            float peak = std::max(fabsf(a), fabsf(b));
            float g = peak > ceiling ? ceiling / peak : 1.f;
            need[pos] = g;
            float hold = 1;  // the least gain needed over the look-ahead
            for (int k = 0; k < look; k++) hold = std::min(hold, need[k]);
            env = hold < env ? hold : hold - (hold - env) * release;
            sum += env - smooth[pos];
            smooth[pos] = env;
            int out = (pos + 1) % look;  // the oldest sample: look - 1 behind
            dl[pos] = a;
            dr[pos] = b;
            float gain = std::min(1.f, (float)(sum / look));
            l[i] = dl[out] * gain;
            if (r) r[i] = dr[out] * gain;
            lowest = std::min(lowest, gain);
            pos = out;
        }
        reduction.store(lowest, std::memory_order_relaxed);
    }
};

// ---------------------------------------------------------------- audio out

struct Audio {
    AudioUnit unit = nullptr;
    AudioDeviceID device = 0;
    std::atomic<Instrument*> live{nullptr};
    std::atomic<bool> limit{true};
    Limiter limiter;
    double rate = 48000;
    std::string status;

    static OSStatus render(void* ref, AudioUnitRenderActionFlags*, const AudioTimeStamp*, UInt32, UInt32 frames, AudioBufferList* io) {
        Audio* a = (Audio*)ref;
        float* l = io->mNumberBuffers > 0 ? (float*)io->mBuffers[0].mData : nullptr;
        float* r = io->mNumberBuffers > 1 ? (float*)io->mBuffers[1].mData : nullptr;
        if (!l) return noErr;
        Instrument* inst = a->live.load(std::memory_order_acquire);
        if (!inst || !inst->engine) {
            memset(l, 0, frames * sizeof(float));
            if (r) memset(r, 0, frames * sizeof(float));
            return noErr;
        }
        inst->render(l, r, (int)frames, false);
        if (a->limit.load(std::memory_order_relaxed)) a->limiter.run(l, r, (int)frames);
        else a->limiter.reduction.store(1, std::memory_order_relaxed);
        return noErr;
    }

    void stop() {
        if (!unit) return;
        AudioOutputUnitStop(unit);
        AudioUnitUninitialize(unit);
        AudioComponentInstanceDispose(unit);
        unit = nullptr;
    }

    bool start(Instrument* inst, const Settings& settings) {
        stop();
        live.store(inst, std::memory_order_release);
        AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_HALOutput, kAudioUnitManufacturer_Apple, 0, 0};
        AudioComponent c = AudioComponentFindNext(nullptr, &d);
        if (!c || AudioComponentInstanceNew(c, &unit) != noErr) { unit = nullptr; status = "no audio output unit"; return false; }
        device = device_for(settings.output);
        AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &device, sizeof device);
        UInt32 frames = (UInt32)settings.buffer;
        auto buf = address(kAudioDevicePropertyBufferFrameSize);
        AudioObjectSetPropertyData(device, &buf, 0, nullptr, sizeof frames, &frames);

        AudioStreamBasicDescription hw = {};
        UInt32 size = sizeof hw;
        AudioUnitGetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 0, &hw, &size);
        rate = hw.mSampleRate;
        if (rate < 8000) {
            Float64 nominal = 48000;
            UInt32 ns = sizeof nominal;
            auto nr = address(kAudioDevicePropertyNominalSampleRate);
            AudioObjectGetPropertyData(device, &nr, 0, nullptr, &ns, &nominal);
            rate = nominal > 8000 ? nominal : 48000;
        }
        AudioStreamBasicDescription f = {};
        f.mSampleRate = rate;
        f.mFormatID = kAudioFormatLinearPCM;
        f.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked | kAudioFormatFlagIsNonInterleaved;
        f.mBytesPerPacket = 4;
        f.mFramesPerPacket = 1;
        f.mBytesPerFrame = 4;
        f.mChannelsPerFrame = 2;
        f.mBitsPerChannel = 32;
        AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f);
        AURenderCallbackStruct cb = {render, this};
        AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb);
        if (inst) inst->step = 48000.0 / rate;
        limiter.reset(rate);
        limit.store(settings.limiter);
        if (AudioUnitInitialize(unit) != noErr || AudioOutputUnitStart(unit) != noErr) {
            status = "the audio output did not start";
            AudioComponentInstanceDispose(unit);
            unit = nullptr;
            return false;
        }
        UInt32 actual = 0;
        size = sizeof actual;
        AudioObjectGetPropertyData(device, &buf, 0, nullptr, &size, &actual);
        status = device_string(device, kAudioObjectPropertyName) + ", " + std::to_string((int)rate) + " Hz, " +
                 std::to_string(actual) + " frames";
        return true;
    }
};

// ---------------------------------------------------------------- MIDI in

struct Source {
    MIDIEndpointRef ref;
    std::string id, name;
};

std::vector<Source> midi_sources() {
    std::vector<Source> out;
    ItemCount n = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < n; i++) {
        MIDIEndpointRef e = MIDIGetSource(i);
        if (!e) continue;
        SInt32 uid = 0;
        MIDIObjectGetIntegerProperty(e, kMIDIPropertyUniqueID, &uid);
        CFStringRef name = nullptr;
        MIDIObjectGetStringProperty(e, kMIDIPropertyDisplayName, &name);
        out.push_back({e, std::to_string(uid), name ? cf_string(name) : "MIDI source"});
        if (name) CFRelease(name);
    }
    return out;
}

struct Midi {
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;
    std::vector<MIDIEndpointRef> connected;
    std::atomic<Engine*> engine{nullptr};

    bool open(void (^changed)(void)) {
        if (MIDIClientCreateWithBlock(CFSTR("OB-12"), &client, ^(const MIDINotification* note) {
                if (note->messageID == kMIDIMsgSetupChanged) dispatch_async(dispatch_get_main_queue(), changed);
            }) != noErr)
            return false;
        Midi* me = this;
        // Every byte as it came, to the Master's MIDI IN: running status and sysex split across
        // packets arrive as the unit would receive them on the wire.
        return MIDIInputPortCreateWithBlock(client, CFSTR("OB-12 in"), &port, ^(const MIDIPacketList* list, void*) {
                   Engine* e = me->engine.load(std::memory_order_acquire);
                   if (!e) return;
                   const MIDIPacket* p = &list->packet[0];
                   for (UInt32 i = 0; i < list->numPackets; i++) {
                       if (p->length) e->midi(p->data, p->length);
                       p = MIDIPacketNext(p);
                   }
               }) == noErr;
    }

    void connect(const std::string& which) {
        for (MIDIEndpointRef e : connected) MIDIPortDisconnectSource(port, e);
        connected.clear();
        if (!port) return;
        for (const Source& s : midi_sources())
            if (which == "all" || which == s.id)
                if (MIDIPortConnectSource(port, s.ref, nullptr) == noErr) connected.push_back(s.ref);
    }

    void close() {
        engine.store(nullptr);
        if (port) MIDIPortDispose(port);
        if (client) MIDIClientDispose(client);
        port = 0;
        client = 0;
        connected.clear();
    }
};

}  // namespace

// ---------------------------------------------------------------- the app

@interface OB12AppDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation OB12AppDelegate {
    std::shared_ptr<Instrument> _instrument;
    Audio _audio;
    Midi _midi;
    Settings _settings;
    NSWindow* _window;
    OB12_PANEL_CLASS* _panel;
    NSWindow* _settingsWindow;
    NSPopUpButton* _outputPick;
    NSPopUpButton* _midiPick;
    NSPopUpButton* _bufferPick;
    NSTextField* _statusLine;
    NSButton* _limiterButton;
    NSMenuItem* _limiterItem;
    NSTimer* _meterTimer;
    id<NSObject> _activity;
}

- (void)applicationDidFinishLaunching:(NSNotification*)note {
    [self buildMenu];
    _settings.load();

    auto inst = std::make_shared<Instrument>();
    if (!inst->start()) {
        NSAlert* alert = [[NSAlert alloc] init];
        alert.messageText = @"OB-12: firmware not found";
        alert.informativeText = @"Put the \"rom\" folder of the official OB-12 release in\n~/Library/Application Support/OB12/rom\nand open the app again.";
        [alert runModal];
        [NSApp terminate:nil];
        return;
    }
    _instrument = inst;
    // An instrument that must not be slowed down when it is in the background.
    _activity = [NSProcessInfo.processInfo beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                                                             reason:@"OB-12 is playing"];

    [self startAudio];
    __weak OB12AppDelegate* weak = self;
    _midi.engine.store(_instrument->engine.get());
    if (_midi.open(^{ [weak midiSetupChanged]; })) _midi.connect(_settings.midi);
    [self listenToAudioDevices];

    [NSApp activateIgnoringOtherApps:YES];
    ob12mac::MachineRef machine;
    machine.keep = _instrument;
    machine.engine = _instrument->engine.get();
    _panel = [[OB12_PANEL_CLASS alloc] initWithMachine:machine];
    NSSize size = _panel.frame.size;
    _window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, size.width, size.height)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.title = @"OB-12";
    _window.releasedWhenClosed = NO;
    _window.delegate = self;
    _window.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _window.backgroundColor = NSColor.blackColor;
    NSView* holder = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, size.width, size.height)];
    [holder addSubview:_panel];
    _window.contentView = holder;
    // The panel's own size menu resizes the panel: the window follows.
    _panel.postsFrameChangedNotifications = YES;
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(panelResized:)
                                               name:NSViewFrameDidChangeNotification object:_panel];
    [_window center];
    _window.frameAutosaveName = @"OB-12 panel";  // the window opens where it was left...
    [_window setContentSize:size];                 // ...at the panel's own size
    [_panel setFrameOrigin:NSZeroPoint];
    [self addLimiterButton];
    [_window makeKeyAndOrderFront:nil];
}

// ---------------------------------------------------------------- the limiter's button

// In the title bar, on the right: on or off, and while on, how much it takes off.
- (void)addLimiterButton {
    _limiterButton = [NSButton buttonWithTitle:@"Limiter" target:self action:@selector(toggleLimiter:)];
    [_limiterButton setButtonType:NSButtonTypePushOnPushOff];
    _limiterButton.bezelStyle = NSBezelStyleRounded;
    _limiterButton.controlSize = NSControlSizeSmall;
    _limiterButton.font = [NSFont monospacedDigitSystemFontOfSize:[NSFont systemFontSizeForControlSize:NSControlSizeSmall] weight:NSFontWeightRegular];
    _limiterButton.toolTip = @"Output limiter: no sample above -0.1 dBFS, whatever the program's level.";
    [_limiterButton setFrameSize:NSMakeSize(150, 22)];
    NSView* holder = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 162, 28)];
    [_limiterButton setFrameOrigin:NSMakePoint(4, 3)];
    [holder addSubview:_limiterButton];
    NSTitlebarAccessoryViewController* accessory = [[NSTitlebarAccessoryViewController alloc] init];
    accessory.view = holder;
    accessory.layoutAttribute = NSLayoutAttributeRight;
    [_window addTitlebarAccessoryViewController:accessory];
    [self showLimiter];
    __weak OB12AppDelegate* weak = self;
    _meterTimer = [NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer*) { [weak showLimiter]; }];
}

- (void)showLimiter {
    BOOL on = _settings.limiter;
    _limiterButton.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    _limiterItem.state = _limiterButton.state;
    NSString* title = @"Limiter off";
    if (on) {
        float g = _audio.limiter.reduction.load(std::memory_order_relaxed);
        float db = 20.f * log10f(std::max(g, 1e-6f));
        title = db < -0.05f ? [NSString stringWithFormat:@"Limiter  %.1f dB", db] : @"Limiter on";
    }
    if (![_limiterButton.title isEqualToString:title]) _limiterButton.title = title;
}

// One step of the data dial: on the PLAY PROGRAM page, the program before or after.
- (void)previousProgram:(id)sender { [_panel turnDial:-1]; }
- (void)nextProgram:(id)sender { [_panel turnDial:1]; }

- (void)toggleLimiter:(id)sender {
    _settings.limiter = !_settings.limiter;
    _settings.save();
    _audio.limit.store(_settings.limiter);
    [self showLimiter];
}

- (void)panelResized:(NSNotification*)note {
    NSSize size = _panel.frame.size;
    if (NSEqualSizes(_window.contentView.frame.size, size)) return;
    NSRect frame = [_window frameRectForContentRect:NSMakeRect(0, 0, size.width, size.height)];
    NSRect old = _window.frame;
    frame.origin = NSMakePoint(old.origin.x, NSMaxY(old) - frame.size.height);  // keep the top left corner
    [_window setFrame:frame display:YES];
    [_panel setFrameOrigin:NSZeroPoint];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)app { return YES; }

- (void)windowWillClose:(NSNotification*)note {
    if (note.object == _window) [NSApp terminate:nil];
}

- (void)applicationWillTerminate:(NSNotification*)note {
    [_meterTimer invalidate];
    _audio.stop();
    _audio.live.store(nullptr);
    _midi.close();
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [_panel removeFromSuperview];  // the panel and its LCD window let go of the machine
    _panel = nil;
    _instrument.reset();           // the feeding thread stops, the machine writes its flash
    if (_activity) [NSProcessInfo.processInfo endActivity:_activity];
}

// ---------------------------------------------------------------- audio and MIDI

- (void)startAudio {
    if (!_instrument) return;
    if (!_audio.start(_instrument.get(), _settings)) NSLog(@"OB-12: %s", _audio.status.c_str());
    [self showStatus];
}

- (void)listenToAudioDevices {
    __weak OB12AppDelegate* weak = self;
    AudioObjectPropertyListenerBlock again = ^(UInt32, const AudioObjectPropertyAddress*) { [weak audioDevicesChanged]; };
    auto def = address(kAudioHardwarePropertyDefaultOutputDevice);
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &def, dispatch_get_main_queue(), again);
    auto list = address(kAudioHardwarePropertyDevices);
    AudioObjectAddPropertyListenerBlock(kAudioObjectSystemObject, &list, dispatch_get_main_queue(), again);
    [self watchRate];
}

// The device's rate changed (Audio MIDI Setup, another app): start again at the new rate.
- (void)watchRate {
    static AudioDeviceID watched = 0;
    static AudioObjectPropertyListenerBlock block = nil;
    auto rate = address(kAudioDevicePropertyNominalSampleRate);
    if (watched && block) AudioObjectRemovePropertyListenerBlock(watched, &rate, dispatch_get_main_queue(), block);
    __weak OB12AppDelegate* weak = self;
    block = ^(UInt32, const AudioObjectPropertyAddress*) { [weak audioDevicesChanged]; };
    watched = _audio.device;
    if (watched) AudioObjectAddPropertyListenerBlock(watched, &rate, dispatch_get_main_queue(), block);
}

- (void)audioDevicesChanged {
    if (!_instrument) return;
    AudioDeviceID wanted = device_for(_settings.output);
    Float64 nominal = 0;
    UInt32 size = sizeof nominal;
    auto r = address(kAudioDevicePropertyNominalSampleRate);
    AudioObjectGetPropertyData(wanted, &r, 0, nullptr, &size, &nominal);
    if (wanted == _audio.device && _audio.unit && (nominal <= 0 || nominal == _audio.rate)) return;
    [self startAudio];
    [self watchRate];
    [self fillSettings];
}

- (void)midiSetupChanged {
    _midi.connect(_settings.midi);
    [self fillSettings];
}

// ---------------------------------------------------------------- menus

- (void)buildMenu {
    NSMenu* bar = [[NSMenu alloc] init];
    NSMenuItem* appItem = [[NSMenuItem alloc] init];
    [bar addItem:appItem];
    NSMenu* app = [[NSMenu alloc] initWithTitle:@"OB-12"];
    [app addItemWithTitle:@"About OB-12" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    NSMenuItem* settings = [app addItemWithTitle:@"Audio/MIDI Settings…" action:@selector(showSettings:) keyEquivalent:@","];
    settings.target = self;
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Hide OB-12" action:@selector(hide:) keyEquivalent:@"h"];
    NSMenuItem* others = [app addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"];
    others.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagOption;
    [app addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:@"Quit OB-12" action:@selector(terminate:) keyEquivalent:@"q"];
    appItem.submenu = app;

    NSMenuItem* audioItem = [[NSMenuItem alloc] init];
    [bar addItem:audioItem];
    NSMenu* audio = [[NSMenu alloc] initWithTitle:@"Audio"];
    _limiterItem = [audio addItemWithTitle:@"Limiter at -0.1 dBFS" action:@selector(toggleLimiter:) keyEquivalent:@"l"];
    _limiterItem.target = self;
    audioItem.submenu = audio;

    NSMenuItem* programItem = [[NSMenuItem alloc] init];
    [bar addItem:programItem];
    NSMenu* program = [[NSMenu alloc] initWithTitle:@"Program"];
    unichar left = NSLeftArrowFunctionKey, right = NSRightArrowFunctionKey;
    NSMenuItem* previous = [program addItemWithTitle:@"Previous Program" action:@selector(previousProgram:)
                                       keyEquivalent:[NSString stringWithCharacters:&left length:1]];
    previous.target = self;
    NSMenuItem* next = [program addItemWithTitle:@"Next Program" action:@selector(nextProgram:)
                                   keyEquivalent:[NSString stringWithCharacters:&right length:1]];
    next.target = self;
    programItem.submenu = program;

    NSMenuItem* windowItem = [[NSMenuItem alloc] init];
    [bar addItem:windowItem];
    NSMenu* window = [[NSMenu alloc] initWithTitle:@"Window"];
    [window addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [window addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    windowItem.submenu = window;
    NSApp.windowsMenu = window;
    NSApp.mainMenu = bar;
}

// ---------------------------------------------------------------- Audio/MIDI settings

- (NSPopUpButton*)pickAt:(CGFloat)y label:(NSString*)label in:(NSView*)view action:(SEL)action {
    NSTextField* text = [NSTextField labelWithString:label];
    text.alignment = NSTextAlignmentRight;
    text.frame = NSMakeRect(16, y + 3, 110, 18);
    [view addSubview:text];
    NSPopUpButton* pick = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(132, y, 330, 26) pullsDown:NO];
    pick.target = self;
    pick.action = action;
    [view addSubview:pick];
    return pick;
}

- (void)showSettings:(id)sender {
    if (!_settingsWindow) {
        _settingsWindow = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 176)
                                                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                                        backing:NSBackingStoreBuffered
                                                          defer:NO];
        _settingsWindow.title = @"Audio/MIDI Settings";
        _settingsWindow.releasedWhenClosed = NO;
        NSView* v = _settingsWindow.contentView;
        _outputPick = [self pickAt:130 label:@"Audio output" in:v action:@selector(outputPicked:)];
        _bufferPick = [self pickAt:94 label:@"Buffer" in:v action:@selector(bufferPicked:)];
        _midiPick = [self pickAt:58 label:@"MIDI input" in:v action:@selector(midiPicked:)];
        _statusLine = [NSTextField labelWithString:@""];
        _statusLine.frame = NSMakeRect(16, 18, 448, 18);
        _statusLine.textColor = NSColor.secondaryLabelColor;
        _statusLine.font = [NSFont systemFontOfSize:11];
        [v addSubview:_statusLine];
        [_settingsWindow center];
    }
    [self fillSettings];
    [_settingsWindow makeKeyAndOrderFront:nil];
}

- (void)fillSettings {
    if (!_settingsWindow) return;
    [_outputPick removeAllItems];
    [_outputPick addItemWithTitle:@"System default"];
    _outputPick.lastItem.representedObject = @"";
    for (const Device& d : output_devices()) {
        [_outputPick addItemWithTitle:[NSString stringWithUTF8String:d.name.c_str()]];
        _outputPick.lastItem.representedObject = [NSString stringWithUTF8String:d.uid.c_str()];
    }
    for (NSMenuItem* item in _outputPick.itemArray)
        if ([item.representedObject isEqualToString:[NSString stringWithUTF8String:_settings.output.c_str()]]) [_outputPick selectItem:item];

    [_bufferPick removeAllItems];
    for (int n : {64, 128, 256, 512, 1024}) {
        [_bufferPick addItemWithTitle:[NSString stringWithFormat:@"%d frames", n]];
        _bufferPick.lastItem.tag = n;
    }
    [_bufferPick selectItemWithTag:_settings.buffer];

    [_midiPick removeAllItems];
    [_midiPick addItemWithTitle:@"All MIDI inputs"];
    _midiPick.lastItem.representedObject = @"all";
    for (const Source& s : midi_sources()) {
        [_midiPick addItemWithTitle:[NSString stringWithUTF8String:s.name.c_str()]];
        _midiPick.lastItem.representedObject = [NSString stringWithUTF8String:s.id.c_str()];
    }
    for (NSMenuItem* item in _midiPick.itemArray)
        if ([item.representedObject isEqualToString:[NSString stringWithUTF8String:_settings.midi.c_str()]]) [_midiPick selectItem:item];
    [self showStatus];
}

- (void)showStatus {
    if (_statusLine) _statusLine.stringValue = [NSString stringWithUTF8String:_audio.status.c_str()];
}

- (void)outputPicked:(NSPopUpButton*)pick {
    _settings.output = [(NSString*)pick.selectedItem.representedObject UTF8String] ?: "";
    _settings.save();
    [self startAudio];
    [self watchRate];
}

- (void)bufferPicked:(NSPopUpButton*)pick {
    _settings.buffer = (int)pick.selectedItem.tag;
    _settings.save();
    [self startAudio];
}

- (void)midiPicked:(NSPopUpButton*)pick {
    _settings.midi = [(NSString*)pick.selectedItem.representedObject UTF8String] ?: "all";
    _settings.save();
    _midi.connect(_settings.midi);
}

@end

int main(int argc, const char* argv[]) {
    @autoreleasepool {
        NSApplication* app = NSApplication.sharedApplication;
        app.activationPolicy = NSApplicationActivationPolicyRegular;
        OB12AppDelegate* delegate = [[OB12AppDelegate alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}

// The AU's view factory, linked in with the panel, asks the plug-in for its machine; the app hands
// the panel its machine directly.
namespace ob12mac {
bool acquire(void*, MachineRef&) { return false; }
}
