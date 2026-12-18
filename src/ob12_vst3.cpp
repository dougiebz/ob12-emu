// OB-12 VST3 instrument: stereo out, MIDI in, the panel as editor. Written against pluginterfaces
// alone. One COM object is both component and, through a facet, edit controller.
// The engine runs on its own thread and fills a ring; process() only reads from the ring.
// Windows and macOS: the few system calls and the editor's window type differ, marked below.
#include "ob12_machine.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstunits.h"
#include "pluginterfaces/vst/vsttypes.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdarg>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

// VST3 hands controllers to a plug-in as parameters, found through IMidiMapping: ids 0..127 are
// CC 0..127, 128 channel pressure, 129 pitch bend. They are hidden from the host's parameter list.
const int midi_params = kCountCtrlNumber;  // 130
// One more parameter, shown: the unit's program, 256 steps with the programs' names. It is the root
// unit's program list, so a host with a preset menu for VST3 programs fills it from here, and any other
// host shows it as a parameter.
const ParamID program_param = 1000;
const ProgramListID program_list = 1;

const TUID class_id = INLINE_UID(0x0B120B12, 0x6F1C4A3E, 0x9D27C5A8, 0x12DA5F70);

void copy_ascii(String128 out, const char* in) {
    int i = 0;
    for (; in[i] && i < 127; i++) out[i] = (TChar)in[i];
    out[i] = 0;
}

#ifdef _WIN32
const FIDString editor_window = kPlatformTypeHWND;
#else
const FIDString editor_window = kPlatformTypeNSView;
#endif

class Plugin;
static FILE* midi_log();
// Diagnostic: the plug-in and editor life cycle, into the same opt-in log.
static void trace(const char* format, ...) {
    FILE* f = midi_log();
    if (!f) return;
    va_list args;
    va_start(args, format);
    vfprintf(f, format, args);
    va_end(args);
    fputc(10, f);
    fflush(f);
}

// Diagnostic: what the host sends, the first 2000 lines, in midi_log.txt in the user folder
// (%LOCALAPPDATA%\OB12). Written only when that folder holds a file named midi_log.on.
static FILE* midi_log() {
    static std::mutex lock;
    std::lock_guard<std::mutex> hold(lock);
    static FILE* f = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        std::string folder = user_folder(false);
        if (!folder.empty() && file_exists(folder + sep + "midi_log.on"))
            f = fopen((folder + sep + "midi_log.txt").c_str(), "w");
    }
    static int lines = 0;
    // Past the limit the file stays open (another thread may hold it) but takes no more.
    if (f && ++lines > 20000) return nullptr;
    return f;
}

class Editor final : public IPlugView {
public:
    Editor(Plugin& owner, Engine& engine);
    ~Editor();
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (FUnknownPrivate::iidEqual(iid, FUnknown::iid) || FUnknownPrivate::iidEqual(iid, IPlugView::iid)) { addRef(); *obj = this; return kResultOk; }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { uint32 n = --refs; trace("editor %p release -> %u", this, n); if (!n) delete this; return n; }
    tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override { return !strcmp(type, editor_window) ? kResultTrue : kResultFalse; }
    tresult PLUGIN_API attached(void* parent, FIDString) override { trace("editor %p attached parent %p", this, parent); return view.attach(parent) ? kResultOk : kResultFalse; }
    tresult PLUGIN_API removed() override { trace("editor %p removed", this); view.detach(); return kResultOk; }
    tresult PLUGIN_API onWheel(float) override { return kResultFalse; }
    tresult PLUGIN_API onKeyDown(char16, int16, int16) override { return kResultFalse; }
    tresult PLUGIN_API onKeyUp(char16, int16, int16) override { return kResultFalse; }
    tresult PLUGIN_API getSize(ViewRect* r) override { if (!r) return kInvalidArgument; *r = size; return kResultOk; }
    tresult PLUGIN_API onSize(ViewRect* r) override {
        if (!r) return kInvalidArgument;
        size = *r;
        view.resize(r->getWidth(), r->getHeight());
        save_editor_width(r->getWidth());
        return kResultOk;
    }
    tresult PLUGIN_API onFocus(TBool) override { return kResultOk; }
    tresult PLUGIN_API setFrame(IPlugFrame* f) override { frame = f; return kResultOk; }
    tresult PLUGIN_API canResize() override { return kResultTrue; }
    tresult PLUGIN_API checkSizeConstraint(ViewRect* r) override {
        if (!r) return kInvalidArgument;
        int w = std::max(min_editor_width, r->getWidth());
        r->right = r->left + w;
        r->bottom = r->top + (int)std::lround(w / view.aspect()) + view.extra_height();
        return kResultTrue;
    }

private:
    void request_width(int width) {
        ViewRect r{0, 0, width, (int)std::lround(width / view.aspect()) + view.extra_height()};
        if (!frame || frame->resizeView(this, &r) != kResultOk) return;
        if (size.getWidth() != width || size.getHeight() != r.getHeight()) onSize(&r);  // not every host calls back
    }

