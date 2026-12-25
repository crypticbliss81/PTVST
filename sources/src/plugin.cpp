// plugin.cpp - VST3 glue: factory, component, audio processor and edit controller in one object
//
// PTVST is a single-component plugin: the component also answers IEditController,
// so editor and engine share the Instance directly (no message passing).
// Buses: stereo recording input, stereo output, MIDI input and output.
#include "editor.h"
#include "instance.h"
#include "transport.h"
#include "log.h"
#include "testhook.h"
#include "tracker_link.h"
#include "version.h"

#include "../third_party/vst3/vst3_c_api.h"

#include <windows.h>
#include <cmath>
#include <cstring>
#include <new>

#define CALL SMTG_STDMETHODCALLTYPE
typedef Steinberg_tresult tres;
static const tres OK = Steinberg_kResultOk;
static const tres FALSE_ = Steinberg_kResultFalse;

namespace ptv {

static PtvstTestInfo g_test;
PtvstTestInfo &test_info() { return g_test; }

static const Steinberg_TUID kClassId = SMTG_INLINE_UID(0x19C837FA, 0x5E3E4537, 0x8B8817F2, 0xE898FC0B);

static bool iid_eq(const void *a, const void *b) { return !memcmp(a, b, 16); }

struct Plugin;
// One COM face: the interface pointer handed out is &face, its first word is the vtable.
struct Face {
    const void *vtbl;
    Plugin *self;
};

struct Plugin {
    Face comp, proc, edit, requirements;
    std::atomic<int> refs{1};
    Instance inst;
    Steinberg_Vst_IHostApplication *host = nullptr;
    Steinberg_Vst_IComponentHandler *handler = nullptr;
    bool active = false;
    bool processing = false;
    bool linked = false;        // holds the Tracker link (tracker_link.h)
    std::atomic<int> bus_calls{0};             // how often the host asked about buses, the first ones are logged
    std::atomic<unsigned> audio_outputs{1};    // active buses, bit = bus index
};

static Plugin *self_of(void *t) { return ((Face *)t)->self; }
static std::atomic<int> g_next_id{1};

static tres plugin_qi(Plugin *p, const Steinberg_TUID iid, void **o)
{
    if (iid_eq(iid, Steinberg_FUnknown_iid) || iid_eq(iid, Steinberg_IPluginBase_iid) ||
        iid_eq(iid, Steinberg_Vst_IComponent_iid))
        *o = &p->comp;
    else if (iid_eq(iid, Steinberg_Vst_IAudioProcessor_iid)) *o = &p->proc;
    else if (iid_eq(iid, Steinberg_Vst_IEditController_iid)) *o = &p->edit;
    else if (iid_eq(iid, Steinberg_Vst_IProcessContextRequirements_iid)) *o = &p->requirements;
    else {
        *o = nullptr;
        return Steinberg_kNoInterface;
    }
    p->refs++;
    return OK;
}
static Steinberg_uint32 plugin_addref(Plugin *p) { return (Steinberg_uint32)++p->refs; }
static Steinberg_uint32 plugin_release(Plugin *p)
{
    int r = --p->refs;
    if (r == 0) {
        logf("plugin", "instance %d destroyed", p->inst.id);
        if (p->linked) link::release();     // a host that never called terminate
        if (p->host) p->host->lpVtbl->release(p->host);
        delete p;
        g_test.plugins_alive--;
    }
    return (Steinberg_uint32)r;
}

// ---- stream helpers ----
static bool stream_write(Steinberg_IBStream *s, const void *b, int n)
{
    Steinberg_int32 put = 0;
    return s->lpVtbl->write(s, (void *)b, n, &put) == OK && put == n;
}
static std::vector<uint8_t> stream_read_all(Steinberg_IBStream *s)
{
    std::vector<uint8_t> d;
    uint8_t buf[4096];
    for (;;) {
        Steinberg_int32 got = 0;
        if (s->lpVtbl->read(s, buf, sizeof buf, &got) != OK || got <= 0) break;
        d.insert(d.end(), buf, buf + got);
        if (d.size() > (64u << 20)) break;
    }
    return d;
}

// ================= IComponent =================
static tres CALL c_qi(void *t, const Steinberg_TUID iid, void **o) { return plugin_qi(self_of(t), iid, o); }
static Steinberg_uint32 CALL c_addref(void *t) { return plugin_addref(self_of(t)); }
static Steinberg_uint32 CALL c_release(void *t) { return plugin_release(self_of(t)); }
static tres CALL c_initialize(void *t, Steinberg_FUnknown *ctx)
{
    Plugin *p = self_of(t);
    if (p->host) return OK;     // already done (component and controller are one object)
    void *o = nullptr;
    if (ctx && ctx->lpVtbl->queryInterface(ctx, Steinberg_Vst_IHostApplication_iid, &o) == OK && o)
        p->host = (Steinberg_Vst_IHostApplication *)o;
    char name[129] = "?";
    if (p->host) {
        Steinberg_Vst_String128 nm = {};
        if (p->host->lpVtbl->getName(p->host, nm) == OK) {
            int i = 0;
            for (; i < 128 && nm[i]; i++) name[i] = nm[i] < 128 ? (char)nm[i] : '?';
            name[i] = 0;
        }
    }
    logf("plugin", "instance %d initialized, host \"%s\"", p->inst.id, name);
    p->inst.sync_audio();
    if (!p->linked) {
        link::acquire();
        p->linked = true;
    }
    return OK;
}
static tres CALL c_terminate(void *t)
{
    Plugin *p = self_of(t);
    logf("plugin", "instance %d terminated", p->inst.id);
    if (p->linked) {
        link::release();
        p->linked = false;
    }
    return OK;
}
static tres CALL c_controller_cid(void *t, Steinberg_TUID) { (void)t; return FALSE_; }
static tres CALL c_iomode(void *t, Steinberg_Vst_IoMode) { (void)t; return OK; }
static bool log_bus(Plugin *p) { return p->bus_calls.fetch_add(1) < 60; }      // what a host makes of the outputs shows only here
// Audio outputs: Main, Track 2 to 8, Track 1. Track 1 came later and sits at the end, so that the routing of
// saved DAW projects stays right.
constexpr int kAudioOutputs = 9;
static int bus_track(int bus) { return bus == 8 ? 0 : bus; }   // the track (from 0) of an extra output
static Steinberg_int32 CALL c_bus_count(void *t, Steinberg_Vst_MediaType type, Steinberg_Vst_BusDirection dir)
{
    (void)t;
    (void)dir;
    if (type == Steinberg_Vst_MediaTypes_kEvent) return 1;
    if (type == Steinberg_Vst_MediaTypes_kAudio)
        return dir == Steinberg_Vst_BusDirections_kOutput ? kAudioOutputs : 1;
    return 0;
}
static void set_name(Steinberg_Vst_String128 dst, const char *s)
{
    int i = 0;
    for (; s[i] && i < 127; i++) dst[i] = (Steinberg_Vst_TChar)s[i];
    dst[i] = 0;
}
static tres CALL c_bus_info(void *t, Steinberg_Vst_MediaType type, Steinberg_Vst_BusDirection dir,
                            Steinberg_int32 index, Steinberg_Vst_BusInfo *b)
{
    if (!b || index < 0 || index >= c_bus_count(t, type, dir)) return Steinberg_kInvalidArgument;
    memset(b, 0, sizeof *b);
    b->mediaType = type;
    b->direction = dir;
    b->busType = Steinberg_Vst_BusTypes_kMain;   // all of them: Studio One does not offer outputs of type kAux
    b->flags = index == 0 ? Steinberg_Vst_BusInfo_BusFlags_kDefaultActive : 0;
    if (type == Steinberg_Vst_MediaTypes_kAudio) {
        b->channelCount = 2;
        char name[32];
        if (dir == Steinberg_Vst_BusDirections_kInput) set_name(b->name, "Record input");
        else if (!index) set_name(b->name, "Main");
        else { snprintf(name, sizeof name, "Track %d", bus_track(index)+1); set_name(b->name, name); }
        if (log_bus(self_of(t))) logf("bus", "instance %d: host reads audio %s %d", self_of(t)->inst.id, dir == Steinberg_Vst_BusDirections_kInput ? "input" : "output", index);
    } else {
        b->channelCount = 16;
        set_name(b->name, dir == Steinberg_Vst_BusDirections_kInput ? "MIDI In" : "MIDI Out");
    }
    return OK;
}
static tres CALL c_routing(void *t, Steinberg_Vst_RoutingInfo *, Steinberg_Vst_RoutingInfo *) { (void)t; return Steinberg_kNotImplemented; }
static tres CALL c_activate_bus(void *t, Steinberg_Vst_MediaType type, Steinberg_Vst_BusDirection dir,
                                Steinberg_int32 index, Steinberg_TBool state)
{
    if (type == Steinberg_Vst_MediaTypes_kAudio && log_bus(self_of(t)))
        logf("bus", "instance %d: host switches audio %s %d %s", self_of(t)->inst.id, dir == Steinberg_Vst_BusDirections_kInput ? "input" : "output", index, state ? "on" : "off");
    if (type == Steinberg_Vst_MediaTypes_kAudio && dir == Steinberg_Vst_BusDirections_kOutput && index >= 0 && index < kAudioOutputs) {
        if (state) self_of(t)->audio_outputs.fetch_or(1u << index);
        else self_of(t)->audio_outputs.fetch_and(~(1u << index));
    }
    return OK;
}
static tres CALL c_set_active(void *t, Steinberg_TBool state)
{
    Plugin *p = self_of(t);
    p->active = state != 0;
    if (!state) {
        p->inst.transport.playing = 0;
        p->inst.transport.host_playing = 0;
        // The editor keeps the last step when the host suspends processing.
    }
    logf("plugin", "instance %d %s", p->inst.id, state ? "activated" : "deactivated");
    return OK;
}
static tres CALL c_set_state(void *t, Steinberg_IBStream *s)
{
    Plugin *p = self_of(t);
    if (!s) return Steinberg_kInvalidArgument;
    std::vector<uint8_t> d = stream_read_all(s);
    bool ok;
    {
        std::lock_guard<std::mutex> g(p->inst.lock);
        ok = load_state(p->inst.project, p->inst.prefs, d.data(), d.size());
        if (ok) {
            p->inst.pattern_length = p->inst.project.pat.length();
            p->inst.saved = project_image(p->inst.project);
            p->inst.loaded++;
        }
    }
    p->inst.project_rev++;
    if (ok) p->inst.sync_audio();
    logf("state", "instance %d: load %zu bytes: %s", p->inst.id, d.size(), ok ? "ok" : "rejected");
    return ok ? OK : FALSE_;
}
static tres CALL c_get_state(void *t, Steinberg_IBStream *s)
{
    Plugin *p = self_of(t);
    if (!s) return Steinberg_kInvalidArgument;
    std::vector<uint8_t> d;
    {
        std::lock_guard<std::mutex> g(p->inst.lock);
        d = save_state(p->inst.project, p->inst.prefs);
    }
    bool ok = stream_write(s, d.data(), (int)d.size());
    logf("state", "instance %d: save %zu bytes: %s", p->inst.id, d.size(), ok ? "ok" : "write failed");
    return ok ? OK : FALSE_;
}
static const Steinberg_Vst_IComponentVtbl g_comp_vt = {
    c_qi, c_addref, c_release, c_initialize, c_terminate, c_controller_cid, c_iomode,
    c_bus_count, c_bus_info, c_routing, c_activate_bus, c_set_active, c_set_state, c_get_state};

// ================= IAudioProcessor =================
static tres CALL a_qi(void *t, const Steinberg_TUID iid, void **o) { return plugin_qi(self_of(t), iid, o); }
static Steinberg_uint32 CALL a_addref(void *t) { return plugin_addref(self_of(t)); }
static Steinberg_uint32 CALL a_release(void *t) { return plugin_release(self_of(t)); }
static tres CALL a_set_arr(void *t, Steinberg_Vst_SpeakerArrangement *in, Steinberg_int32 nin,
                           Steinberg_Vst_SpeakerArrangement *out, Steinberg_int32 nout)
{
    if (log_bus(self_of(t))) logf("bus", "instance %d: host sets %d inputs, %d outputs", self_of(t)->inst.id, nin, nout);
    if ((nin != 0 && (nin != 1 || !in || in[0] != Steinberg_Vst_SpeakerArr_kStereo)) ||
        nout < 1 || nout > kAudioOutputs || !out) return FALSE_;
    for (int i = 0; i < nout; ++i) if (out[i] != Steinberg_Vst_SpeakerArr_kStereo) return FALSE_;
    return OK;
}
static tres CALL a_get_arr(void *t, Steinberg_Vst_BusDirection dir, Steinberg_int32 index, Steinberg_Vst_SpeakerArrangement *a)
{
    (void)t;
    if (!a || index < 0 || (dir != Steinberg_Vst_BusDirections_kOutput && dir != Steinberg_Vst_BusDirections_kInput) ||
        index >= (dir == Steinberg_Vst_BusDirections_kOutput ? kAudioOutputs : 1)) return FALSE_;
    *a = Steinberg_Vst_SpeakerArr_kStereo;
    return OK;
}
static tres CALL a_can_size(void *t, Steinberg_int32 size)
{
    (void)t;
    return size == Steinberg_Vst_SymbolicSampleSizes_kSample32 ? OK : FALSE_;
}
static Steinberg_uint32 CALL a_latency(void *t) { (void)t; return 0; }
static tres CALL a_setup(void *t, Steinberg_Vst_ProcessSetup *su)
{
    Plugin *p = self_of(t);
    if (!su || su->symbolicSampleSize != Steinberg_Vst_SymbolicSampleSizes_kSample32) return FALSE_;
    p->inst.sample_rate = su->sampleRate;
    p->inst.audio.prepare(su->sampleRate);
    logf("plugin", "instance %d setup: %.0f Hz, max block %d, %s", p->inst.id, su->sampleRate,
         su->maxSamplesPerBlock, su->processMode == Steinberg_Vst_ProcessModes_kOffline ? "offline" : "realtime");
    return OK;
}
static tres CALL a_set_processing(void *t, Steinberg_TBool state)
{
    self_of(t)->processing = state != 0;
    if (!state) self_of(t)->inst.transport.playing = 0;
    return OK;
}

// Audio thread. No file I/O, allocation or project mutex is used here.
static tres CALL a_process(void *t, Steinberg_Vst_ProcessData *d)
{
    Plugin *p = self_of(t);
    Transport &tr = p->inst.transport;
    tr.blocks++;
    if (!d) return Steinberg_kInvalidArgument;
    p->inst.audio.begin();

    Instance::KeyEvent key;
    bool panic = p->inst.key_panic.exchange(false);
    if (panic) p->inst.audio.key(0, 0, false, -1, p->inst.sample_rate);
    Instance::KeyEvent pads[16];             // recorded below, when the position is known
    int pad_count = 0;
    while (p->inst.pop_key(key)) {
        if (key.pad >= 0 && pad_count < 16) pads[pad_count++] = key;
        if (!panic) p->inst.play_key(key, p->inst.sample_rate);
        if (!d->outputEvents || panic) continue;
        Steinberg_Vst_Event ev{};
        ev.busIndex = 0;
        ev.type = key.on ? Steinberg_Vst_Event_EventTypes_kNoteOnEvent : Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
        if (key.on) {
            ev.Steinberg_Vst_Event_noteOn.channel = (Steinberg_int16)key.channel;
            ev.Steinberg_Vst_Event_noteOn.pitch = (Steinberg_int16)key.pitch;
            ev.Steinberg_Vst_Event_noteOn.velocity = 100.0f / 127;
            ev.Steinberg_Vst_Event_noteOn.noteId = key.id;
        } else {
            ev.Steinberg_Vst_Event_noteOff.channel = (Steinberg_int16)key.channel;
            ev.Steinberg_Vst_Event_noteOff.pitch = (Steinberg_int16)key.pitch;
            ev.Steinberg_Vst_Event_noteOff.noteId = key.id;
        }
        if (d->outputEvents->lpVtbl->addEvent(d->outputEvents, &ev) == Steinberg_kResultOk)
            p->inst.key_active[key.channel][key.pitch] = key.on;
        else p->inst.key_panic = true;
    }
    if (panic && d->outputEvents) {
        for (int ch = 0; ch < 16; ch++) for (int n = 0; n < 128; n++) {
            if (!p->inst.key_active[ch][n]) continue;
            Steinberg_Vst_Event ev{};
            ev.type = Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
            ev.Steinberg_Vst_Event_noteOff.channel = (Steinberg_int16)ch;
            ev.Steinberg_Vst_Event_noteOff.pitch = (Steinberg_int16)n;
            ev.Steinberg_Vst_Event_noteOff.noteId = -1;
            if (d->outputEvents->lpVtbl->addEvent(d->outputEvents, &ev) == Steinberg_kResultOk)
                p->inst.key_active[ch][n] = false;
            else p->inst.key_panic = true;
        }
    }

    if (d->numInputs > 0 && d->inputs && d->inputs[0].numChannels > 0) {
        Steinberg_Vst_AudioBusBuffers &bus = d->inputs[0];
        float **channels = bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32;
        if (channels) p->inst.recorder.capture(channels[0], bus.numChannels > 1 ? channels[1] : nullptr, d->numSamples);
    }

    const Steinberg_Vst_ProcessContext *c = d->processContext;
    Instance &inst = p->inst;
    bool host = c && (c->state & Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying);
    bool have_pos = c && (c->state & Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid)
                      && std::isfinite(c->projectTimeMusic);
    bool have_tempo = c && (c->state & Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid);
    AudioTime time = begin_transport(inst, host, have_pos, have_pos ? c->projectTimeMusic : 0,
                                     have_tempo, have_tempo ? c->tempo : 0, d->numSamples);
    tr.tempo_valid = inst.host_tempo.load() > 0;
    bool playing = time.playing;
    double tempo = time.tempo, ppq = time.ppq, rate = time.rate;
    g_test.last_row = tr.row; g_test.last_playing = playing; g_test.last_tempo = tempo;

    // Auxiliary buses are optional. Unrouted tracks remain on Main.
    float *left = nullptr, *right = nullptr;
    float *aux_l[8]{}, *aux_r[8]{};            // by track
    unsigned outputs = p->audio_outputs.load();
    for (int b = 0; b < d->numOutputs; b++) {
        Steinberg_Vst_AudioBusBuffers &bus = d->outputs[b];
        const int track = b > 0 && b < kAudioOutputs ? bus_track(b) : -1;
        for (int ch = 0; ch < bus.numChannels; ch++) {
            float *o = bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 ? bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32[ch] : nullptr;
            if (b == 0 && ch == 0) left = o;
            else if (b == 0 && ch == 1) right = o;
            else if (track >= 0 && bus.numChannels == 2 && (outputs & (1u << b))) {
                if (ch == 0) aux_l[track] = o;
                if (ch == 1) aux_r[track] = o;
            } else if (o && d->numSamples > 0) memset(o, 0, sizeof(float) * (size_t)d->numSamples);
        }
        bus.silenceFlags = b == 0 || (track >= 0 && aux_l[track] && aux_r[track]) ? 0 :
                           (bus.numChannels >= 64 ? ~0ull : ((1ull << bus.numChannels) - 1));
    }
    // Host MIDI events are applied at their sample offsets.
    struct Midi { int offset, pitch, id; bool on; float velocity; } events[256];
    int count = 0;
    if (d->inputEvents && d->numSamples > 0) {
        int n = d->inputEvents->lpVtbl->getEventCount(d->inputEvents);
        for (int i = 0; i < n && count < 256; ++i) {
            Steinberg_Vst_Event ev{};
            if (d->inputEvents->lpVtbl->getEvent(d->inputEvents, i, &ev) != OK) continue;
            bool on = ev.type == Steinberg_Vst_Event_EventTypes_kNoteOnEvent;
            if (!on && ev.type != Steinberg_Vst_Event_EventTypes_kNoteOffEvent) continue;
            int pitch = on ? ev.Steinberg_Vst_Event_noteOn.pitch : ev.Steinberg_Vst_Event_noteOff.pitch;
            int channel = on ? ev.Steinberg_Vst_Event_noteOn.channel : ev.Steinberg_Vst_Event_noteOff.channel;
            if (pitch < 0 || pitch > 127) continue;
            Midi m{(std::max)(0, (std::min)(d->numSamples - 1, (int)ev.sampleOffset)),
                   pitch, channel*128+pitch, on, on ? ev.Steinberg_Vst_Event_noteOn.velocity : 0};
            int j = count;
            while (j > 0 && events[j-1].offset > m.offset) { events[j] = events[j-1]; --j; }
            events[j] = m; ++count;
        }
    }
    int at = 0;
    struct MidiContext { decltype(d->outputEvents) list; int base; } midi_context{d->outputEvents, 0};
    auto send_midi = [](void *ctx, int offset, int channel, int note, bool on, float velocity, int id) -> bool {
        auto &m = *static_cast<MidiContext *>(ctx);
        if (!m.list) return false;
        Steinberg_Vst_Event ev{};
        ev.busIndex = 0; ev.sampleOffset = m.base + offset;
        ev.type = on ? Steinberg_Vst_Event_EventTypes_kNoteOnEvent : Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
        if (on) {
            ev.Steinberg_Vst_Event_noteOn.channel = (Steinberg_int16)channel;
            ev.Steinberg_Vst_Event_noteOn.pitch = (Steinberg_int16)note;
            ev.Steinberg_Vst_Event_noteOn.velocity = velocity;
            ev.Steinberg_Vst_Event_noteOn.noteId = id;
        } else {
            ev.Steinberg_Vst_Event_noteOff.channel = (Steinberg_int16)channel;
            ev.Steinberg_Vst_Event_noteOff.pitch = (Steinberg_int16)note;
            ev.Steinberg_Vst_Event_noteOff.noteId = id;
        }
        return m.list->lpVtbl->addEvent(m.list, &ev) == OK;
    };
    auto position = [&] { return time.fx && playing && at > 0 ? p->inst.audio.position() : ppq + (playing && rate > 0 ? at * tempo / (60 * rate) : 0); };
    auto render_until = [&](int end) {
        if (end <= at) return;
        double pos = position();
        float *l[8]{}, *r[8]{};
        for (int i = 0; i < 8; ++i) {
            if (aux_l[i] && aux_r[i]) { l[i] = aux_l[i]+at; r[i] = aux_r[i]+at; }
        }
        midi_context.base = at;
        p->inst.audio.render(left ? left+at : nullptr, right ? right+at : nullptr,
                             end-at, playing, pos, tempo, rate, time.song, l, r, send_midi, &midi_context);
        at = end;
    };
    for (int i = 0; i < count; ++i) {
        render_until(events[i].offset);
        inst.play_midi(events[i].pitch, events[i].on, events[i].id, rate, events[i].velocity, playing);
        if (!events[i].on || !(events[i].velocity > 0) || !inst.rec.load()) continue;
        // Record mode: the editor writes the note at this step. A little early still counts, hosts round the offsets.
        long long step = (long long)std::floor(position()*4 + 0.02);
        inst.queue_note({events[i].pitch, playing ? inst.audio.display_row(step, time.song) : -1,
                         playing ? inst.audio.place(step, time.song).slot : -1});
    }
    for (int i = 0; i < pad_count; ++i) inst.record_pad(pads[i], playing, ppq, tempo, time.song);
    render_until(d->numSamples);
    // Report silence only after the actual buffers have been rendered.
    for (int b = 0; b < d->numOutputs; ++b) {
        auto &bus = d->outputs[b];
        auto **channels = bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32;
        if (!channels || bus.numChannels > 63) continue;
        uint64_t flags = 0;
        for (int ch = 0; ch < bus.numChannels; ++ch) {
            bool silent = true;
            if (channels[ch]) for (int n = 0; n < d->numSamples; ++n)
                if (channels[ch][n] != 0) { silent = false; break; }
            if (silent) flags |= 1ull << ch;
        }
        bus.silenceFlags = flags;
    }
    end_transport(inst, time, d->numSamples);
    p->inst.audio.end();
    return OK;
}
static Steinberg_uint32 CALL a_tail(void *t) { (void)t; return 0; }
static const Steinberg_Vst_IAudioProcessorVtbl g_proc_vt = {
    a_qi, a_addref, a_release, a_set_arr, a_get_arr, a_can_size, a_latency, a_setup, a_set_processing, a_process, a_tail};

static Steinberg_uint32 CALL context_requirements(void *)
{
    return Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTempo |
           Steinberg_Vst_IProcessContextRequirements_Flags_kNeedProjectTimeMusic |
           Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTransportState;
}
static const Steinberg_Vst_IProcessContextRequirementsVtbl g_requirements_vt = {
    a_qi, a_addref, a_release, context_requirements
};

// ================= IEditController =================
static tres CALL e_qi(void *t, const Steinberg_TUID iid, void **o) { return plugin_qi(self_of(t), iid, o); }
static Steinberg_uint32 CALL e_addref(void *t) { return plugin_addref(self_of(t)); }
static Steinberg_uint32 CALL e_release(void *t) { return plugin_release(self_of(t)); }
static tres CALL e_initialize(void *t, Steinberg_FUnknown *ctx) { return c_initialize(&self_of(t)->comp, ctx); }
static tres CALL e_terminate(void *t) { (void)t; return OK; }
static tres CALL e_set_comp_state(void *t, Steinberg_IBStream *) { (void)t; return OK; }   // same object
static tres CALL e_set_state(void *t, Steinberg_IBStream *) { (void)t; return OK; }
static tres CALL e_get_state(void *t, Steinberg_IBStream *) { (void)t; return OK; }
static Steinberg_int32 CALL e_param_count(void *t) { (void)t; return 0; }
static tres CALL e_param_info(void *t, Steinberg_int32, Steinberg_Vst_ParameterInfo *) { (void)t; return FALSE_; }
static tres CALL e_param_str(void *t, Steinberg_Vst_ParamID, Steinberg_Vst_ParamValue, Steinberg_Vst_String128) { (void)t; return FALSE_; }
static tres CALL e_param_val(void *t, Steinberg_Vst_ParamID, Steinberg_Vst_TChar *, Steinberg_Vst_ParamValue *) { (void)t; return FALSE_; }
static Steinberg_Vst_ParamValue CALL e_norm(void *t, Steinberg_Vst_ParamID, Steinberg_Vst_ParamValue v) { (void)t; return v; }
static Steinberg_Vst_ParamValue CALL e_get(void *t, Steinberg_Vst_ParamID) { (void)t; return 0; }
static tres CALL e_set(void *t, Steinberg_Vst_ParamID, Steinberg_Vst_ParamValue) { (void)t; return FALSE_; }
static tres CALL e_handler(void *t, Steinberg_Vst_IComponentHandler *h)
{
    self_of(t)->handler = h;     // not owned, the host keeps it alive while set
    return OK;
}
static void owner_addref(void *o) { plugin_addref((Plugin *)o); }
static void owner_release(void *o) { plugin_release((Plugin *)o); }
static Steinberg_IPlugView *CALL e_create_view(void *t, Steinberg_FIDString name)
{
    Plugin *p = self_of(t);
    if (!name || strcmp(name, "editor")) return nullptr;
    EditorOwner o{&p->inst, p, owner_addref, owner_release};
    return editor_create(o);
}
static const Steinberg_Vst_IEditControllerVtbl g_edit_vt = {
    e_qi, e_addref, e_release, e_initialize, e_terminate, e_set_comp_state, e_set_state, e_get_state,
    e_param_count, e_param_info, e_param_str, e_param_val, e_norm, e_norm, e_get, e_set, e_handler, e_create_view};

static Plugin *plugin_new()
{
    Plugin *p = new (std::nothrow) Plugin;
    if (!p) return nullptr;
    p->comp = {&g_comp_vt, p};
    p->proc = {&g_proc_vt, p};
    p->edit = {&g_edit_vt, p};
    p->requirements = {&g_requirements_vt, p};
    p->inst.id = g_next_id++;
    g_test.plugins_alive++;
    logf("plugin", "instance %d created", p->inst.id);
    return p;
}

// ================= Factory =================
static void copy_str(char *dst, size_t n, const char *s)
{
    strncpy(dst, s, n - 1);
    dst[n - 1] = 0;
}
static tres CALL f_qi(void *t, const Steinberg_TUID iid, void **o)
{
    if (iid_eq(iid, Steinberg_FUnknown_iid) || iid_eq(iid, Steinberg_IPluginFactory_iid) ||
        iid_eq(iid, Steinberg_IPluginFactory2_iid)) {
        *o = t;
        return OK;
    }
    *o = nullptr;
    return Steinberg_kNoInterface;
}
static Steinberg_uint32 CALL f_ref(void *t) { (void)t; return 1; }   // static object
static tres CALL f_info(void *t, Steinberg_PFactoryInfo *i)
{
    (void)t;
    memset(i, 0, sizeof *i);
    copy_str(i->vendor, sizeof i->vendor, PTVST_VENDOR);
    i->flags = Steinberg_PFactoryInfo_FactoryFlags_kUnicode;
    return OK;
}
static Steinberg_int32 CALL f_count(void *t) { (void)t; return 1; }
static tres CALL f_class(void *t, Steinberg_int32 i, Steinberg_PClassInfo *ci)
{
    (void)t;
    if (i != 0 || !ci) return Steinberg_kInvalidArgument;
    memset(ci, 0, sizeof *ci);
    memcpy(ci->cid, kClassId, 16);
    ci->cardinality = Steinberg_PClassInfo_ClassCardinality_kManyInstances;
    copy_str(ci->category, sizeof ci->category, "Audio Module Class");
    copy_str(ci->name, sizeof ci->name, PTVST_NAME);
    return OK;
}
static tres CALL f_create(void *t, Steinberg_FIDString cid, Steinberg_FIDString iid, void **o)
{
    (void)t;
    *o = nullptr;
    if (!cid || !iid_eq(cid, kClassId)) return Steinberg_kNoInterface;
    Plugin *p = plugin_new();
    if (!p) return Steinberg_kOutOfMemory;
    tres r = plugin_qi(p, iid, o);
    plugin_release(p);      // drop the creation reference, qi holds one if it succeeded
    return r;
}
static tres CALL f_class2(void *t, Steinberg_int32 i, Steinberg_PClassInfo2 *ci)
{
    (void)t;
    if (i != 0 || !ci) return Steinberg_kInvalidArgument;
    memset(ci, 0, sizeof *ci);
    memcpy(ci->cid, kClassId, 16);
    ci->cardinality = Steinberg_PClassInfo_ClassCardinality_kManyInstances;
    copy_str(ci->category, sizeof ci->category, "Audio Module Class");
    copy_str(ci->name, sizeof ci->name, PTVST_NAME);
    ci->classFlags = 0;     // single component: not distributable
    copy_str(ci->subCategories, sizeof ci->subCategories, "Instrument|Sampler");
    copy_str(ci->vendor, sizeof ci->vendor, PTVST_VENDOR);
    copy_str(ci->version, sizeof ci->version, PTVST_VERSION);
    copy_str(ci->sdkVersion, sizeof ci->sdkVersion, PTVST_SDK);
    return OK;
}
static const Steinberg_IPluginFactory2Vtbl g_factory_vt = {f_qi, f_ref, f_ref, f_info, f_count, f_class, f_create, f_class2};
static Steinberg_IPluginFactory2 g_factory = {(Steinberg_IPluginFactory2Vtbl *)&g_factory_vt};

} // namespace ptv

// ================= DLL exports =================
extern "C" {

__declspec(dllexport) void *GetPluginFactory(void)
{
    static bool logged;
    if (!logged) {
        logged = true;
        ptv::logf("dll", "GetPluginFactory (PTVST %s)", PTVST_VERSION);
    }
    return &ptv::g_factory;
}
__declspec(dllexport) bool InitDll(void)
{
    ptv::logf("dll", "InitDll");
    return true;
}
__declspec(dllexport) bool ExitDll(void)
{
    ptv::logf("dll", "ExitDll");
    ptv::editor_shutdown();
    ptv::log_close();
    return true;
}
__declspec(dllexport) PtvstTestInfo *ptvst_test_info(void) { return &ptv::g_test; }

} // extern "C"