    std::atomic<uint32> refs{1};
    Plugin& owner;
    PanelView view;
    ViewRect size{0, 0, 1500, 400};
    IPlugFrame* frame = nullptr;
};

class Facet final : public IEditController, public IUnitInfo {
public:
    explicit Facet(Plugin& p) : plugin(p) {}
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override;
    uint32 PLUGIN_API addRef() override;
    uint32 PLUGIN_API release() override;
    tresult PLUGIN_API initialize(FUnknown*) override { return kResultOk; }
    tresult PLUGIN_API terminate() override { return kResultOk; }
    tresult PLUGIN_API setComponentState(IBStream*) override { return kResultOk; }  // the component has it: see getParamNormalized
    tresult PLUGIN_API setState(IBStream*) override { return kResultOk; }
    tresult PLUGIN_API getState(IBStream*) override { return kResultOk; }
    int32 PLUGIN_API getParameterCount() override { return midi_params + 1; }
    tresult PLUGIN_API getParameterInfo(int32 index, ParameterInfo& info) override {
        if (index < 0 || index > midi_params) return kInvalidArgument;
        info = {};
        if (index == midi_params) {
            info.id = program_param;
            copy_ascii(info.title, "Program");
            copy_ascii(info.shortTitle, "Program");
            info.stepCount = ob12programs::count - 1;
            info.unitId = kRootUnitId;
            info.flags = ParameterInfo::kCanAutomate | ParameterInfo::kIsList | ParameterInfo::kIsProgramChange;
            return kResultOk;
        }
        info.id = index;
        char name[32];
        if (index == kPitchBend) snprintf(name, sizeof name, "Pitch Bend");
        else if (index == kAfterTouch) snprintf(name, sizeof name, "Aftertouch");
        else snprintf(name, sizeof name, "MIDI CC %d", index);
        copy_ascii(info.title, name);
        copy_ascii(info.shortTitle, name);
        info.stepCount = index == kPitchBend ? 0 : 127;
        info.defaultNormalizedValue = index == kPitchBend ? 0.5 : 0;
        info.flags = ParameterInfo::kIsHidden;
        return kResultOk;
    }
    tresult PLUGIN_API getParamStringByValue(ParamID id, ParamValue v, String128 text) override {
        return id == program_param ? getProgramName(program_list, to_program(v), text) : kInvalidArgument;
    }
    // A program by its number, "A-001", or by its whole text.
    tresult PLUGIN_API getParamValueByString(ParamID id, TChar* text, ParamValue& v) override {
        if (id != program_param || !text) return kInvalidArgument;
        std::string asked;
        for (int i = 0; i < 127 && text[i]; i++) asked += (char)text[i];
        for (int i = 0; i < ob12programs::count; i++)
            if (asked.substr(0, 5) == ob12programs::number(i)) { v = from_program(i); return kResultOk; }
        return kResultFalse;
    }
    ParamValue PLUGIN_API normalizedParamToPlain(ParamID id, ParamValue v) override { return id == program_param ? to_program(v) : v; }
    ParamValue PLUGIN_API plainParamToNormalized(ParamID id, ParamValue v) override { return id == program_param ? from_program((int)v) : v; }
    ParamValue PLUGIN_API getParamNormalized(ParamID id) override {
        if (id == program_param) { follow_unit(); return from_program(chosen); }
        return id < (ParamID)midi_params ? values[id] : 0;
    }
    tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) override {
        if (id == program_param) { follow_unit(); chosen = to_program(v); }
        else if (id < (ParamID)midi_params) values[id] = v;
        return kResultOk;
    }
    tresult PLUGIN_API setComponentHandler(IComponentHandler* h) override {
        if (h) h->addRef();
        if (handler) handler->release();
        handler = h;
        return kResultOk;
    }

    static int to_program(ParamValue v) { return std::clamp((int)(v * ob12programs::count), 0, ob12programs::count - 1); }
    static ParamValue from_program(int program) { return std::clamp(program, 0, ob12programs::count - 1) / (ParamValue)(ob12programs::count - 1); }
    void unit_changed();  // at the open editor's clock: the host is told of a program called up or stored on the panel

    int32 PLUGIN_API getUnitCount() override { return 1; }
    tresult PLUGIN_API getUnitInfo(int32 index, UnitInfo& info) override {
        if (index) return kInvalidArgument;
        info = {};
        info.id = kRootUnitId;
        info.parentUnitId = kNoParentUnitId;
        copy_ascii(info.name, "OB-12");
        info.programListId = program_list;
        return kResultOk;
    }
    int32 PLUGIN_API getProgramListCount() override { return 1; }
    tresult PLUGIN_API getProgramListInfo(int32 index, ProgramListInfo& info) override {
        if (index) return kInvalidArgument;
        info = {};
        info.id = program_list;
        copy_ascii(info.name, "Programs");
        info.programCount = ob12programs::count;
        return kResultOk;
    }
    tresult PLUGIN_API getProgramName(ProgramListID list, int32 index, String128 name) override;
    tresult PLUGIN_API getProgramInfo(ProgramListID, int32, Steinberg::Vst::CString, String128) override { return kResultFalse; }
    tresult PLUGIN_API hasProgramPitchNames(ProgramListID, int32) override { return kResultFalse; }
    tresult PLUGIN_API getProgramPitchName(ProgramListID, int32, int16, String128) override { return kResultFalse; }
    UnitID PLUGIN_API getSelectedUnit() override { return kRootUnitId; }
    tresult PLUGIN_API selectUnit(UnitID unit) override { return unit == kRootUnitId ? kResultOk : kInvalidArgument; }
    tresult PLUGIN_API getUnitByBus(MediaType type, BusDirection dir, int32 bus, int32, UnitID& unit) override {
        if (bus || (type == kEvent) != (dir == kInput)) return kResultFalse;
        unit = kRootUnitId;
        return kResultTrue;
    }
    tresult PLUGIN_API setUnitProgramData(int32, int32, IBStream*) override { return kResultFalse; }
    virtual ~Facet() { if (handler) handler->release(); }
    IPlugView* PLUGIN_API createView(FIDString name) override;

private:
    // The program parameter is the unit's program wherever it was called up; between a host's choice and
    // the unit taking it, the choice.
    void follow_unit();
    Plugin& plugin;
    ParamValue values[midi_params] = {};
    IComponentHandler* handler = nullptr;
    std::vector<std::string> names;  // as the host last had them
    int chosen = 0, unit_had = -1, told = -1, settle = 0;
    long writes = -1;
};

class Plugin final : public IComponent, public IAudioProcessor, public IProcessContextRequirements, public IMidiMapping {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (FUnknownPrivate::iidEqual(iid, FUnknown::iid) || FUnknownPrivate::iidEqual(iid, IPluginBase::iid) || FUnknownPrivate::iidEqual(iid, IComponent::iid)) { addRef(); *obj = static_cast<IComponent*>(this); return kResultOk; }
        if (FUnknownPrivate::iidEqual(iid, IAudioProcessor::iid)) { addRef(); *obj = static_cast<IAudioProcessor*>(this); return kResultOk; }
        if (FUnknownPrivate::iidEqual(iid, IProcessContextRequirements::iid)) { addRef(); *obj = static_cast<IProcessContextRequirements*>(this); return kResultOk; }
        if (FUnknownPrivate::iidEqual(iid, IEditController::iid)) { addRef(); *obj = static_cast<IEditController*>(&facet); return kResultOk; }
        if (FUnknownPrivate::iidEqual(iid, IUnitInfo::iid)) { addRef(); *obj = static_cast<IUnitInfo*>(&facet); return kResultOk; }
        if (FUnknownPrivate::iidEqual(iid, IMidiMapping::iid)) { addRef(); *obj = static_cast<IMidiMapping*>(this); return kResultOk; }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { uint32 n = --refs; if (!n) { trace("plugin %p deleted", this); delete this; } return n; }

    tresult PLUGIN_API initialize(FUnknown*) override { trace("plugin %p initialize", this); return kResultOk; }
    tresult PLUGIN_API terminate() override {
        trace("plugin %p terminate", this);
        std::lock_guard<std::mutex> hold(instrument_lock);
        instrument.reset();
        return kResultOk;
    }

    tresult PLUGIN_API getControllerClassId(TUID) override { return kNotImplemented; }
    tresult PLUGIN_API setIoMode(IoMode) override { return kNotImplemented; }
    int32 PLUGIN_API getBusCount(MediaType type, BusDirection dir) override {
        if (type == kAudio && dir == kOutput) return 1;
        if (type == kEvent && dir == kInput) return 1;
        return 0;
    }
    tresult PLUGIN_API getBusInfo(MediaType type, BusDirection dir, int32 index, BusInfo& bus) override {
        if (index != 0 || getBusCount(type, dir) == 0) return kInvalidArgument;
        bus.mediaType = type;
        bus.direction = dir;
        bus.busType = kMain;
        bus.flags = BusInfo::kDefaultActive;
        bus.channelCount = type == kAudio ? 2 : 16;
        copy_ascii(bus.name, type == kAudio ? "Main Out" : "MIDI In");
        return kResultOk;
    }
    tresult PLUGIN_API getRoutingInfo(RoutingInfo&, RoutingInfo&) override { return kNotImplemented; }
    tresult PLUGIN_API activateBus(MediaType type, BusDirection dir, int32 index, TBool) override { return index == 0 && getBusCount(type, dir) ? kResultOk : kInvalidArgument; }
    tresult PLUGIN_API setActive(TBool state) override {
        trace("plugin %p setActive %d", this, (int)state);
        if (state) ensure();  // a plug-in scan never activates, so it never boots the machine
        return kResultOk;
    }
    // The project's state is the machine as it stands: see ProjectState in ob12_machine.h.
    tresult PLUGIN_API setState(IBStream* stream) override {
        if (!stream) return kResultFalse;
        std::vector<uint8_t> bytes;
        std::vector<uint8_t> chunk(1 << 16);
        int32 got = 0;
        while (stream->read(chunk.data(), (int32)chunk.size(), &got) == kResultOk && got > 0 && bytes.size() < (64u << 20)) bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + got);
        std::lock_guard<std::mutex> hold(instrument_lock);
        state_program = Engine::program_in_state(bytes.data(), bytes.size());
        project.set(bytes.data(), bytes.size(), instrument.get());
        return kResultOk;
    }
    tresult PLUGIN_API getState(IBStream* stream) override {
        if (!stream) return kResultFalse;
        std::vector<uint8_t> bytes;
        Instrument* now;
        { std::lock_guard<std::mutex> hold(instrument_lock); now = instrument.get(); }
        if (project.get(now, bytes)) stream->write(bytes.data(), (int32)bytes.size(), nullptr);
        return kResultOk;
    }

    tresult PLUGIN_API setBusArrangements(SpeakerArrangement*, int32 inputs, SpeakerArrangement* outputs, int32 count) override {
        return inputs == 0 && count == 1 && outputs[0] == SpeakerArr::kStereo ? kResultOk : kResultFalse;
    }
    tresult PLUGIN_API getBusArrangement(BusDirection dir, int32 index, SpeakerArrangement& arrangement) override {
        if (dir != kOutput || index != 0) return kInvalidArgument;
        arrangement = SpeakerArr::kStereo;
        return kResultOk;
    }
    tresult PLUGIN_API canProcessSampleSize(int32 size) override { return size == kSample32 ? kResultTrue : kResultFalse; }
    uint32 PLUGIN_API getLatencySamples() override { return 0; }
    tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override { rate = setup.sampleRate; return kResultOk; }
    tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }
    uint32 PLUGIN_API getTailSamples() override { return kInfiniteTail; }
    uint32 PLUGIN_API getProcessContextRequirements() override { return kNeedTempo; }  // for the clock to the unit

    tresult PLUGIN_API getMidiControllerAssignment(int32 bus, int16, CtrlNumber number, ParamID& id) override {
        if (FILE* f = midi_log()) { fprintf(f, "mapping bus %d controller %d\n", bus, number); fflush(f); }
        if (bus != 0 || number < 0 || number >= midi_params) return kResultFalse;
        id = (ParamID)number;
        return kResultTrue;
    }

    tresult PLUGIN_API process(ProcessData& data) override {
        Instrument* inst = instrument.get();
        if (inst) {
            const ProcessContext* c = data.processContext;
            inst->host_tempo.store(!c ? 0.f : !(c->state & ProcessContext::kPlaying) ? -1.f : (c->state & ProcessContext::kTempoValid) ? (float)c->tempo : 0.f, std::memory_order_relaxed);
        }
        if (inst && inst->engine) {
            // Notes, pressure and controller changes go to the Master's MIDI input in sample order.
            struct Message { int32 offset; int order; uint8_t bytes[3]; int count; std::vector<uint8_t> raw; };
            std::vector<Message> list;
            int order = 0;
            if (data.inputEvents) {
                int32 count = data.inputEvents->getEventCount();
                for (int32 i = 0; i < count; i++) {
                    Event e{};
                    if (data.inputEvents->getEvent(i, e) != kResultOk) continue;
                    // A MIDI bridge: each message keeps its channel, as on the unit's MIDI IN. The Master
                    // decides what it listens to (its channel, the parts of a multi).
                    Message m{e.sampleOffset, order++, {}, 3};
                    if (e.type == Event::kNoteOnEvent) {
                        m.bytes[0] = 0x90 | (e.noteOn.channel & 15); m.bytes[1] = (uint8_t)std::clamp<int>(e.noteOn.pitch, 0, 127);
                        m.bytes[2] = (uint8_t)std::max(1, (int)std::lround(e.noteOn.velocity * 127));
                    } else if (e.type == Event::kNoteOffEvent) {
                        m.bytes[0] = 0x80 | (e.noteOff.channel & 15); m.bytes[1] = (uint8_t)std::clamp<int>(e.noteOff.pitch, 0, 127);
                        m.bytes[2] = (uint8_t)std::lround(e.noteOff.velocity * 127);
                    } else if (e.type == Event::kPolyPressureEvent) {
                        // Passed as it came, A0 note value, as the unit's MIDI IN would get it.
                        m.bytes[0] = 0xA0 | (e.polyPressure.channel & 15); m.bytes[1] = (uint8_t)std::clamp<int>(e.polyPressure.pitch, 0, 127);
                        m.bytes[2] = (uint8_t)std::clamp<int>((int)std::lround(e.polyPressure.pressure * 127), 0, 127);
                    } else if (e.type == Event::kDataEvent && e.data.bytes && e.data.size) {
                        // Some hosts (VSTHost) send controllers, bend and pressure as raw MIDI here, not
                        // through IMidiMapping; the Master reads them as the unit's MIDI input would.
                        // VSTHost pads every short message to three bytes: a clock tick comes as F8 00 00.
                        // Passed whole, the two zeros ran on under the running status (after a bend,
                        // E0 00 00, full bend down) at every tick. Only the message's own length goes on.
                        uint32 size = std::min<uint32>(e.data.size, 4096);
                        uint8_t status = e.data.bytes[0];
                        uint32 length = size;
                        if (status >= 0xf8 || status == 0xf6) length = 1;
                        else if (status == 0xf1 || status == 0xf3 || (status >= 0xc0 && status < 0xe0)) length = 2;
                        else if (status == 0xf2 || (status >= 0x80 && status < 0xc0) || (status >= 0xe0 && status < 0xf0)) length = 3;
                        m.raw.assign(e.data.bytes, e.data.bytes + std::min(length, size));
                        if (status >= 0x80 && status < 0xf0) raw_channel_messages = true;
                    } else continue;
                    list.push_back(m);
                }
            }
            // Hosts that pass raw MIDI (VSTHost) also feed the controller mapping; taking both sent
            // every bend and pressure twice. The mapping is used only by a host that sends no raw MIDI.
            IParameterChanges* changes = data.inputParameterChanges;
            if (changes) {
                int32 count = changes->getParameterCount();
                for (int32 i = 0; i < count; i++) {
                    IParamValueQueue* queue = changes->getParameterData(i);
                    if (!queue) continue;
                    ParamID id = queue->getParameterId();
                    if (id == program_param) {
                        int32 offset = 0;
                        ParamValue v = 0;
                        if (queue->getPointCount() > 0 && queue->getPoint(queue->getPointCount() - 1, offset, v) == kResultOk) inst->program.choose(Facet::to_program(v), false);
                        continue;
                    }
                    if (id >= (ParamID)midi_params || raw_channel_messages) continue;
                    // An NRPN is three controllers at one time, and the host's queues come in no order: the
                    // number (99, 98) goes before the value (38).
                    int rank = id >= 98 && id <= 101 ? 0 : 1 << 20;
                    for (int32 p = 0; p < queue->getPointCount(); p++) {
                        int32 offset = 0;
                        ParamValue v = 0;
                        if (queue->getPoint(p, offset, v) != kResultOk) continue;
                        Message m{offset, rank + order++, {}, 3};
                        if (id == kPitchBend) {
                            int bend = std::clamp((int)std::lround(v * 16383), 0, 16383);
                            m.bytes[0] = 0xE0; m.bytes[1] = bend & 0x7f; m.bytes[2] = bend >> 7;
                        } else if (id == kAfterTouch) {
                            m.bytes[0] = 0xD0; m.bytes[1] = (uint8_t)std::clamp((int)std::lround(v * 127), 0, 127); m.count = 2;
                        } else {
                            m.bytes[0] = 0xB0; m.bytes[1] = (uint8_t)id; m.bytes[2] = (uint8_t)std::clamp((int)std::lround(v * 127), 0, 127);
                        }
                        list.push_back(m);
                    }
                }
            }
            std::stable_sort(list.begin(), list.end(), [](const Message& a, const Message& b) { return a.offset != b.offset ? a.offset < b.offset : a.order < b.order; });
            for (auto& m : list) {
                if (!m.raw.empty()) inst->engine->midi(m.raw.data(), (int)m.raw.size());
                else inst->engine->midi(m.bytes, m.count);
            }
            if (FILE* f = midi_log()) {
                for (auto& m : list) {
                    if (m.raw.empty()) { fprintf(f, "midi %02X %02X %02X\n", m.bytes[0], m.bytes[1], m.count > 2 ? m.bytes[2] : 0); continue; }
                    if (m.raw.size() == 1 && m.raw[0] >= 0xf8) continue;  // clock and sensing would flood it
                    fprintf(f, "data");
                    for (size_t j = 0; j < m.raw.size() && j < 16; j++) fprintf(f, " %02X", m.raw[j]);
                    fprintf(f, m.raw.size() > 16 ? " ... (%zu)\n" : "\n", m.raw.size());
                }
                if (!list.empty()) fflush(f);
            }
        }
        if (data.numSamples <= 0 || data.numOutputs < 1 || !data.outputs || data.outputs[0].numChannels < 1) return kResultOk;
        auto& out = data.outputs[0];
        float* l = out.channelBuffers32[0];
        float* r = out.numChannels > 1 ? out.channelBuffers32[1] : nullptr;
        if (!inst || !inst->engine) {
            memset(l, 0, data.numSamples * 4);
            if (r) memset(r, 0, data.numSamples * 4);
            out.silenceFlags = 3;
            return kResultOk;
        }
        inst->step = 48000.0 / rate;
        inst->render(l, r, data.numSamples, data.processMode == kOffline);
        out.silenceFlags = 0;
        return kResultOk;
    }

    // For the controller side: the unit's program (-1: no machine and no project), and the names.
    int unit_program() {
        std::lock_guard<std::mutex> hold(instrument_lock);
        int now = instrument ? instrument->unit_program() : -1;
        return now >= 0 ? now : state_program;
    }
    long flash_writes() { std::lock_guard<std::mutex> hold(instrument_lock); return instrument ? instrument->engine->flash_writes() : -1; }
    std::vector<std::string> list_names() { std::lock_guard<std::mutex> hold(instrument_lock); return program_names(instrument.get()); }

    // setActive and createView may come on different threads; one machine only.
    Instrument* ensure() {
        std::lock_guard<std::mutex> hold(instrument_lock);
        if (!instrument) {
            auto* fresh = new Instrument;
            if (fresh->start()) { instrument.reset(fresh); project.started(*fresh); }
            else delete fresh;
        }
        return instrument.get();
    }

    Facet& controller() { return facet; }

private:
    std::atomic<uint32> refs{1};
    Facet facet{*this};
    std::unique_ptr<Instrument> instrument;
    ProjectState project;
    int state_program = -1;  // the program in the last project state given
    bool raw_channel_messages = false;  // the host sends channel messages as raw MIDI data events
    std::mutex instrument_lock;
    double rate = 48000;
};

Editor::Editor(Plugin& p, Engine& engine) : owner(p), view(engine, rom_folder() + sep + "panel.ob12p") {
    static_cast<IComponent&>(owner).addRef();
    size.right = load_editor_width();
    size.bottom = (int)std::lround(size.right / view.aspect()) + view.extra_height();
    view.on_width_request([this](int width) { request_width(width); });
    view.on_clock([this]() { owner.controller().unit_changed(); });
}
Editor::~Editor() {
    trace("editor %p deleted", this); view.detach(); static_cast<IComponent&>(owner).release(); }

tresult PLUGIN_API Facet::queryInterface(const TUID iid, void** obj) { return static_cast<IComponent&>(plugin).queryInterface(iid, obj); }
uint32 PLUGIN_API Facet::addRef() { return static_cast<IComponent&>(plugin).addRef(); }
uint32 PLUGIN_API Facet::release() { return static_cast<IComponent&>(plugin).release(); }
void Facet::follow_unit() {
    int now = plugin.unit_program();
    if (now >= 0 && now != unit_had) { unit_had = now; chosen = now; }
}
tresult PLUGIN_API Facet::getProgramName(ProgramListID list, int32 index, String128 name) {
    if (list != program_list || index < 0 || index >= ob12programs::count) return kInvalidArgument;
    if (names.empty()) names = plugin.list_names();
    copy_ascii(name, names[index].c_str());
    return kResultOk;
}
void Facet::unit_changed() {
    follow_unit();
    if (told != chosen) {
        told = chosen;
        if (handler) handler->restartComponent(kParamValuesChanged);
    }
    // A program stored or renamed: once the flash has been quiet for a while the names are read again.
    long now = plugin.flash_writes();
    if (now != writes) { writes = now; settle = 60; return; }
    if (!settle || --settle) return;
    std::vector<std::string> fresh = plugin.list_names();
    if (fresh == names) return;
    names = fresh;
    IUnitHandler* units = nullptr;
    if (handler && handler->queryInterface(IUnitHandler::iid, (void**)&units) == kResultOk && units) {
        units->notifyProgramListChange(program_list, kAllProgramInvalid);
        units->release();
    }
}
IPlugView* PLUGIN_API Facet::createView(FIDString name) {
    trace("createView %s", name ? name : "(null)");
    if (strcmp(name, ViewType::kEditor)) return nullptr;
    Instrument* inst = plugin.ensure();
    if (!inst) firmware_notice();
    Editor* editor = inst ? new Editor(plugin, *inst->engine) : nullptr;
    trace("createView -> editor %p", editor);
    return editor;
}

class Factory final : public IPluginFactory2 {
public:
    tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
        if (FUnknownPrivate::iidEqual(iid, FUnknown::iid) || FUnknownPrivate::iidEqual(iid, IPluginFactory::iid) || FUnknownPrivate::iidEqual(iid, IPluginFactory2::iid)) { *obj = this; return kResultOk; }
        *obj = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return 1; }
    uint32 PLUGIN_API release() override { return 1; }
    tresult PLUGIN_API getFactoryInfo(PFactoryInfo* info) override {
        *info = {};
        strncpy(info->vendor, "Tamas (private)", PFactoryInfo::kNameSize - 1);
        info->flags = PFactoryInfo::kUnicode;
        return kResultOk;
    }
    int32 PLUGIN_API countClasses() override { return 1; }
    tresult PLUGIN_API getClassInfo(int32 index, PClassInfo* info) override {
        if (index) return kInvalidArgument;
        *info = {};
        memcpy(info->cid, class_id, sizeof(TUID));
        info->cardinality = PClassInfo::kManyInstances;
        strncpy(info->category, kVstAudioEffectClass, PClassInfo::kCategorySize - 1);
        strncpy(info->name, "OB-12", PClassInfo::kNameSize - 1);
        return kResultOk;
    }
    tresult PLUGIN_API getClassInfo2(int32 index, PClassInfo2* info) override {
        if (index) return kInvalidArgument;
        *info = {};
        memcpy(info->cid, class_id, sizeof(TUID));
        info->cardinality = PClassInfo::kManyInstances;
        strncpy(info->category, kVstAudioEffectClass, PClassInfo::kCategorySize - 1);
        strncpy(info->name, "OB-12", PClassInfo::kNameSize - 1);
        strncpy(info->subCategories, PlugType::kInstrumentSynth, PClassInfo2::kSubCategoriesSize - 1);
        strncpy(info->vendor, "Tamas (private)", PClassInfo2::kVendorSize - 1);
        strncpy(info->version, "0.1.0", PClassInfo2::kVersionSize - 1);
        strncpy(info->sdkVersion, kVstVersionString, PClassInfo2::kVersionSize - 1);
        return kResultOk;
    }
    tresult PLUGIN_API createInstance(FIDString cid, FIDString iid, void** obj) override {
        *obj = nullptr;
        if (!FUnknownPrivate::iidEqual(cid, class_id)) return kNoInterface;
        auto* p = new Plugin;
        tresult result = static_cast<IComponent*>(p)->queryInterface(iid, obj);
        static_cast<IComponent*>(p)->release();
        return result;
    }
};
Factory factory;

}  // namespace

extern "C" {
#ifdef _WIN32
BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) module_handle = instance;
    return TRUE;
}
__declspec(dllexport) bool PLUGIN_API InitDll() { return true; }
__declspec(dllexport) bool PLUGIN_API ExitDll() { return true; }
__declspec(dllexport) IPluginFactory* PLUGIN_API GetPluginFactory() { return &factory; }
#else
// The bundle's entry points on macOS; the argument is the host's CFBundleRef for it.
__attribute__((visibility("default"))) bool bundleEntry(void*) { return true; }
__attribute__((visibility("default"))) bool bundleExit() { return true; }
__attribute__((visibility("default"))) IPluginFactory* PLUGIN_API GetPluginFactory() { return &factory; }
#endif
}
