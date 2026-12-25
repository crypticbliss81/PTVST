// host_test.cpp - loads PTVST.vst3 like a DAW and checks it, in groups
//
//   host_test.exe <path to PTVST.vst3 binary> <output folder> [group,group,...]
//
// Groups: factory, process, state, editor, files, project, menu, screens, link, hardware, song, import, lifetime. Screenshots of the editor are
// written as BMP into the output folder (test_windows.ps1 converts them to PNG).
// Prints one line per group and at the end "N checks, all ok" or the failures.
#include "../src/audio_engine.h"
#include "../src/sample_edit.h"
#include "../src/ce_format.h"
#include "../src/pattern_fill.h"
#include "../src/model.h"
#include "../src/module_import.h"
#include "../src/midi_import.h"
#include <ole2.h>
#include <shlobj.h>
#include "../src/transport.h"
#include "../src/project_io.h"
#include "../src/screens.h"
#include "../src/song_screen.h"
#include "../src/tracker_link.h"
#include "../src/editor_tools.h"
#include "../standalone/asio_host.h"
#include "../third_party/vst3/vst3_c_api.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <windows.h>
#include <shellapi.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <cstdarg>
#include <cstdio>
#include "../src/midi_clock.h"
#include <cstring>
#include <string>
#include <vector>

#define CALL SMTG_STDMETHODCALLTYPE
typedef Steinberg_tresult tres;
static const tres OK = Steinberg_kResultOk;

// must match src/testhook.h
#include "../src/testhook.h"

static int g_checks, g_fail, g_group_fail;
static std::string g_out;
#define CHECK(cond, ...)                                                   \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_fail++;                                                      \
            g_group_fail++;                                                \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);                  \
            printf(__VA_ARGS__);                                           \
            printf("\n");                                                  \
        }                                                                  \
    } while (0)

static bool iid_eq(const void *a, const void *b) { return !memcmp(a, b, 16); }

// ---------------- host application ----------------
static tres CALL h_qi(void *t, const Steinberg_TUID iid, void **o)
{
    if (iid_eq(iid, Steinberg_FUnknown_iid) || iid_eq(iid, Steinberg_Vst_IHostApplication_iid)) {
        *o = t;
        return OK;
    }
    *o = nullptr;
    return Steinberg_kNoInterface;
}
static Steinberg_uint32 CALL h_ref(void *) { return 1; }
static tres CALL h_name(void *, Steinberg_Vst_String128 n)
{
    const char *s = "PTVST Test Host";
    int i = 0;
    for (; s[i]; i++) n[i] = (Steinberg_Vst_TChar)s[i];
    n[i] = 0;
    return OK;
}
static tres CALL h_create(void *, Steinberg_TUID, Steinberg_TUID, void **o)
{
    *o = nullptr;
    return Steinberg_kResultFalse;
}
static Steinberg_Vst_IHostApplicationVtbl g_host_vt = {h_qi, h_ref, h_ref, h_name, h_create};
static Steinberg_Vst_IHostApplication g_host = {&g_host_vt};

// ---------------- memory stream ----------------
struct Stream {
    Steinberg_IBStreamVtbl *vt;
    std::vector<uint8_t> d;
    size_t pos = 0;
};
static tres CALL s_qi(void *t, const Steinberg_TUID iid, void **o)
{
    if (iid_eq(iid, Steinberg_FUnknown_iid) || iid_eq(iid, Steinberg_IBStream_iid)) {
        *o = t;
        return OK;
    }
    *o = nullptr;
    return Steinberg_kNoInterface;
}
static tres CALL s_read(void *t, void *buf, Steinberg_int32 n, Steinberg_int32 *got)
{
    Stream *s = (Stream *)t;
    size_t k = s->d.size() - s->pos;
    if ((size_t)n < k) k = (size_t)n;
    memcpy(buf, s->d.data() + s->pos, k);
    s->pos += k;
    if (got) *got = (Steinberg_int32)k;
    return OK;
}
static tres CALL s_write(void *t, void *buf, Steinberg_int32 n, Steinberg_int32 *put)
{
    Stream *s = (Stream *)t;
    if (s->pos + (size_t)n > s->d.size()) s->d.resize(s->pos + (size_t)n);
    memcpy(s->d.data() + s->pos, buf, (size_t)n);
    s->pos += (size_t)n;
    if (put) *put = n;
    return OK;
}
static tres CALL s_seek(void *t, Steinberg_int64 p, Steinberg_int32 mode, Steinberg_int64 *res)
{
    Stream *s = (Stream *)t;
    Steinberg_int64 base = mode == 1 ? (Steinberg_int64)s->pos : mode == 2 ? (Steinberg_int64)s->d.size() : 0;
    s->pos = (size_t)(base + p);
    if (res) *res = (Steinberg_int64)s->pos;
    return OK;
}
static tres CALL s_tell(void *t, Steinberg_int64 *p)
{
    *p = (Steinberg_int64)((Stream *)t)->pos;
    return OK;
}
static Steinberg_IBStreamVtbl g_stream_vt = {s_qi, h_ref, h_ref, s_read, s_write, s_seek, s_tell};
static Stream make_stream(const std::vector<uint8_t> &d = {})
{
    Stream s;
    s.vt = &g_stream_vt;
    s.d = d;
    return s;
}
#define IBS(s) ((Steinberg_IBStream *)&(s))

// ---------------- plugin access ----------------
static HMODULE g_lib;
static Steinberg_IPluginFactory *g_fac;
static PtvstTestInfo *(*g_info)();

struct Inst {
    Steinberg_Vst_IComponent *comp = nullptr;
    Steinberg_Vst_IAudioProcessor *proc = nullptr;
    Steinberg_Vst_IEditController *ctrl = nullptr;
};

static Steinberg_TUID g_cid;

static Inst open_inst()
{
    Inst in;
    void *o = nullptr;
    if (g_fac->lpVtbl->createInstance(g_fac, (Steinberg_FIDString)g_cid, (Steinberg_FIDString)Steinberg_Vst_IComponent_iid, &o) != OK) return in;
    in.comp = (Steinberg_Vst_IComponent *)o;
    in.comp->lpVtbl->initialize(in.comp, (Steinberg_FUnknown *)&g_host);
    o = nullptr;
    if (in.comp->lpVtbl->queryInterface(in.comp, Steinberg_Vst_IAudioProcessor_iid, &o) == OK) in.proc = (Steinberg_Vst_IAudioProcessor *)o;
    o = nullptr;
    if (in.comp->lpVtbl->queryInterface(in.comp, Steinberg_Vst_IEditController_iid, &o) == OK) in.ctrl = (Steinberg_Vst_IEditController *)o;
    return in;
}
static void close_inst(Inst &in)
{
    if (in.ctrl) in.ctrl->lpVtbl->release(in.ctrl);
    if (in.proc) in.proc->lpVtbl->release(in.proc);
    if (in.comp) {
        in.comp->lpVtbl->terminate(in.comp);
        in.comp->lpVtbl->release(in.comp);
    }
    in = Inst();
}

// One process call with a transport context. Returns false if output was not silent.
struct Proc {
    float l[4096], r[4096];
    float *ch[2] = {l, r};
    Steinberg_Vst_AudioBusBuffers out{};
    Steinberg_Vst_ProcessContext ctx{};
    Steinberg_Vst_ProcessData d{};
};
static tres run_block(Inst &in, Proc &p, int n, bool playing, double ppq, double tempo, bool silent_check = true)
{
    for (int i = 0; i < n; i++) p.l[i] = p.r[i] = 1.0f;   // plugin must overwrite
    p.out.numChannels = 2;
    p.out.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = p.ch;
    p.ctx.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid |
                  Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid |
                  (playing ? Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying : 0);
    p.ctx.sampleRate = 48000;
    p.ctx.tempo = tempo;
    p.ctx.projectTimeMusic = ppq;
    p.d.processMode = Steinberg_Vst_ProcessModes_kRealtime;
    p.d.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    p.d.numSamples = n;
    p.d.numInputs = 0;
    p.d.numOutputs = 1;
    p.d.outputs = &p.out;
    p.d.processContext = &p.ctx;
    tres r = in.proc->lpVtbl->process(in.proc, &p.d);
    if (silent_check) {
        bool silent = true;
        for (int i = 0; i < n; i++) if (p.l[i] != 0.0f || p.r[i] != 0.0f) silent = false;
        CHECK(silent, "output not silent");
        CHECK(p.out.silenceFlags == 3, "silenceFlags %llu", (unsigned long long)p.out.silenceFlags);
    }
    return r;
}

static void save_bmp(HWND child, int w, int h, const char *name);
static void start_inst(Inst &in)
{
    Steinberg_Vst_SpeakerArrangement st = Steinberg_Vst_SpeakerArr_kStereo;
    CHECK(in.proc->lpVtbl->setBusArrangements(in.proc, nullptr, 0, &st, 1) == OK, "stereo out refused");
    in.comp->lpVtbl->activateBus(in.comp, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput, 0, 1);
    Steinberg_Vst_ProcessSetup su{};
    su.processMode = Steinberg_Vst_ProcessModes_kRealtime;
    su.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    su.maxSamplesPerBlock = 4096;
    su.sampleRate = 48000;
    CHECK(in.proc->lpVtbl->setupProcessing(in.proc, &su) == OK, "setupProcessing");
    CHECK(in.comp->lpVtbl->setActive(in.comp, 1) == OK, "setActive");
    in.proc->lpVtbl->setProcessing(in.proc, 1);
}
static void stop_inst(Inst &in)
{
    in.proc->lpVtbl->setProcessing(in.proc, 0);
    in.comp->lpVtbl->setActive(in.comp, 0);
}

// A pattern with something in every column, used by state and editor.
static ptv::Project demo_project()
{
    ptv::Project p;
    p.name = "Demo";
    p.pattern = 3;
    for (int t = 0; t < 16; t++) {
        ptv::Track &tr = p.pat.track[t];
        tr.length = 31;
        for (int s = t % 4; s < 32; s += 4 + (t % 3)) {
            tr.step[s].note = (int8_t)(36 + (t * 5 + s) % 48);
            tr.step[s].instrument = (uint8_t)t;
            if (s % 3 == 0) tr.step[s].fx[0] = {(uint8_t)(1 + t % 20), (uint8_t)(s * 4)};
            if (s % 5 == 0) tr.step[s].fx[1] = {(uint8_t)(3 + t % 15), (uint8_t)(100 + s)};
        }
        if (t == 2) tr.step[20].note = ptv::kNoteOff;
        if (t == 5) tr.length = 23;      // shorter track
    }
    p.patterns.clear();
    p.patterns[3] = p.pat;
    return p;
}

// ---------------- groups ----------------
static void grp_factory()
{
    Steinberg_PFactoryInfo fi{};
    CHECK(g_fac->lpVtbl->getFactoryInfo(g_fac, &fi) == OK, "getFactoryInfo");
    CHECK(!strcmp(fi.vendor, "Cryptic Bliss"), "vendor '%s'", fi.vendor);
    CHECK(g_fac->lpVtbl->countClasses(g_fac) == 1, "class count");
    Steinberg_PClassInfo ci{};
    CHECK(g_fac->lpVtbl->getClassInfo(g_fac, 0, &ci) == OK, "getClassInfo");
    CHECK(!strcmp(ci.category, "Audio Module Class"), "category '%s'", ci.category);
    CHECK(!strcmp(ci.name, "PTVST"), "name '%s'", ci.name);
    CHECK(g_fac->lpVtbl->getClassInfo(g_fac, 1, &ci) != OK, "class 1 should not exist");
    void *o = nullptr;
    CHECK(g_fac->lpVtbl->queryInterface(g_fac, Steinberg_IPluginFactory2_iid, &o) == OK && o, "IPluginFactory2");
    if (o) {
        Steinberg_IPluginFactory2 *f2 = (Steinberg_IPluginFactory2 *)o;
        Steinberg_PClassInfo2 c2{};
        CHECK(f2->lpVtbl->getClassInfo2(f2, 0, &c2) == OK, "getClassInfo2");
        CHECK(strstr(c2.subCategories, "Instrument") != nullptr, "subCategories '%s'", c2.subCategories);
        CHECK(c2.version[0] != 0, "version empty");
        f2->lpVtbl->release(f2);
    }
    Steinberg_TUID bad = {};
    o = nullptr;
    CHECK(g_fac->lpVtbl->createInstance(g_fac, (Steinberg_FIDString)bad, (Steinberg_FIDString)Steinberg_Vst_IComponent_iid, &o) != OK && !o, "unknown class created");
}

static void grp_process()
{
    Inst in = open_inst();
    CHECK(in.comp && in.proc && in.ctrl, "interfaces missing");
    if (!in.comp || !in.proc) return;
    void *requirements = nullptr;
    CHECK(in.proc->lpVtbl->queryInterface(in.proc, Steinberg_Vst_IProcessContextRequirements_iid, &requirements) == OK &&
          requirements, "process context requirements missing");
    if (requirements) {
        auto *r = (Steinberg_Vst_IProcessContextRequirements *)requirements;
        auto flags = r->lpVtbl->getProcessContextRequirements(r);
        CHECK((flags & Steinberg_Vst_IProcessContextRequirements_Flags_kNeedTempo) &&
              (flags & Steinberg_Vst_IProcessContextRequirements_Flags_kNeedProjectTimeMusic), "tempo requirements");
        r->lpVtbl->release(r);
    }
    CHECK(in.comp->lpVtbl->getBusCount(in.comp, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput) == 9, "audio out buses");
    CHECK(in.comp->lpVtbl->getBusCount(in.comp, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kInput) == 1, "audio in buses");
    CHECK(in.comp->lpVtbl->getBusCount(in.comp, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput) == 1, "event in buses");
    CHECK(in.comp->lpVtbl->getBusCount(in.comp, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kOutput) == 1, "event out buses");
    Steinberg_Vst_BusInfo bi{};
    CHECK(in.comp->lpVtbl->getBusInfo(in.comp, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput, 0, &bi) == OK && bi.channelCount == 2, "bus info");
    Steinberg_Vst_SpeakerArrangement mono = 1;
    CHECK(in.proc->lpVtbl->setBusArrangements(in.proc, nullptr, 0, &mono, 1) != OK, "mono out accepted");
    CHECK(in.proc->lpVtbl->canProcessSampleSize(in.proc, Steinberg_Vst_SymbolicSampleSizes_kSample32) == OK, "32 bit");
    CHECK(in.proc->lpVtbl->canProcessSampleSize(in.proc, Steinberg_Vst_SymbolicSampleSizes_kSample64) != OK, "64 bit claimed");
    start_inst(in);

    // 120 BPM, 48 kHz, 512 samples: rows follow floor(ppq * 4) % 32
    Proc p;
    double ppq = 0;
    int wrong = 0;
    const double per_block = 512.0 / 48000.0 * 120.0 / 60.0;
    for (int b = 0; b < 400; b++) {
        run_block(in, p, 512, true, ppq, 120.0, b < 3);
        int want = (int)((long long)std::floor(ppq * 4 + 1e-9) % 32);
        if (g_info()->last_row != want) wrong++;
        ppq += per_block;
    }
    CHECK(wrong == 0, "%d blocks with a wrong row", wrong);
    CHECK(g_info()->last_playing == 1, "not playing");
    CHECK(std::fabs(g_info()->last_tempo - 120.0) < 1e-9, "tempo %f", g_info()->last_tempo);
    // exact step borders, negative positions (pre-roll) and a loop jump back
    run_block(in, p, 64, true, 2.0, 98.5);
    CHECK(g_info()->last_row == 8, "row at beat 2: %d", g_info()->last_row);
    CHECK(std::fabs(g_info()->last_tempo - 98.5) < 1e-9, "tempo change");
    run_block(in, p, 64, true, 7.999, 98.5);
    CHECK(g_info()->last_row == 31, "row before wrap: %d", g_info()->last_row);
    run_block(in, p, 64, true, 8.0, 98.5);
    CHECK(g_info()->last_row == 0, "row after wrap: %d", g_info()->last_row);
    run_block(in, p, 64, true, -0.25, 98.5);
    CHECK(g_info()->last_row == 31, "row in pre-roll: %d", g_info()->last_row);
    run_block(in, p, 64, false, 3.0, 98.5);
    CHECK(g_info()->last_row == 31 && g_info()->last_playing == 0, "stopped position retained: row %d", g_info()->last_row);
    run_block(in, p, 64, false, 0.0, 120.0);
    CHECK(g_info()->last_row == 31, "host rewind changed stopped position: %d", g_info()->last_row);
    CHECK(std::fabs(g_info()->last_tempo - 120.0) < 1e-9, "stopped host tempo: %.2f", g_info()->last_tempo);
    run_block(in, p, 64, true, 3.0, 120.0);
    CHECK(g_info()->last_row == 12, "restart follows the host position: %d", g_info()->last_row);
    run_block(in, p, 64, true, 3.5, 120.0);
    CHECK(g_info()->last_row == 14, "restart advances with the host: %d", g_info()->last_row);
    run_block(in, p, 64, false, 0.0, 120.0);
    CHECK(g_info()->last_row == 14, "second stop holds: %d", g_info()->last_row);
    // no context at all (some hosts during export setup) and odd block sizes
    p.d.processContext = nullptr;
    CHECK(in.proc->lpVtbl->process(in.proc, &p.d) == OK, "process without context");
    CHECK(run_block(in, p, 1, true, 0.0, 120.0) == OK, "1 sample block");
    CHECK(run_block(in, p, 4096, true, 0.0, 120.0) == OK, "4096 sample block");
    // zero output buses (parameter flush)
    Steinberg_Vst_ProcessData empty{};
    empty.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    CHECK(in.proc->lpVtbl->process(in.proc, &empty) == OK, "process with no buses");
    stop_inst(in);
    close_inst(in);
}

static uint32_t pixel_at(HWND child, int w, int h, int x, int y);
struct TestEvents {
    Steinberg_Vst_IEventListVtbl *vt;
    std::vector<Steinberg_Vst_Event> events;
};
static tres CALL test_event_add(void *t, Steinberg_Vst_Event *e)
{
    ((TestEvents *)t)->events.push_back(*e);
    return OK;
}
static Steinberg_int32 CALL test_event_count(void *t) { return (Steinberg_int32)((TestEvents *)t)->events.size(); }
static tres CALL test_event_get(void *t, Steinberg_int32 i, Steinberg_Vst_Event *e)
{
    auto &v = ((TestEvents *)t)->events;
    if (i < 0 || (size_t)i >= v.size()) return Steinberg_kInvalidArgument;
    *e = v[i]; return OK;
}
static Steinberg_Vst_IEventListVtbl test_events_vt = {
    s_qi, h_ref, h_ref, test_event_count, test_event_get, test_event_add
};
static void grp_audio()
{
    // Generate a local PCM fixture. No user samples or connected devices are touched.
    std::string path = g_out + "\\audio_fixture.wav";
    FILE *f = fopen(path.c_str(), "wb");
    CHECK(f != nullptr, "fixture creation");
    if (!f) return;
    const uint32_t frames = 8192, bytes = frames*2, riff = bytes+36, fmt_size = 16, rate = 44100, byte_rate = 88200;
    const uint16_t pcm = 1, channels = 1, align = 2, bits = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    fwrite(&fmt_size, 4, 1, f); fwrite(&pcm, 2, 1, f); fwrite(&channels, 2, 1, f);
    fwrite(&rate, 4, 1, f); fwrite(&byte_rate, 4, 1, f); fwrite(&align, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
    for (unsigned i = 0; i < frames; ++i) {
        int16_t x = (int16_t)(12000 * std::sin(i * 0.06));
        fwrite(&x, 2, 1, f);
    }
    fclose(f);
    ptv::Project project;
    auto &inst = project.instrument[0];
    inst.active = true; inst.source_path = path; inst.volume = 50; inst.panning = 50;
    inst.end = 65535; inst.bit_depth = 16;
    for (int t = 0; t < 2; ++t) { project.pat.track[t].step[0].note = 48; project.pat.track[t].step[0].instrument = 0; }
    auto &ms = project.pat.track[8].step[0];
    ms.note = 48; ms.instrument = 48; ms.fx[0] = {ptv::ce::FX_MIDI_CHORD, 1};
    Inst in = open_inst();
    Stream state = make_stream(ptv::save_state(project, ptv::EditorPrefs{}));
    CHECK(in.comp->lpVtbl->setState(in.comp, IBS(state)) == OK, "audio state");
    start_inst(in);
    in.comp->lpVtbl->activateBus(in.comp, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput, 1, 1);
    float l[512]{}, r[512]{}, al[512]{}, ar[512]{};
    float *main_ch[] = {l,r}, *aux_ch[] = {al,ar};
    Steinberg_Vst_AudioBusBuffers buses[2]{};
    buses[0].numChannels = buses[1].numChannels = 2;
    buses[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32 = main_ch;
    buses[1].Steinberg_Vst_AudioBusBuffers_channelBuffers32 = aux_ch;
    Steinberg_Vst_ProcessContext ctx{};
    ctx.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying |
                Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid |
                Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid;
    ctx.tempo = 120; ctx.sampleRate = 48000;
    TestEvents events{&test_events_vt, {}};
    Steinberg_Vst_ProcessData d{};
    d.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    d.numSamples = 512; d.numOutputs = 2; d.outputs = buses; d.processContext = &ctx;
    d.outputEvents = (Steinberg_Vst_IEventList *)&events;
    CHECK(in.proc->lpVtbl->process(in.proc, &d) == OK, "audio process");
    double main_energy = 0, aux_energy = 0;
    for (int i = 0; i < 512; ++i) { main_energy += l[i]*l[i]; aux_energy += al[i]*al[i]; }
    CHECK(main_energy > 0 && aux_energy > 0, "main %.3f aux %.3f", main_energy, aux_energy);
    {   // every track on its own output: Main, Track 2 to 8, Track 1
        ptv::Project all;
        for (int t = 0; t < 8; ++t) {
            all.instrument[t] = inst;
            auto &step = all.pat.track[t].step[0]; step.note = 48; step.instrument = (uint8_t)t;
            all.mix[t].volume = (uint8_t)(30 + t*10);   // told apart by their level
        }
        const auto audio = Steinberg_Vst_MediaTypes_kAudio; const auto output = Steinberg_Vst_BusDirections_kOutput;
        static float buf[9][2][512]; double got[9]{}, alone[8]{};
        // only: this track's output alone is on, -1 = all of them, -2 = none
        auto play = [&](int only, double (&energy)[9]) {
            Inst x = open_inst();
            Stream st = make_stream(ptv::save_state(all, ptv::EditorPrefs{}));
            CHECK(x.comp->lpVtbl->setState(x.comp, IBS(st)) == OK, "tracks state");
            Steinberg_Vst_SpeakerArrangement arr[9]; for (auto &a : arr) a = Steinberg_Vst_SpeakerArr_kStereo;
            CHECK(x.proc->lpVtbl->setBusArrangements(x.proc, nullptr, 0, arr, 9) == OK, "nine outputs refused");
            start_inst(x);
            float *chan[9][2]; Steinberg_Vst_AudioBusBuffers bus[9]{};
            for (int b = 0; b < 9; ++b) {
                int track = b == 8 ? 0 : b;
                if (b) x.comp->lpVtbl->activateBus(x.comp, audio, output, b, only == -1 || only == track);
                for (int c = 0; c < 2; ++c) { chan[b][c] = buf[b][c]; for (float &v : buf[b][c]) v = 9; }
                bus[b].numChannels = 2; bus[b].Steinberg_Vst_AudioBusBuffers_channelBuffers32 = chan[b];
            }
            Steinberg_Vst_ProcessContext at = ctx; at.projectTimeMusic = 0;
            Steinberg_Vst_ProcessData pd{};
            pd.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
            pd.numSamples = 512; pd.numOutputs = 9; pd.outputs = bus; pd.processContext = &at;
            CHECK(x.proc->lpVtbl->process(x.proc, &pd) == OK, "tracks process");
            for (int b = 0; b < 9; ++b) {
                energy[b] = 0; for (float v : buf[b][0]) energy[b] += v*v;
                CHECK((bus[b].silenceFlags == 3) == (energy[b] == 0), "output %d: silence flags %llu, energy %.3f", b, (unsigned long long)bus[b].silenceFlags, energy[b]);
            }
            close_inst(x);
        };
        play(-1, got);
        CHECK(got[0] == 0, "all tracks on their own: main %.3f", got[0]);
        for (int t = 0; t < 8; ++t) {
            double one[9]; play(t, one);
            int b = t ? t : 8; alone[t] = one[b];
            CHECK(one[0] > 0 && one[b] > 0 && std::fabs(one[b]-got[b]) < 1e-6*got[b], "track %d: main %.3f own %.3f, with all %.3f", t+1, one[0], one[b], got[b]);
            for (int o = 1; o < 9; ++o) if (o != b) CHECK(one[o] == 0, "track %d also on output %d", t+1, o);
            if (t) CHECK(alone[t] > alone[t-1]*1.02, "track %d is not on its output: %.3f after %.3f", t+1, alone[t], alone[t-1]);
            Steinberg_Vst_BusInfo info{}; char want[16], name[16]{}; snprintf(want, sizeof want, "Track %d", t+1);
            in.comp->lpVtbl->getBusInfo(in.comp, audio, output, b, &info);
            CHECK(info.busType == Steinberg_Vst_BusTypes_kMain && !(info.flags & Steinberg_Vst_BusInfo_BusFlags_kDefaultActive), "output %d: type %d, flags %u", b, (int)info.busType, (unsigned)info.flags);
            for (int i = 0; i < 15 && info.name[i]; ++i) name[i] = (char)info.name[i];
            CHECK(!strcmp(name, want), "output %d is called '%s', not '%s'", b, name, want);
        }
        play(-2, got);
        CHECK(got[0] > 0, "no extra outputs: main %.3f", got[0]);
        for (int b = 1; b < 9; ++b) CHECK(got[b] == 0, "output %d is off: %.3f", b, got[b]);
    }
    CHECK(events.events.size() == 3, "chord note-ons %zu", events.events.size());
    ctx.state &= ~Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
    ctx.projectTimeMusic = 0;
    in.proc->lpVtbl->process(in.proc, &d);
    CHECK(events.events.size() == 6, "chord note-offs %zu", events.events.size());
    Steinberg_IPlugView *view = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 1600, 900, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(view && view->lpVtbl->attached(view, parent, "HWND") == OK, "transport editor");
    HWND child = GetWindow(parent, GW_CHILD);
    ctx.state |= Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
    ctx.projectTimeMusic = 2;
    in.proc->lpVtbl->process(in.proc, &d);
    CHECK(g_info()->last_row == 8, "audio restart follows the host: %d", g_info()->last_row);
    ctx.projectTimeMusic = 4;
    in.proc->lpVtbl->process(in.proc, &d);
    pixel_at(child, 1520, 820, 0, 0); // observe playing before the stop
    ctx.state &= ~Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
    ctx.projectTimeMusic = 0;
    in.proc->lpVtbl->process(in.proc, &d);
    pixel_at(child, 1520, 820, 0, 0);
    CHECK(g_info()->cursor_row == 16, "stopped cursor %d", g_info()->cursor_row);
    // Started in the PTVST window: from step 1, whatever position the stopped host reports.
    auto space = [&]() { view->lpVtbl->onKeyDown(view, ' ', 7, 0); view->lpVtbl->onKeyUp(view, ' ', 7, 0); };
    auto block = [&](bool play, double ppq) {
        if (play) ctx.state |= Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
        else ctx.state &= ~Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying;
        ctx.projectTimeMusic = ppq;
        in.proc->lpVtbl->process(in.proc, &d);
    };
    view->lpVtbl->onKeyDown(view, 0, 45, 0);      // mixer: the meters of the playing tracks move, then fall back
    pixel_at(child, 1520, 820, 0, 0);
    SendMessageW(child, WM_TIMER, 1, 0);
    pixel_at(child, 1520, 820, 0, 0);
    save_bmp(child, 1520, 820, "mixer_playing.bmp");
    auto green = [&]() {                          // green pixels: only the meters have them here
        int n = 0;
        for (int y = 90; y < 640; y += 4) { COLORREF c = pixel_at(child, 1520, 820, 40, y); n += GetGValue(c) > 120 && GetRValue(c) < 120; }
        return n;
    };
    int loud = green();
    for (int i = 0; i < 60; ++i) SendMessageW(child, WM_TIMER, 1, 0);
    CHECK(loud > 20 && green() == 0, "mixer meter: %d lit points, later %d", loud, green());
    view->lpVtbl->onKeyDown(view, 0, 40, 0);      // pattern
    space(); block(false, 5);
    CHECK(g_info()->last_playing == 1 && g_info()->last_row == 0, "window start: playing %d row %d", g_info()->last_playing, g_info()->last_row);
    for (int i = 0; i < 12; ++i) block(false, 5);
    CHECK(g_info()->last_row == 1, "window start runs on its own: %d", g_info()->last_row);
    // The host starts meanwhile: it takes over, at its position.
    block(true, 5);
    CHECK(g_info()->last_playing == 1 && g_info()->last_row == 20, "host takes over: %d", g_info()->last_row);
    // Space while the host runs: PTVST pauses, then joins again where the host is.
    space(); block(true, 5.5);
    CHECK(g_info()->last_playing == 0, "space did not pause");
    space(); block(true, 6);
    CHECK(g_info()->last_playing == 1 && g_info()->last_row == 24, "rejoin at the host position: %d", g_info()->last_row);
    block(false, 6);
    CHECK(g_info()->last_playing == 0, "local playback came back after the host stopped");
    view->lpVtbl->removed(view); view->lpVtbl->release(view); DestroyWindow(parent);
    stop_inst(in); close_inst(in);
    DeleteFileA(path.c_str());
}

static void grp_state()
{
    Inst in = open_inst();
    if (!in.comp) { CHECK(false, "no instance"); return; }
    // fresh state loads into the model library too
    Stream s0 = make_stream();
    CHECK(in.comp->lpVtbl->getState(in.comp, IBS(s0)) == OK, "getState fresh");
    ptv::Project pr;
    ptv::EditorPrefs ep;
    CHECK(ptv::load_state(pr, ep, s0.d.data(), s0.d.size()), "fresh state unreadable");
    CHECK(pr.trackCount == 16 && pr.pat.length() == 32, "fresh defaults %d %d", pr.trackCount, pr.pat.length());
    {   // new projects start at 80; track volumes of states before 0.24 were percent and keep their loudness
        for (const ptv::TrackMix &m : pr.mix) CHECK(m.volume == 80 && m.pan == 50 && !m.mute && !m.solo, "new track at %d", m.volume);
        ptv::Project old = pr, back;
        const uint8_t before[] = {100, 0, 50, 76}, after[] = {86, 0, 71, 80};
        for (int i = 0; i < 4; i++) old.mix[i].volume = before[i];
        std::vector<uint8_t> d = ptv::save_state(old, ep);
        CHECK(ptv::load_state(back, ep, d.data(), d.size()) && back.mix[0].volume == 100 && back.mix[2].volume == 50, "volumes changed on the way");
        d.resize(d.size()-4);
        CHECK(ptv::load_state(back, ep, d.data(), d.size()), "older state");
        for (int i = 0; i < 4; i++) CHECK(back.mix[i].volume == after[i], "old volume %d became %d", before[i], back.mix[i].volume);
    }
    // round trip of a filled project
    ptv::Project demo = demo_project();
    ptv::EditorPrefs pref;
    pref.width = 1500;
    pref.height = 900;
    pref.zoom = 18;
    std::vector<uint8_t> blob = ptv::save_state(demo, pref);
    Stream s1 = make_stream(blob);
    CHECK(in.comp->lpVtbl->setState(in.comp, IBS(s1)) == OK, "setState demo");
    Stream s2 = make_stream();
    CHECK(in.comp->lpVtbl->getState(in.comp, IBS(s2)) == OK, "getState demo");
    CHECK(s2.d == blob, "round trip differs (%zu vs %zu bytes)", s2.d.size(), blob.size());
    // garbage and truncated data are refused and change nothing
    Stream bad = make_stream({'X', 'Y', 'Z', '1', 2, 3});
    CHECK(in.comp->lpVtbl->setState(in.comp, IBS(bad)) != OK, "garbage accepted");
    std::vector<uint8_t> cut(blob.begin(), blob.begin() + (long)(blob.size() / 2));
    Stream half = make_stream(cut);
    CHECK(in.comp->lpVtbl->setState(in.comp, IBS(half)) != OK, "truncated accepted");
    Stream s3 = make_stream();
    in.comp->lpVtbl->getState(in.comp, IBS(s3));
    CHECK(s3.d == blob, "refused state changed the project");
    // controller state calls are harmless on the single component
    Stream s4 = make_stream();
    CHECK(in.ctrl->lpVtbl->getState(in.ctrl, IBS(s4)) == OK, "controller getState");
    s2.pos = 0;
    CHECK(in.ctrl->lpVtbl->setComponentState(in.ctrl, IBS(s2)) == OK, "setComponentState");
    close_inst(in);
}

// ---- editor ----
static void save_bmp(HWND child, int w, int h, const char *name)
{
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HDC sdc = GetDC(nullptr);
    HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC dc = CreateCompatibleDC(sdc);
    HGDIOBJ old = SelectObject(dc, bmp);
    SendMessageW(child, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
    GdiFlush();
    std::string path = g_out + "\\" + name;
    FILE *f = fopen(path.c_str(), "wb");
    if (f) {
        BITMAPFILEHEADER fh{};
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof fh + sizeof bi.bmiHeader;
        fh.bfSize = fh.bfOffBits + (DWORD)(w * h * 4);
        fwrite(&fh, sizeof fh, 1, f);
        fwrite(&bi.bmiHeader, sizeof bi.bmiHeader, 1, f);
        fwrite(bits, (size_t)w * h * 4, 1, f);
        fclose(f);
    }
    SelectObject(dc, old);
    DeleteDC(dc);
    DeleteObject(bmp);
    ReleaseDC(nullptr, sdc);
}
static void view_size(Steinberg_IPlugView *v, int w, int h)
{
    Steinberg_ViewRect r{0, 0, w, h};
    v->lpVtbl->checkSizeConstraint(v, &r);
    v->lpVtbl->onSize(v, &r);
}
static void key(HWND child, int vk) { SendMessageW(child, WM_KEYDOWN, (WPARAM)vk, 0); }

// Paints the editor into a bitmap and returns the color at x, y as 0xRRGGBB.
static uint32_t pixel_at(HWND child, int w, int h, int x, int y)
{
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HDC sdc = GetDC(nullptr);
    HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HDC dc = CreateCompatibleDC(sdc);
    HGDIOBJ old = SelectObject(dc, bmp);
    SendMessageW(child, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
    GdiFlush();
    uint32_t c = ((uint32_t *)bits)[y * w + x] & 0xFFFFFF;   // BGRA in memory = 0x00RRGGBB
    SelectObject(dc, old);
    DeleteDC(dc);
    DeleteObject(bmp);
    ReleaseDC(nullptr, sdc);
    return c;
}

static void grp_editor()
{
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    std::vector<uint8_t> blob = ptv::save_state(demo_project(), ptv::EditorPrefs());
    Stream s = make_stream(blob);
    in.comp->lpVtbl->setState(in.comp, IBS(s));
    start_inst(in);

    CHECK(in.ctrl->lpVtbl->createView(in.ctrl, "other") == nullptr, "unknown view name");
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    CHECK(v != nullptr, "createView");
    if (!v) { close_inst(in); return; }
    CHECK(v->lpVtbl->isPlatformTypeSupported(v, "HWND") == Steinberg_kResultTrue, "HWND support");
    CHECK(v->lpVtbl->isPlatformTypeSupported(v, "NSView") != Steinberg_kResultTrue, "NSView claimed");
    CHECK(v->lpVtbl->canResize(v) == Steinberg_kResultTrue, "canResize");
    Steinberg_ViewRect r{};
    v->lpVtbl->getSize(v, &r);
    CHECK(r.right == 1520 && r.bottom == 820, "default size %d x %d", r.right, r.bottom);
    Steinberg_ViewRect tiny{0, 0, 10, 10};
    v->lpVtbl->checkSizeConstraint(v, &tiny);
    CHECK(tiny.right >= 480 && tiny.bottom >= 320, "min size %d x %d", tiny.right, tiny.bottom);

    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(v->lpVtbl->attached(v, parent, "HWND") == OK, "attached");
    HWND child = GetWindow(parent, GW_CHILD);
    CHECK(child != nullptr, "no child window");
    CHECK(g_info()->windows_alive == 1, "windows alive %d", g_info()->windows_alive);

    // sizes: more space = more rows / tracks, never stretched fonts
    struct { int w, h; const char *name; } sz[] = {
        {1280, 720, "editor_1280x720.bmp"}, {800, 480, "editor_800x480.bmp"}, {1920, 1080, "editor_1920x1080.bmp"}};
    int rows[3] = {}, tracks[3] = {}, font[3] = {}, tops[3] = {};
    for (int i = 0; i < 3; i++) {
        view_size(v, sz[i].w, sz[i].h);
        RECT cr;
        GetClientRect(child, &cr);
        CHECK(cr.right == sz[i].w && cr.bottom == sz[i].h, "child size %ld x %ld", cr.right, cr.bottom);
        save_bmp(child, sz[i].w, sz[i].h, sz[i].name);
        rows[i] = g_info()->vis_rows;
        tracks[i] = g_info()->vis_tracks;
        font[i] = g_info()->font_px;
        tops[i] = g_info()->top;
    }
    // 32 steps fit at 1280 x 720 and 1920 x 1080: shown from step 1. At 800 x 480 the
    // cursor (step 1) is in the middle like on the Tracker.
    for (int i = 0; i < 3; ++i)
        CHECK(tops[i] == (rows[i] >= 32 ? 0 : -(rows[i] / 2)), "top %d rows %d", tops[i], rows[i]);
    CHECK(tracks[2] > 0 && tracks[2] <= 16, "1920 wide shows %d tracks", tracks[2]);
    CHECK(tracks[1] < tracks[0] && tracks[0] <= tracks[2], "tracks %d %d %d", tracks[0], tracks[1], tracks[2]);
    CHECK(rows[1] < rows[0] && rows[0] < rows[2], "rows %d %d %d", rows[0], rows[1], rows[2]);
    CHECK(font[1] <= font[0] && font[0] <= font[2], "font %d %d %d", font[0], font[1], font[2]);
    Steinberg_ViewRect r2{};
    v->lpVtbl->getSize(v, &r2);
    CHECK(r2.right == 1920 && r2.bottom == 1080, "getSize after onSize");

    // cursor: 4 x right = next track, down, tab, page down, end
    view_size(v, 1280, 720);
    for (int i = 0; i < 4; i++) key(child, VK_RIGHT);
    save_bmp(child, 1280, 720, "editor_cursor.bmp");
    CHECK(g_info()->cursor_track == 1 && g_info()->cursor_col == 0, "cursor after right: %d/%d", g_info()->cursor_track, g_info()->cursor_col);
    key(child, VK_DOWN);
    key(child, VK_DOWN);
    key(child, VK_UP);
    save_bmp(child, 1280, 720, "editor_cursor.bmp");
    CHECK(g_info()->cursor_row == 1, "cursor row %d", g_info()->cursor_row);
    key(child, VK_NEXT);
    key(child, VK_NEXT);
    key(child, VK_NEXT);
    save_bmp(child, 1280, 720, "editor_cursor.bmp");
    CHECK(g_info()->cursor_row == 31, "page down clamps to 31: %d", g_info()->cursor_row);
    key(child, VK_HOME);
    for (int i = 0; i < 20; i++) key(child, VK_TAB);
    save_bmp(child, 1280, 720, "editor_cursor.bmp");
    CHECK(g_info()->cursor_track == 15 && g_info()->cursor_row == 0, "tab to last track: %d row %d", g_info()->cursor_track, g_info()->cursor_row);
    CHECK(g_info()->first_track + g_info()->vis_tracks == 16, "last track scrolled into view (first %d, %d visible)", g_info()->first_track, g_info()->vis_tracks);
    save_bmp(child, 1280, 720, "editor_last_track.bmp");
    // back to track 1 (shift+tab needs GetKeyState, so left arrows)
    for (int i = 0; i < 15 * 4; i++) key(child, VK_LEFT);
    save_bmp(child, 1280, 720, "editor_cursor.bmp");
    CHECK(g_info()->cursor_track == 0 && g_info()->cursor_col == 0, "back to track 1: %d/%d", g_info()->cursor_track, g_info()->cursor_col);
    // click: second visible track, instrument column, two rows below the middle
    {
        const PtvstTestInfo &i0 = *g_info();
        int x = i0.num_w + i0.track_w + i0.cell_pad + 5 * i0.char_w;
        int y = i0.grid_top + (2 - i0.top) * i0.row_h + i0.row_h / 2;
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        save_bmp(child, 1280, 720, "editor_click.bmp");
        CHECK(g_info()->cursor_track == 1 && g_info()->cursor_col == 1 && g_info()->cursor_row == 2,
              "click went to track %d col %d row %d", g_info()->cursor_track, g_info()->cursor_col, g_info()->cursor_row);
        // wheel down 3 notches
        SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)(-3 * WHEEL_DELTA)), MAKELPARAM(x, y));
        save_bmp(child, 1280, 720, "editor_click.bmp");
        CHECK(g_info()->cursor_row == 5, "wheel: row %d", g_info()->cursor_row);
        // click in the header or the row numbers changes nothing
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(2, y));
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, g_info()->grid_top - 2));   // track header
        save_bmp(child, 1280, 720, "editor_click.bmp");
        CHECK(g_info()->cursor_track == 1 && g_info()->cursor_row == 5, "click outside moved the cursor");
    }

    // record mode: Esc toggles a red frame around the tracker field
    {
        int fx = 1, fy = g_info()->grid_top + 3 * g_info()->row_h;
        CHECK(g_info()->rec == 0, "rec on at start");
        uint32_t off = pixel_at(child, 1280, 720, fx, fy);
        key(child, VK_ESCAPE);
        uint32_t on = pixel_at(child, 1280, 720, fx, fy);
        save_bmp(child, 1280, 720, "editor_rec.bmp");
        CHECK(g_info()->rec == 1, "Esc did not switch rec on");
        CHECK(on == 0xcd1818, "frame color %06x", on);
        CHECK(pixel_at(child, 1280, 720, 1279, fy) == 0xcd1818, "right edge not red");
        CHECK(pixel_at(child, 1280, 720, 640, g_info()->grid_top - g_info()->row_h) == 0xcd1818, "top edge not red");
        CHECK(off != 0xcd1818, "frame already there before Esc");
        key(child, VK_ESCAPE);
        uint32_t again = pixel_at(child, 1280, 720, fx, fy);
        CHECK(g_info()->rec == 0 && again == off, "second Esc did not remove the frame: rec %d, %06x vs %06x", g_info()->rec, again, off);
    }
    // keys from the host through IPlugView::onKeyDown (VST3 key codes)
    {
        int col = g_info()->cursor_col, row = g_info()->cursor_row;
        CHECK(v->lpVtbl->onKeyDown(v, 0, 13, 0) == Steinberg_kResultTrue, "onKeyDown right refused");
        CHECK(v->lpVtbl->onKeyDown(v, 0, 14, 0) == Steinberg_kResultTrue, "onKeyDown down refused");
        pixel_at(child, 1280, 720, 0, 0);
        CHECK(g_info()->cursor_col == col + 1 && g_info()->cursor_row == row + 1, "onKeyDown moved to col %d row %d", g_info()->cursor_col, g_info()->cursor_row);
        v->lpVtbl->onKeyDown(v, 0, 11, 0);
        v->lpVtbl->onKeyDown(v, 0, 12, 0);
        pixel_at(child, 1280, 720, 0, 0);
        CHECK(g_info()->cursor_col == col && g_info()->cursor_row == row, "left/up back: col %d row %d", g_info()->cursor_col, g_info()->cursor_row);
        CHECK(v->lpVtbl->onKeyDown(v, 0, 6, 0) == Steinberg_kResultTrue, "onKeyDown Esc");
        pixel_at(child, 1280, 720, 0, 0);
        CHECK(g_info()->rec == 1, "Esc through onKeyDown");
        v->lpVtbl->onKeyDown(v, 0, 6, 0);
        CHECK(v->lpVtbl->onKeyDown(v, 0, 99, 0) == Steinberg_kResultFalse, "unknown key taken");
    }
    {   // F1 to F9 before the host sees them, only while the editor has the keyboard
        auto host_gets = [&](HWND to, WPARAM vk) {
            bool seen = false;
            PostMessageW(to, WM_KEYDOWN, vk, 1); PostMessageW(to, WM_KEYUP, vk, 0xC0000001);
            MSG m; while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { if (m.message == WM_KEYDOWN) seen = true; else DispatchMessageW(&m); }
            pixel_at(child, 1280, 720, 0, 0);
            return seen;
        };
        SetFocus(child);
        CHECK(!host_gets(child, VK_F6) && g_info()->screen != 0, "F6: screen %d", g_info()->screen);
        CHECK(!host_gets(child, VK_F1) && g_info()->screen == 0, "F1: screen %d", g_info()->screen);
        CHECK(host_gets(child, VK_F11), "F11 stays with the host");
        HWND apart = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        SetFocus(apart);
        CHECK(host_gets(apart, VK_F6) && g_info()->screen == 0, "F6 in another window: screen %d", g_info()->screen);
        DestroyWindow(apart);
        SetFocus(child);
    }
    // focus: taken from the bare frame window, not from a frame with other controls
    {
        SetFocus(parent);
        SendMessageW(child, WM_TIMER, 1, 0);
        CHECK(GetFocus() == child, "focus not taken from the frame (focus %p)", (void *)GetFocus());
        HWND other = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 10, 10, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
        SetFocus(parent);
        SendMessageW(child, WM_TIMER, 1, 0);
        CHECK(GetFocus() == parent, "focus taken from a frame with other children");
        DestroyWindow(other);
    }
    // playing: playhead in the middle, step 6 (row 5)
    Proc p;
    run_block(in, p, 256, true, 5.0 / 4.0, 120.0);
    CHECK(g_info()->last_row == 5, "row %d", g_info()->last_row);
    save_bmp(child, 1280, 720, "editor_playing.bmp");
    run_block(in, p, 256, false, 0.0, 120.0);

    CHECK(v->lpVtbl->removed(v) == OK, "removed");
    CHECK(g_info()->windows_alive == 0, "window left after removed: %d", g_info()->windows_alive);
    // attach again (hosts do this when the window is reopened)
    CHECK(v->lpVtbl->attached(v, parent, "HWND") == OK, "attached again");
    CHECK(g_info()->windows_alive == 1, "windows alive %d", g_info()->windows_alive);
    v->lpVtbl->removed(v);
    v->lpVtbl->release(v);
    CHECK(g_info()->views_alive == 0, "views alive %d", g_info()->views_alive);
    // release without removed() must not leak the window
    v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    v->lpVtbl->attached(v, parent, "HWND");
    v->lpVtbl->release(v);
    CHECK(g_info()->windows_alive == 0 && g_info()->views_alive == 0, "leak after release without removed");
    // a host like Studio One: the editor in a pane, the host's own controls beside it, the focus on the outer window
    {
        HINSTANCE me = GetModuleHandleW(nullptr);
        HWND root = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"host", WS_POPUP | WS_VISIBLE, -4000, 0, 1300, 800, nullptr, nullptr, me, nullptr);
        HWND field = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE, 0, 0, 200, 20, root, nullptr, me, nullptr);
        HWND pane = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 30, 1280, 720, root, nullptr, me, nullptr);
        v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
        CHECK(v->lpVtbl->attached(v, pane, "HWND") == OK, "attached to a pane");
        HWND ed = GetWindow(pane, GW_CHILD);
        auto tick = [&] { SendMessageW(ed, WM_TIMER, 1, 0); };
        SetFocus(field); tick();
        CHECK(GetFocus() == field, "focus taken from a text field of the host");
        SetFocus(root); tick();
        CHECK(GetFocus() == ed, "focus not taken after opening (focus %p)", (void *)GetFocus());
        Sleep(1100); tick();
        SetFocus(root); tick();
        CHECK(GetFocus() == root, "focus taken again long after opening");
        v->lpVtbl->onFocus(v, 1); tick();
        CHECK(GetFocus() == ed, "focus not taken after onFocus");
        v->lpVtbl->onFocus(v, 1); v->lpVtbl->onFocus(v, 0);
        SetFocus(root); tick();
        CHECK(GetFocus() == root, "focus taken after onFocus(false)");
        v->lpVtbl->removed(v);
        v->lpVtbl->release(v);
        DestroyWindow(root);
    }
    // the editor size is part of the saved state
    Stream st = make_stream();
    in.comp->lpVtbl->getState(in.comp, IBS(st));
    ptv::Project pr;
    ptv::EditorPrefs ep;
    CHECK(ptv::load_state(pr, ep, st.d.data(), st.d.size()) && ep.width == 1280 && ep.height == 720, "editor size not saved: %d x %d", ep.width, ep.height);
    DestroyWindow(parent);
    stop_inst(in);
    close_inst(in);
}

// ---- Tracker files (ce_format, project_io), no plugin needed ----
static std::vector<uint8_t> file_bytes(const std::wstring &path)
{
    std::vector<uint8_t> d;
    FILE *f = _wfopen(path.c_str(), L"rb");
    if (!f) return d;
    uint8_t b[65536];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) d.insert(d.end(), b, b + n);
    fclose(f);
    return d;
}
static std::vector<std::wstring> dir_list(const std::wstring &pattern, bool dirs)
{
    std::vector<std::wstring> r;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return r;
    do {
        bool isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (isdir == dirs && wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) r.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return r;
}
// An old style pattern file (version <= 5, 6 bytes a step) with 8 tracks.
static std::vector<uint8_t> old_pattern(int version, int length)
{
    std::vector<uint8_t> d(ptv::ce::k8TracksV5, 0);
    d[0] = 'K'; d[1] = 'S'; d[2] = 2;
    for (int i = 0; i < 4; i++) d[8 + i] = (uint8_t)version;
    d[12] = (uint8_t)(ptv::ce::k8TracksV5 & 255);
    d[13] = (uint8_t)(ptv::ce::k8TracksV5 >> 8);
    for (int t = 0; t < 8; t++) {
        uint8_t *tr = d.data() + ptv::ce::kTracksOffset + t * (1 + 128 * 6);
        tr[0] = (uint8_t)(length - 1);
        for (int s = 0; s < 128; s++) tr[1 + s * 6] = 0xFF;     // empty note
    }
    return d;
}
static uint8_t *old_step(std::vector<uint8_t> &d, int t, int s) { return d.data() + ptv::ce::kTracksOffset + t * (1 + 128 * 6) + 1 + s * 6; }

static void grp_files()
{
    using namespace ptv;
    char b[8];
    // ---- step text, as the CE pattern editor shows it ----
    struct { uint8_t type, value; const char *want; } fx[] = {
        {0, 0, "----"}, {ce::FX_VOLUME, 100, "V100"}, {ce::FX_PANNING, 0, "P-50"}, {ce::FX_TEMPO, 60, "T120"},
        {ce::FX_TEMPO, 4, "TSTP"}, {ce::FX_REVERSE_PLAYBACK, 1, "r<<<"}, {ce::FX_REVERSE_PLAYBACK, 0, "r>>>"},
        {ce::FX_ROLL, 13, "Rv 4"}, {ce::FX_ROLL, 5, "R  6"}, {ce::FX_CHANCE, 101, "C GL"}, {ce::FX_CHANCE, 103, "C1:1"},
        {ce::FX_CHANCE, 50, "C 50"}, {ce::FX_CHANCE, 145, "CS21"}, {ce::FX_MIDI_CHORD, 1, "0 27"}, {ce::FX_ARP, 6, "A/ 1"},
        {ce::FX_MICROTUNING, 99, "M  0"}, {ce::FX_TUNE, 0, "U-24"}, {ce::FX_SAMPLE_SLICE, 0, "S  1"},
        {ce::FX_AMP_ENV, 0x1F, "w 1F"}, {ce::FX_BREAK_PATTERN, 1, "xBRK"}, {ce::FX_VOLUME_LFO, 9, "g  1"},
        {ce::FX_FILTER_LFO, 0, "j128"}, {ce::FX_OFF, 0, "!OFF"}, {ce::FX_SEND_CC_A, 127, "a127"}, {200, 5, "----"}};
    for (auto &f : fx) {
        ce::fx_text(Fx{f.type, f.value}, b);
        CHECK(!strcmp(b, f.want), "fx %u/%u: '%s', want '%s'", f.type, f.value, b, f.want);
    }
    Step st;
    struct { int8_t note; uint8_t instr; const char *n, *i; } steps[] = {
        {48, 0, "C4", "01"}, {61, 47, "C#5", "48"}, {-1, 48, "---", "M01"}, {-1, 63, "---", "M16"}, {-1, 64, "---", "S1"},
        {kNoteOff, 5, "OFF", "--"}, {kNoteOffCut, 5, "CUT", "--"}, {kNoteOffFade, 5, "FAD", "--"}, {-1, 3, "---", "--"},
        {0, 9, "C0", "10"}, {120, 50, "C10", "M03"}};
    for (auto &x : steps) {
        st.note = x.note;
        st.instrument = x.instr;
        char n[5], i[4];
        ce::note_text(st, n);
        ce::instr_text(st, i);
        CHECK(!strcmp(n, x.n) && !strcmp(i, x.i), "step %d/%u: '%s' '%s', want '%s' '%s'", x.note, x.instr, n, i, x.n, x.i);
    }
    // ---- volume conversion of old files (float maths like the CE) ----
    CHECK(ce::volume_1117_to_1118(0) == 0 && ce::volume_1117_to_1118(100) == 51 && ce::volume_1117_to_1118(1) == 10,
          "1117->1118: %u %u %u", ce::volume_1117_to_1118(0), ce::volume_1117_to_1118(100), ce::volume_1117_to_1118(1));
    CHECK(ce::volume_1300_to_1302(1) == 1 && ce::volume_1300_to_1302(100) == 100 && ce::volume_1300_to_1302(0) == 0,
          "1300->1302: %u %u", ce::volume_1300_to_1302(1), ce::volume_1300_to_1302(100));

    // ---- pattern files ----
    uint8_t modes[kInstruments];
    for (uint8_t &m : modes) m = ce::kPlayModeUnknown;
    modes[3] = ce::kPlayModeBeatSlice;
    std::string err;
    Pattern p;
    {   // version 1: volume FX converted twice, beat slice notes shifted, MIDI tracks cleared
        std::vector<uint8_t> d = old_pattern(1, 16);
        uint8_t *s0 = old_step(d, 0, 0);
        s0[0] = 48; s0[1] = 0; s0[2] = ce::FX_VOLUME; s0[3] = 100; s0[4] = ce::FX_PANNING; s0[5] = 77;
        uint8_t *s1 = old_step(d, 1, 2);
        s1[0] = 60; s1[1] = 3;                                   // beat slice instrument
        uint8_t *s2 = old_step(d, 1, 3);
        s2[0] = 5; s2[1] = 3;                                    // shifted below 0: clamped
        uint8_t *s3 = old_step(d, 2, 4);
        s3[0] = 60; s3[1] = 4;                                   // not beat slice
        uint8_t *s4 = old_step(d, 3, 20);                        // past the track end: untouched
        s4[0] = 50; s4[1] = 0; s4[2] = ce::FX_VOLUME; s4[3] = 100;
        uint8_t *s5 = old_step(d, 4, 0);                         // MIDI instrument: untouched
        s5[0] = 50; s5[1] = 50; s5[2] = ce::FX_VOLUME; s5[3] = 100;
        CHECK(ce::read_pattern(d.data(), d.size(), 24, modes, p, err), "v1 pattern: %s", err.c_str());
        const Step &a = p.track[0].step[0];
        uint8_t want = ce::volume_1300_to_1302(ce::volume_1117_to_1118(100));
        CHECK(a.note == 48 && a.fx[0].type == ce::FX_VOLUME && a.fx[0].value == want && a.fx[1].value == 77,
              "v1 volume fx: %u (want %u)", a.fx[0].value, want);
        CHECK(want == 52 || want == 51, "51 -> 1302: %u", want);
        CHECK(a.volume == -1 && a.micromove == -1, "v5->v6 defaults");
        CHECK(p.track[1].step[2].note == 48 && p.track[1].step[3].note == 0, "beat slice shift: %d %d", p.track[1].step[2].note, p.track[1].step[3].note);
        CHECK(p.track[2].step[4].note == 60, "non beat slice moved: %d", p.track[2].step[4].note);
        CHECK(p.track[3].step[20].fx[0].value == 100, "step past the end converted");
        CHECK(p.track[4].step[0].fx[0].value == 100, "MIDI instrument converted");
        bool midi_empty = true;
        for (int t = 8; t < 16; t++) {
            if (p.track[t].length != 15) midi_empty = false;
            for (int s = 0; s < 128; s++)
                if (p.track[t].step[s].note != kNoteEmpty || p.track[t].step[s].fx[0].type) midi_empty = false;
        }
        CHECK(midi_empty, "tracks 9-16 not cleared");
        CHECK(p.length() == 16 && p.track[7].length == 15, "length %d", p.length());
        // no CRC at the end (4 bytes shorter) is fine for old files, other sizes are not
        CHECK(ce::read_pattern(d.data(), d.size() - 4, 24, modes, p, err), "v1 without CRC: %s", err.c_str());
        CHECK(!ce::read_pattern(d.data(), d.size() - 5, 24, modes, p, err), "odd size accepted");
        d[13] = 0;
        CHECK(!ce::read_pattern(d.data(), d.size(), 24, modes, p, err), "wrong header size accepted");
        CHECK(!ce::read_pattern(d.data(), 10, 24, modes, p, err), "10 bytes accepted");
    }
    {   // version 4: no FX conversion, no beat slice shift
        std::vector<uint8_t> d = old_pattern(4, 32);
        uint8_t *s0 = old_step(d, 0, 0);
        s0[0] = 60; s0[1] = 3; s0[2] = ce::FX_VOLUME; s0[3] = 80;
        CHECK(ce::read_pattern(d.data(), d.size(), 24, modes, p, err), "v4: %s", err.c_str());
        CHECK(p.track[0].step[0].note == 60 && p.track[0].step[0].fx[0].value == 80, "v4 changed: %d %u",
              p.track[0].step[0].note, p.track[0].step[0].fx[0].value);
    }
    {   // version 6 round trip, then a 12 track file: tracks 13-16 cleared
        Pattern q;
        for (int t = 0; t < 16; t++) {
            q.track[t].length = (uint8_t)(10 + t);
            q.track[t].step[t].note = (int8_t)(30 + t);
            q.track[t].step[t].instrument = (uint8_t)(t * 3);
            q.track[t].step[t].fx[1] = {ce::FX_GLIDE, (uint8_t)t};
            q.track[t].step[t].volume = (int8_t)(t * 5);
            q.track[t].step[t].micromove = (int8_t)t;
        }
        std::vector<uint8_t> d = ce::write_pattern(q);
        CHECK(d.size() == ce::k16Tracks, "v6 size %zu", d.size());
        CHECK(ce::read_pattern(d.data(), d.size(), 24, modes, p, err), "v6: %s", err.c_str());
        CHECK(!memcmp(&p, &q, sizeof p), "v6 round trip differs");
        std::vector<uint8_t> d12(d.begin(), d.begin() + ce::k12Tracks);
        d12[12] = (uint8_t)(ce::k12Tracks & 255);
        d12[13] = (uint8_t)(ce::k12Tracks >> 8);
        CHECK(ce::read_pattern(d12.data(), d12.size(), 24, modes, p, err), "12 tracks: %s", err.c_str());
        CHECK(p.track[11].step[11].note == 41 && p.track[12].step[12].note == kNoteEmpty && p.track[12].length == 10,
              "12 track file: %d %d %d", p.track[11].step[11].note, p.track[12].step[12].note, p.track[12].length);
        std::vector<uint8_t> big(ce::k16Tracks + 1, 0);
        CHECK(!ce::read_pattern(big.data(), big.size(), 24, modes, p, err), "too long accepted");
    }
    {   // project.mt: the newest layout written by hand
        std::vector<uint8_t> d(16 + 2304 + 4, 0);
        d[0] = 'M'; d[1] = 'T'; d[8] = 18;
        d[12] = (uint8_t)(d.size() & 255);
        d[13] = (uint8_t)(d.size() >> 8);
        d[16] = 4; d[17] = 2; d[18] = 9;                          // song 4 2 9
        float tempo = 87.5f;
        memcpy(&d[272 + 176], &tempo, 4);
        d[272 + 4] = 2;                                           // actual pattern
        d[272 + 7] = 36;                                          // root note
        d[272 + 1000] = 7;                                        // patternDiv: every 8
        d[272 + 1789] = 1;                                        // 8 tracks
        memcpy(&d[272 + 792 + 21], "bass", 4);
        memcpy(&d[272 + 1267 + 8], "synth", 5);
        memcpy(&d[272 + 1792], "Hand made", 9);
        ce::ProjectInfo pi;
        CHECK(ce::read_project_file(d.data(), d.size(), pi, err), "project v18: %s", err.c_str());
        CHECK(pi.tempo == 87.5f && pi.actual_pattern == 2 && pi.root_note == 36 && pi.step_div == 8 && pi.track_count == 8,
              "project values %.1f %d %d %d %d", pi.tempo, pi.actual_pattern, pi.root_note, pi.step_div, pi.track_count);
        CHECK(pi.song.size() == 3 && pi.song[2] == 9, "song %zu", pi.song.size());
        CHECK(pi.track_name[0] == "Track 1" && pi.track_name[1] == "bass" && pi.track_name[9] == "synth" && pi.track_name[10] == "Midi 11",
              "names '%s' '%s' '%s' '%s'", pi.track_name[0].c_str(), pi.track_name[1].c_str(), pi.track_name[9].c_str(), pi.track_name[10].c_str());
        CHECK(pi.name == "Hand made", "name '%s'", pi.name.c_str());
        d[8] = 9;                                                 // old file: values reset like the CE
        CHECK(ce::read_project_file(d.data(), d.size(), pi, err) && pi.root_note == 24 && pi.step_div == 4 && pi.track_count == 16 &&
              pi.track_name[9] == "Midi 10", "old project defaults %d %d %d", pi.root_note, pi.step_div, pi.track_count);
        d[0] = 'X';
        CHECK(!ce::read_project_file(d.data(), d.size(), pi, err), "bad id accepted");
    }

    // ---- the real sample projects (read only) ----
    char envdir[MAX_PATH] = {};
    GetEnvironmentVariableA("PTVST_TEST_PROJECTS", envdir, MAX_PATH);
    if (!envdir[0] || GetFileAttributesA(envdir) == INVALID_FILE_ATTRIBUTES) {
        printf("  (no sample projects: set PTVST_TEST_PROJECTS)\n");
        return;
    }
    std::wstring root = from_utf8(envdir);
    int projects = 0, pattern_files = 0, exact = 0;
    for (const std::wstring &name : dir_list(root + L"\\*", true)) {
        std::wstring dir = root + L"\\" + name;
        if (GetFileAttributesW((dir + L"\\project.mt").c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        Project pr;
        LoadReport rep;
        bool ok = load_project_folder(dir, pr, rep, err);
        std::string n8 = to_utf8(name);
        CHECK(ok, "%s: %s", n8.c_str(), err.c_str());
        if (!ok) continue;
        projects++;
        std::vector<std::wstring> files = dir_list(dir + L"\\patterns\\pattern_*.mtp", false);
        CHECK(rep.patterns == (int)files.size() && rep.problems.empty(), "%s: %d of %zu patterns, %zu problems%s%s", n8.c_str(),
              rep.patterns, files.size(), rep.problems.size(), rep.problems.empty() ? "" : ": ", rep.problems.empty() ? "" : rep.problems[0].c_str());
        CHECK(pr.name == n8 && pr.trackCount == 16 && pr.patterns.count(pr.pattern), "%s: name '%s' tracks %d pattern %d",
              n8.c_str(), pr.name.c_str(), pr.trackCount, pr.pattern);
        CHECK(rep.instruments > 0, "%s: no instruments", n8.c_str());
        // version 4 files need no translation: every field must equal the file bytes
        for (const std::wstring &f : files) {
            pattern_files++;
            std::vector<uint8_t> d = file_bytes(dir + L"\\patterns\\" + f);
            if (d.size() < 16 || d[8] != 4) continue;
            int num = _wtoi(f.c_str() + 8);
            const Pattern &pt = pr.patterns[num];
            bool same = true;
            for (int t = 0; t < 8; t++) {
                uint8_t *tr = d.data() + ce::kTracksOffset + t * (1 + 128 * 6);
                if (pt.track[t].length != (tr[0] > 127 ? 127 : tr[0])) same = false;
                for (int s = 0; s < 128; s++) {
                    const uint8_t *x = tr + 1 + s * 6;
                    const Step &y = pt.track[t].step[s];
                    if ((uint8_t)y.note != x[0] || y.instrument != x[1] || y.fx[0].type != x[2] || y.fx[0].value != x[3] ||
                        y.fx[1].type != x[4] || y.fx[1].value != x[5])
                        same = false;
                }
            }
            for (int t = 8; t < 16; t++)
                if (pt.track[t].length != pt.track[0].length || pt.track[t].step[0].note != kNoteEmpty) same = false;
            CHECK(same, "%s: %s differs from the file", n8.c_str(), to_utf8(f).c_str());
            exact++;
        }
        if (n8 == "Isobutane - Fifuci")
            CHECK(pr.track_name[0] == "tape" && pr.track_name[1] == "bass" && pr.track_name[7] == "fifi", "Isobutane names '%s'", pr.track_name[0].c_str());
        if (n8 == "Arcologies - Ask The Stars")
            CHECK(pr.tempo == 174.0f && pr.song.size() == 35 && pr.song[0] == 22, "Arcologies %.1f %zu", pr.tempo, pr.song.size());
    }
    CHECK(projects > 0, "no projects found in %s", envdir);
    printf("  %d sample projects, %d pattern files, %d compared byte by byte\n", projects, pattern_files, exact);
}

// ---- opening a project in the editor ----
static void grp_project()
{
    char envdir[MAX_PATH] = {};
    GetEnvironmentVariableA("PTVST_TEST_PROJECTS", envdir, MAX_PATH);
    std::wstring root = ptv::from_utf8(envdir);
    std::wstring dir = root + L"\\Isobutane - Fifuci";
    if (!envdir[0] || GetFileAttributesW((dir + L"\\project.mt").c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("  (no sample projects: set PTVST_TEST_PROJECTS)\n");
        return;
    }
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    start_inst(in);
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    v->lpVtbl->attached(v, parent, "HWND");
    HWND child = GetWindow(parent, GW_CHILD);
    view_size(v, 1920, 1080);
    PtvstTestInfo *ti = g_info();
    int opened = ti->opened, failed = ti->open_failed;

    // a folder without project.mt: refused, nothing changes
    wcscpy(ti->open_dir, root.c_str());
    CHECK(v->lpVtbl->onKeyDown(v, 'o', 0, 4) == Steinberg_kResultTrue, "Ctrl+O refused");
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->open_failed == failed + 1 && ti->opened == opened, "bad folder: opened %d failed %d", ti->opened, ti->open_failed);
    CHECK(ti->pattern == 1, "pattern after a failed open: %d", ti->pattern);

    // the real project
    ptv::Project want;
    ptv::LoadReport rep;
    std::string err;
    CHECK(ptv::load_project_folder(dir, want, rep, err), "load: %s", err.c_str());
    wcsncpy(ti->open_dir, dir.c_str(), 259);
    v->lpVtbl->onKeyDown(v, 'o', 0, 4);
    save_bmp(child, 1920, 1080, "editor_project.bmp");
    CHECK(ti->opened == opened + 1, "project not opened");
    CHECK(ti->pattern == want.pattern && ti->track_count == 16, "shows pattern %d (want %d), %d tracks", ti->pattern, want.pattern, ti->track_count);
    // next / previous pattern (Ctrl+PgDn / Ctrl+PgUp)
    int first = ti->pattern;
    int next = first + 1;
    v->lpVtbl->onKeyDown(v, 0, 16, 4);
    save_bmp(child, 1920, 1080, "editor_project_next.bmp");
    CHECK(ti->pattern == next && next != first, "next pattern %d (want %d)", ti->pattern, next);
    v->lpVtbl->onKeyDown(v, 0, 15, 4);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->pattern == first, "previous pattern %d (want %d)", ti->pattern, first);
    // the audio thread loops over the length of the pattern shown
    Proc p;
    run_block(in, p, 64, true, (want.pat.length() + 1) / 4.0, 120.0);
    CHECK(ti->last_row == 1, "row %d for length %d (one step after the loop)", ti->last_row, want.pat.length());
    run_block(in, p, 64, false, 0, 120.0);
    // everything is in the saved state
    Stream st = make_stream();
    in.comp->lpVtbl->getState(in.comp, IBS(st));
    ptv::Project pr;
    ptv::EditorPrefs ep;
    CHECK(ptv::load_state(pr, ep, st.d.data(), st.d.size()), "state unreadable");
    CHECK(pr.name == want.name && pr.patterns.size() == want.patterns.size() && pr.pattern == first && pr.song == want.song &&
              pr.track_name[0] == "tape" && pr.tempo == want.tempo && pr.instrument[0].sample == want.instrument[0].sample,
          "state: '%s' %zu patterns, pattern %d", pr.name.c_str(), pr.patterns.size(), pr.pattern);
    bool same = true;
    for (auto &kv : want.patterns)
        if (!pr.patterns.count(kv.first) || memcmp(&pr.patterns[kv.first], &kv.second, sizeof(ptv::Pattern))) same = false;
    CHECK(same, "patterns in the state differ");
    // a second instance gets it back through setState
    Inst in2 = open_inst();
    st.pos = 0;
    CHECK(in2.comp->lpVtbl->setState(in2.comp, IBS(st)) == OK, "setState with a project");
    Stream st2 = make_stream();
    in2.comp->lpVtbl->getState(in2.comp, IBS(st2));
    CHECK(st2.d == st.d, "state round trip differs (%zu vs %zu bytes)", st2.d.size(), st.d.size());
    close_inst(in2);

    v->lpVtbl->removed(v);
    v->lpVtbl->release(v);
    DestroyWindow(parent);
    stop_inst(in);
    close_inst(in);
}

// ---------------- menus: FILE, EDIT, PREFERENCES ----------------
static void click_rect(HWND child, const int r[4])
{
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM((r[0] + r[2]) / 2, (r[1] + r[3]) / 2));
    SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM((r[0] + r[2]) / 2, (r[1] + r[3]) / 2));
}

// Index of the menu entry with this text in the last paint, -1 if none
static int menu_entry(PtvstTestInfo *ti, const char *text)
{
    for (int i = 0; i < ti->menu_count; i++)
        if (!strcmp(ti->menu_item_text[i], text)) return i;
    return -1;
}

static std::string settings_file()
{
    char dir[MAX_PATH] = {};
    GetEnvironmentVariableA("PTVST_SETTINGS_DIR", dir, MAX_PATH);
    FILE *f = fopen((std::string(dir) + "\\settings.ini").c_str(), "r");
    if (!f) return "";
    std::string s;
    char b[256];
    while (fgets(b, sizeof b, f)) s += b;
    fclose(f);
    return s;
}

static void grp_menu()
{
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    start_inst(in);
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    v->lpVtbl->attached(v, parent, "HWND");
    HWND child = GetWindow(parent, GW_CHILD);
    view_size(v, 1920, 1080);
    PtvstTestInfo *ti = g_info();
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == -1 && ti->mbar[0][2] > ti->mbar[0][0] && ti->mbar[1][0] >= ti->mbar[0][2] &&
              ti->mbar[2][0] >= ti->mbar[1][2] && ti->mbar[3][0] >= ti->mbar[2][2] &&
              ti->hardware_menu[0] >= ti->mbar[3][2],
          "menu titles %d-%d %d-%d %d-%d", ti->mbar[0][0], ti->mbar[0][2], ti->mbar[1][0], ti->mbar[1][2], ti->mbar[2][0], ti->mbar[2][2]);

    // FILE: a click opens it; no project folder yet: reload and show are greyed
    click_rect(child, ti->mbar[0]);
    save_bmp(child, 1920, 1080, "editor_menu_file.bmp");
    CHECK(ti->menu_open == 0 && ti->menu_count == 8 && menu_entry(ti, "Import") == menu_entry(ti, "Show project folder")+1 && menu_entry(ti, "Export") == menu_entry(ti, "Import")+1, "FILE: open %d, %d entries", ti->menu_open, ti->menu_count);
    int e_open = menu_entry(ti, "Open project..."), e_reload = menu_entry(ti, "Reload project");
    CHECK(e_open >= 0 && (ti->menu_item_flags[e_open] & 1) && e_reload >= 0 && !(ti->menu_item_flags[e_reload] & 1),
          "FILE entries: open %d reload %d", e_open, e_reload);
    // sliding over EDIT switches menus
    SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM((ti->mbar[1][0] + ti->mbar[1][2]) / 2, (ti->mbar[1][1] + ti->mbar[1][3]) / 2));
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == 1 && ti->menu_count == 12, "EDIT: open %d, %d entries", ti->menu_open, ti->menu_count);
    int e_undo = menu_entry(ti, "Undo"), e_rec = menu_entry(ti, "Record mode");
    CHECK(e_undo >= 0 && !(ti->menu_item_flags[e_undo] & 1) && e_rec >= 0 && !(ti->menu_item_flags[e_rec] & 2), "EDIT: undo %d rec %d", e_undo, e_rec);
    save_bmp(child, 1920, 1080, "editor_menu_edit.bmp");
    // choosing an entry closes the menu and does it
    int rec = ti->rec;
    if (e_rec >= 0) click_rect(child, ti->menu_item[e_rec]);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == -1 && ti->rec == !rec, "Record mode from the menu: open %d rec %d", ti->menu_open, ti->rec);
    click_rect(child, ti->mbar[1]);
    pixel_at(child, 1920, 1080, 0, 0);
    e_rec = menu_entry(ti, "Record mode");
    CHECK(e_rec >= 0 && (ti->menu_item_flags[e_rec] & 2), "Record mode not checked");
    // a greyed entry does nothing and the menu stays
    if (e_undo >= 0) click_rect(child, ti->menu_item[e_undo]);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == 1, "greyed entry closed the menu");
    // Esc closes the menu only; the next Esc is record mode again
    key(child, VK_ESCAPE);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == -1 && ti->rec == !rec, "Esc on the menu: open %d rec %d", ti->menu_open, ti->rec);
    key(child, VK_ESCAPE);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->rec == rec, "Esc after the menu");

    // a click elsewhere only closes the menu
    click_rect(child, ti->mbar[0]);
    int row = ti->cursor_row;
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ti->num_w + 40, ti->grid_top + ti->row_h * 5 + 2));
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == -1 && ti->cursor_row == row, "click outside: open %d row %d (was %d)", ti->menu_open, ti->cursor_row, row);

    // keys: right/left go through the menus, down + Enter chooses
    click_rect(child, ti->mbar[0]);
    key(child, VK_RIGHT);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == 1, "Right: %d", ti->menu_open);
    key(child, VK_LEFT);
    key(child, VK_LEFT);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == 4, "Left twice: %d", ti->menu_open);
    key(child, VK_RIGHT);                     // FILE again
    int failed = ti->open_failed;
    GetCurrentDirectoryW(259, ti->open_dir);   // no project here
    key(child, VK_DOWN); key(child, VK_DOWN); // New project, then Open project
    key(child, VK_RETURN);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(ti->menu_open == -1 && ti->open_failed == failed + 1, "Down + Enter: open %d failed %d", ti->menu_open, ti->open_failed - failed);
    ti->open_dir[0] = 0;

    // EDIT > Preferences: font size and zoom, Tracker settings (saved in settings.ini)
    auto paint = [&]() { pixel_at(child, 1920, 1080, 0, 0); };
    auto open_prefs = [&](int tab) {
        click_rect(child, ti->mbar[1]); paint();
        int e = menu_entry(ti, "Preferences...");
        CHECK(e >= 0, "Preferences entry");
        if (e >= 0) click_rect(child, ti->menu_item[e]);
        paint();
        CHECK(ti->prefs && ti->prefs_tab == 0 && ti->menu_open == -1, "Preferences: open %d page %d", ti->prefs, ti->prefs_tab);
        if (tab) { click_rect(child, ti->prefs_tab_rect[tab]); paint(); CHECK(ti->prefs_tab == tab, "page %d", ti->prefs_tab); }
    };
    auto line = [&](const char *t) { for (int i = 0; i < ti->prefs_count; i++) if (!strcmp(ti->prefs_text[i], t)) return i; return -1; };
    auto pick = [&](const char *field, const char *entry) {
        int l = line(field);
        CHECK(l >= 0, "no field %s", field);
        if (l < 0) return;
        click_rect(child, ti->prefs_item[l]); paint();
        for (int i = 0; i < ti->sub_count; i++) if (!strcmp(ti->sub_item_text[i], entry)) {
            click_rect(child, ti->sub_item[i]); paint();
            CHECK(ti->prefs && ti->sub_open < 0 && !strcmp(ti->prefs_value[line(field)], entry), "%s shows '%s'", field, ti->prefs_value[line(field)]);
            return;
        }
        CHECK(false, "no entry %s in %s", entry, field);
    };
    open_prefs(0);
    CHECK(ti->prefs_count == 2 && ti->prefs_tab_rect[1][2] == 0, "Display: %d fields, no Audio page in the plugin", ti->prefs_count);
    CHECK(!strcmp(ti->prefs_value[line("Font size")], "18 px"), "font '%s'", ti->prefs_value[line("Font size")]);
    pick("Display zoom", "100 %");
    pick("Font size", "16 px");
    CHECK(ti->font_px == 16, "font %d after 16 px", ti->font_px);
    pick("Display zoom", "150 %");
    CHECK(ti->font_px == 24 && settings_file().find("display_zoom=150") != std::string::npos, "150 %% of 16 px: %d", ti->font_px);
    save_bmp(child, 1920, 1080, "prefs_display.bmp");
    v->lpVtbl->onKeyDown(v, 0, 43, 4);              // Ctrl + the numpad plus: one px more, before the zoom
    paint();
    CHECK(ti->font_px == 26 || ti->font_px == 24, "Ctrl++ at 150 %%: %d", ti->font_px);
    pick("Font size", "16 px");
    pick("Display zoom", "200 %");
    save_bmp(child, 1920, 1080, "prefs_200.bmp");
    CHECK(ti->font_px > 24 && ti->font_px <= 32 && ti->prefs_box[2] <= 1920 && ti->prefs_box[3] <= 1080, "200 %%: %d px, window to %d,%d", ti->font_px, ti->prefs_box[2], ti->prefs_box[3]);
    pick("Font size", "Automatic");
    pick("Display zoom", "100 %");
    // keys: the first line, its list, the next choice
    key(child, VK_ESCAPE); paint();
    CHECK(!ti->prefs, "Esc closes the Preferences");
    open_prefs(0);
    key(child, VK_DOWN); key(child, VK_RETURN); paint();
    CHECK(ti->sub_open > 0 && ti->sub_count == 6 && (ti->sub_item_flags[1] & 2), "list by keys: %d entries", ti->sub_count);
    key(child, VK_DOWN); key(child, VK_RETURN); paint();
    CHECK(ti->sub_open < 0 && settings_file().find("display_zoom=125") != std::string::npos, "chosen by keys");
    pick("Display zoom", "100 %");
    pick("Font size", "18 px");
    int cursor = ti->cursor_row;
    key(child, VK_DOWN); key(child, 'Z'); paint();
    CHECK(ti->cursor_row == cursor && ti->prefs, "keys stay in the Preferences");
    key(child, VK_RIGHT); paint();
    CHECK(ti->prefs_tab == 2, "Right goes to the next page: %d", ti->prefs_tab);
    int l_pads = line("Light pads when pressed");
    CHECK(l_pads >= 0 && (ti->prefs_flags[l_pads] & 2), "pads not checked");
    if (l_pads >= 0) click_rect(child, ti->prefs_item[l_pads]);
    paint();
    CHECK(settings_file().find("pad_feedback=0") != std::string::npos && !(ti->prefs_flags[l_pads] & 2), "settings.ini: '%s'", settings_file().c_str());
    save_bmp(child, 1920, 1080, "prefs_general.bmp");
    if (l_pads >= 0) click_rect(child, ti->prefs_item[l_pads]);
    CHECK(settings_file().find("pad_feedback=1") != std::string::npos, "settings.ini after the second click");
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ti->num_w + 40, 1000));
    SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(ti->num_w + 40, 1000));
    paint();
    CHECK(!ti->prefs && ti->cursor_row == cursor, "a click beside closes only");

    // Length in the title bar: typing, dragging, undo; TRACK > Steps per pattern
    auto project = [&]() { Stream o = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(o)); ptv::Project p; ptv::EditorPrefs e; ptv::load_state(p, e, o.d.data(), o.d.size()); return p; };
    auto length = [&](int want) { ptv::Project p = project(); for (const ptv::Track &t : p.pat.track) if (t.length + 1 != want) return false; return true; };
    auto type = [&](const char *t) { click_rect(child, ti->btn_length); for (; *t; t++) key(child, *t); };
    const int before = project().pat.length();
    type("48"); paint();
    CHECK(length(before), "changed while typing");
    save_bmp(child, 1920, 1080, "length_typing.bmp");
    key(child, VK_RETURN); paint();
    CHECK(length(48), "typed 48: %d", project().pat.length());
    type("7"); key(child, VK_ESCAPE); CHECK(length(48), "Esc keeps the length");
    type("999"); key(child, VK_RETURN); CHECK(length(128), "at most 128");
    type("0"); key(child, VK_RETURN); CHECK(length(128), "0 is no length");
    v->lpVtbl->onKeyDown(v, 'z', 0, 4); v->lpVtbl->onKeyDown(v, 'z', 0, 4); paint();
    int x = (ti->btn_length[0] + ti->btn_length[2]) / 2, y = (ti->btn_length[1] + ti->btn_length[3]) / 2;
    CHECK(project().pat.length() == before || project().pat.length() == 48, "undo: %d", project().pat.length());
    type("40"); key(child, VK_RETURN);
    Sleep(1600);                                     // later than that is a new undo step
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    for (int k = 1; k <= 10; k++) SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x, y - 4*k));
    SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(x, y - 40)); paint();
    CHECK(length(50), "dragged up by 40 px: %d", project().pat.length());
    v->lpVtbl->onKeyDown(v, 'z', 0, 4);
    CHECK(length(40), "one drag is one undo step: %d", project().pat.length());
    click_rect(child, ti->mbar[3]); paint();
    CHECK(ti->menu_open == 3 && menu_entry(ti, "Song mixdown...") == ti->menu_count - 1, "TRACK menu, nothing behind Song mixdown");
    int e_steps = menu_entry(ti, "Steps per pattern");
    if (e_steps >= 0) click_rect(child, ti->menu_item[e_steps]);
    save_bmp(child, 1920, 1080, "track_menu.bmp");
    CHECK(ti->sub_count == 6 && !strcmp(ti->sub_item_text[1], "32"), "steps: %d entries", ti->sub_count);
    click_rect(child, ti->sub_item[1]); paint();
    CHECK(length(32) && ti->menu_open == -1, "32 from the menu: %d", project().pat.length());

    // TRACK > Steps after a note
    auto after_note = [&](const char *want) {
        click_rect(child, ti->mbar[3]); paint();
        int e = menu_entry(ti, "Steps after a note");
        CHECK(e >= 0, "steps after a note missing");
        if (e < 0) return;
        click_rect(child, ti->menu_item[e]); paint();
        CHECK(ti->sub_count == 9, "steps after a note: %d entries", ti->sub_count);
        for (int i = 0; i < ti->sub_count; i++) if (!strcmp(ti->sub_item_text[i], want)) { click_rect(child, ti->sub_item[i]); break; }
        paint();
    };
    auto play_note = [&](char c) { v->lpVtbl->onKeyDown(v, (Steinberg_char16)c, 0, 0); v->lpVtbl->onKeyUp(v, (Steinberg_char16)c, 0, 0); paint(); return ti->cursor_row; };
    if (!ti->rec) key(child, VK_ESCAPE);
    key(child, VK_HOME); paint();
    while (ti->cursor_col) { key(child, VK_LEFT); paint(); }
    CHECK(play_note('x') == 1, "one step after a note as before: %d", ti->cursor_row);
    {   // the same in the title bar: typed, wheel, dragged
        auto saved = [&](const char *want) { return settings_file().find(want) != std::string::npos; };
        auto type_step = [&](const char *t, int end) { click_rect(child, ti->btn_step); for (; *t; t++) key(child, *t); key(child, end); paint(); };
        type_step("8", VK_RETURN); CHECK(saved("edit_step=8\n") || saved("edit_step=8\r"), "typed 8");
        type_step("0", VK_RETURN); CHECK(saved("edit_step=0"), "0 stays on the step");
        type_step("99", VK_RETURN); CHECK(saved("edit_step=16"), "at most 16");
        type_step("3", VK_ESCAPE); CHECK(saved("edit_step=16"), "Esc keeps it");
        const int sx = (ti->btn_step[0] + ti->btn_step[2]) / 2, sy = (ti->btn_step[1] + ti->btn_step[3]) / 2;
        POINT q = {sx, sy}; ClientToScreen(child, &q);
        SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, -2*WHEEL_DELTA), MAKELPARAM(q.x, q.y)); CHECK(saved("edit_step=14"), "wheel");
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(sx, sy)); SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(sx, sy + 36));
        SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(sx, sy + 36)); paint(); CHECK(saved("edit_step=11"), "dragged");
    }
    after_note("4");
    save_bmp(child, 1920, 1080, "edit_step.bmp");
    CHECK(settings_file().find("edit_step=4") != std::string::npos, "settings.ini: '%s'", settings_file().c_str());
    key(child, VK_HOME); paint();
    CHECK(play_note('x') == 4 && play_note('x') == 8 && project().pat.track[ti->cursor_track].step[4].note >= 0, "four steps after a note: %d", ti->cursor_row);
    v->lpVtbl->onKeyDown(v, '+', 0, 1);
    CHECK(play_note('x') == 13, "Shift + : five steps: %d", ti->cursor_row);
    key(child, VK_END); paint();
    CHECK(play_note('x') == 31, "stays at the end: %d", ti->cursor_row);
    after_note("0 (stay)");
    v->lpVtbl->onKeyDown(v, '-', 0, 1);
    key(child, VK_HOME); paint();
    CHECK(play_note('x') == 0, "0 stays: %d", ti->cursor_row);
    after_note("1");
    key(child, VK_ESCAPE); paint();
    // FILE > Reload project, with a real project: the pattern shown stays
    char envdir[MAX_PATH] = {};
    GetEnvironmentVariableA("PTVST_TEST_PROJECTS", envdir, MAX_PATH);
    std::wstring dir = ptv::from_utf8(envdir) + L"\\Isobutane - Fifuci";
    if (envdir[0] && GetFileAttributesW((dir + L"\\project.mt").c_str()) != INVALID_FILE_ATTRIBUTES) {
        wcsncpy(ti->open_dir, dir.c_str(), 259);
        v->lpVtbl->onKeyDown(v, 'o', 0, 4);
        v->lpVtbl->onKeyDown(v, 0, 16, 4);    // next pattern
        pixel_at(child, 1920, 1080, 0, 0);
        int pattern = ti->pattern, opened = ti->opened;
        click_rect(child, ti->mbar[0]);
        pixel_at(child, 1920, 1080, 0, 0);
        int e_rl = menu_entry(ti, "Reload project");
        CHECK(e_rl >= 0 && (ti->menu_item_flags[e_rl] & 1), "Reload greyed with a project");
        if (e_rl >= 0) click_rect(child, ti->menu_item[e_rl]);
        pixel_at(child, 1920, 1080, 0, 0);
        CHECK(ti->opened == opened + 1 && ti->pattern == pattern, "reload: opened %d, pattern %d (was %d)", ti->opened - opened, ti->pattern, pattern);
        CHECK(v->lpVtbl->onKeyDown(v, 'r', 0, 4) == Steinberg_kResultTrue && ti->opened == opened + 2, "Ctrl+R");
    } else {
        printf("  (no sample projects: reload not tested)\n");
    }

    v->lpVtbl->removed(v);
    v->lpVtbl->release(v);
    DestroyWindow(parent);
    stop_inst(in);
    close_inst(in);
}

// ---------------- Tracker screens: Instrument Parameters, Sample Loader ----------------
static void put16(std::vector<uint8_t> &d, size_t at, uint16_t v) { d[at] = (uint8_t)v; d[at + 1] = (uint8_t)(v >> 8); }
static void put32(std::vector<uint8_t> &d, size_t at, uint32_t v) { for (int k = 0; k < 4; k++) d[at + k] = (uint8_t)(v >> (8 * k)); }
static void putf(std::vector<uint8_t> &d, size_t at, float f) { uint32_t u; memcpy(&u, &f, 4); put32(d, at, u); }

// A .pti as the Tracker writes it: header, strInstrument (size bytes), CRC, then extra bytes of sample data
static std::vector<uint8_t> make_pti(int version, uint16_t size, size_t extra, bool crc = true)
{
    std::vector<uint8_t> d(16 + size + (crc ? 4 : 0) + extra, 0);
    d[0] = 'T'; d[1] = 'I'; put16(d, 2, 1);
    for (int k = 8; k < 12; k++) d[k] = (uint8_t)version;
    put16(d, 12, size);
    const size_t b = 16;
    d[b + 0] = 1;
    memcpy(&d[b + 5], "kick.wav", 8);
    d[b + 60] = 1;
    put16(d, b + 62, 100); put16(d, b + 64, 200); put16(d, b + 66, 300); put16(d, b + 68, 65535);
    putf(d, b + 244, 0.5f); putf(d, b + 248, 2.15f);
    d[b + 252] = 1; d[b + 253] = 1; d[b + 254] = (uint8_t)(int8_t)-12; d[b + 255] = 25;
    d[b + 256] = 50; put16(d, b + 258, 7); put16(d, b + 260, 75); d[b + 262] = 40;
    if (size > 360) d[b + 360] = 3;
    if (size > 368) { d[b + 368] = 60; d[b + 369] = 10; d[b + 370] = 12; }
    return d;
}

static void write_bytes(const std::wstring &path, const std::vector<uint8_t> &d)
{
    FILE *f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    fwrite(d.data(), 1, d.size(), f);
    fclose(f);
}

// A WAV file: fmt (plain or extensible), a LIST chunk before the data, frames of silence
static std::vector<uint8_t> make_wav(int rate, int bits, int channels, int frames, int format, bool extensible)
{
    std::vector<uint8_t> d;
    auto s = [&](const char *t) { d.insert(d.end(), t, t + 4); };
    auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; k++) d.push_back((uint8_t)(v >> (8 * k))); };
    auto u16 = [&](uint16_t v) { d.push_back((uint8_t)v); d.push_back((uint8_t)(v >> 8)); };
    s("RIFF"); u32(0); s("WAVE");
    s("fmt "); u32(extensible ? 40 : 16);
    u16(extensible ? 0xFFFE : (uint16_t)format); u16((uint16_t)channels); u32((uint32_t)rate);
    u32((uint32_t)(rate * channels * bits / 8)); u16((uint16_t)(channels * bits / 8)); u16((uint16_t)bits);
    if (extensible) { u16(22); u16((uint16_t)bits); u32(3); u16((uint16_t)format); for (int k = 0; k < 14; k++) d.push_back(0); }
    s("LIST"); u32(5); s("INFO"); d.push_back(0); d.push_back(0);   // odd size: one pad byte
    uint32_t n = (uint32_t)(frames * channels * bits / 8);
    s("data"); u32(n);
    d.insert(d.end(), n, 0);
    uint32_t riff = (uint32_t)d.size() - 8;
    for (int k = 0; k < 4; k++) d[4 + k] = (uint8_t)(riff >> (8 * k));
    return d;
}

static void grp_tools()
{
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    ptv::Project p = demo_project();
    p.instrument[0].active = true;
    p.pat.track[0].step[0].note = 48;
    Stream initial = make_stream(ptv::save_state(p, ptv::EditorPrefs{}));
    in.comp->lpVtbl->setState(in.comp, IBS(initial));
    start_inst(in);
    auto *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(v && v->lpVtbl->attached(v, parent, "HWND") == OK, "tools editor");
    HWND child = GetWindow(parent, GW_CHILD);
    view_size(v, 1920, 1080);
    PtvstTestInfo *ti = g_info();
    auto state = [&]() {
        Stream s = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(s));
        ptv::Project q; ptv::EditorPrefs e; ptv::load_state(q, e, s.d.data(), s.d.size()); return q;
    };
    for (int i=0; i<4; ++i) {
        CHECK(v->lpVtbl->onKeyDown(v, 0, 44+i, 0) == Steinberg_kResultTrue, "F%d", i+5);
        pixel_at(child, 1920, 1080, 0, 0);
        CHECK(ti->screen == 6+i && ti->tool_count > 0, "screen %d fields %d", ti->screen, ti->tool_count);
    }
    using namespace ptv::tools;
    static const int none[4]{};
    auto paint = [&]() { pixel_at(child, 1920, 1080, 0, 0); };
    auto field = [&](int kind, int index = 0) -> const int * {
        paint();
        for (int i = 0; i < ti->tool_count; ++i) if (ti->tool_kind[i] == kind && ti->tool_index[i] == index) return ti->tool_rect[i];
        CHECK(false, "field %d/%d missing on screen %d", kind, index, ti->screen);
        return none;
    };
    auto press = [&](int px, int py) {
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(px, py)); SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(px, py)); paint();
    };
    // height: 0 = top of the bar or list, 1 = its bottom
    auto press_at = [&](const int *r, double height) { press((r[0]+r[2])/2, r[1] + (int)((r[3]-r[1]-1)*height)); };
    auto wheel = [&](const int *r, int notches) {
        POINT q = {(r[0]+r[2])/2, (r[1]+r[3])/2}; ClientToScreen(child, &q);
        SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, notches*WHEEL_DELTA), MAKELPARAM(q.x, q.y)); paint();
    };
    // Config: Tracks -> Grid division by keyboard, then its value one line down
    key(child, VK_RIGHT); key(child, VK_DOWN); paint(); key(child, VK_RIGHT); key(child, VK_DOWN); paint();
    CHECK(state().step_div == p.step_div+1, "grid division %d", state().step_div);
    save_bmp(child, 1920, 1080, "editor_config.bmp");
    {   // the pads of the Tracker: scale, root note, layout (CE Config)
        auto choose = [&](int item, int kind, int down) {      // a setting, then a value some lines below the one chosen
            const int *r = field(CfgItem);
            for (int i = 0; i < 12; ++i) wheel(r, 1);
            for (int i = 0; i < item; ++i) wheel(field(CfgItem), -1);
            for (int i = 0; i < std::abs(down); ++i) wheel(field(kind), down > 0 ? -1 : 1);
        };
        choose(4, PadScale, 2); CHECK(state().pad_scale == 2 && state().pads_edited, "scale: %d", state().pad_scale);
        save_bmp(child, 1920, 1080, "editor_config_pads.bmp");
        choose(4, PadScale, 60); CHECK(state().pad_scale == 38, "last scale: %d", state().pad_scale);
        choose(5, PadRoot, -2); CHECK(state().pad_root == 22, "root note: %d", state().pad_root);
        choose(6, PadLayout, -7); CHECK(state().pad_layout == 4, "layout: %d", state().pad_layout);
        save_bmp(child, 1920, 1080, "editor_config_layout.bmp");
    }

    {   // the keyboard on a beat slice instrument: Z plays the first slice (note 24), in octave 4 where it starts
        ptv::Project q = state(); q.instrument[0].active = true; q.instrument[0].play_mode = 5; q.instrument[0].slices = 3;
        Stream b = make_stream(save_state(q, ptv::EditorPrefs{})); in.comp->lpVtbl->setState(in.comp, IBS(b)); paint();
        v->lpVtbl->onKeyDown(v, 0, 40, 0); paint();
        if (!ti->rec) { key(child, VK_ESCAPE); paint(); }
        key(child, VK_HOME); paint();
        SendMessageW(child, WM_KEYDOWN, 'Z', 1 | 0x2c << 16); SendMessageW(child, WM_KEYUP, 'Z', (LPARAM)(1u | 0x2cu << 16 | 3u << 30)); paint();
        CHECK(state().pat.track[0].step[0].note == 24, "Z on slices: %d", state().pat.track[0].step[0].note);
        in.comp->lpVtbl->setState(in.comp, IBS(b = make_stream(save_state(p, ptv::EditorPrefs{})))); paint();
        if (ti->rec) { key(child, VK_ESCAPE); paint(); }
        key(child, VK_HOME); paint();
        CHECK(ti->cursor_row == 0, "back on the first step: %d", ti->cursor_row);
    }
    v->lpVtbl->onKeyDown(v, 0, 45, 0); // mixer
    press_at(field(Mute), 0.5);
    CHECK(state().mix[0].mute, "mute did not persist");
    press_at(field(Solo), 0.5);
    CHECK(state().mix[0].solo, "solo did not persist");
    press_at(field(Volume, 1), 0.5);
    CHECK(std::abs(state().mix[1].volume-50) <= 1, "volume bar centre: %d", state().mix[1].volume);
    wheel(field(Volume, 1), 3);
    CHECK(std::abs(state().mix[1].volume-53) <= 1, "volume wheel: %d", state().mix[1].volume);
    { const int *r = field(Pan, 2); press(r[2]-3, (r[1]+r[3])/2); }
    CHECK(state().mix[2].pan == 100, "pan right: %d", state().mix[2].pan);
    save_bmp(child, 1920, 1080, "editor_mixer.bmp");
    {   // nothing overlaps, everything is inside the window, at several sizes
        for (int size = 0; size < 3; ++size) for (int scr = 0; scr < 4; ++scr) {
            const int w[] = {1920, 1180, 800}, h[] = {1080, 640, 480};
            view_size(v, w[size], h[size]);
            v->lpVtbl->onKeyDown(v, 0, (Steinberg_int16)(44+scr), 0);
            pixel_at(child, w[size], h[size], 0, 0);
            int bad = 0;
            for (int i = 0; i < ti->tool_count; ++i) {
                const int *r = ti->tool_rect[i];
                if (r[0] < 0 || r[1] < 0 || r[2] > w[size] || r[3] > h[size]) ++bad;
                for (int j = 0; j < i; ++j) {
                    const int *q = ti->tool_rect[j];
                    if (r[0] < q[2] && q[0] < r[2] && r[1] < q[3] && q[1] < r[3]) ++bad;
                }
            }
            const int expected[] = {7, 48, 56, 3};
            CHECK(!bad && ti->tool_count == expected[scr], "F%d at %dx%d: %d fields, %d misplaced", scr+5, w[size], h[size], ti->tool_count, bad);
            char name[40]; snprintf(name, sizeof name, "tools_F%d_%d.bmp", scr+5, w[size]);
            if (size) save_bmp(child, w[size], h[size], name);
        }
        view_size(v, 1920, 1080);
    }

    v->lpVtbl->onKeyDown(v, 0, 44, 0); // envelopes
    paint();
    wheel(field(EnvType), -1);         // Off -> Envelope
    CHECK(state().instrument[0].envelope[0].enable && state().instrument[0].envelope[0].loop == 0, "envelope type");
    press_at(field(EnvAttack), 0.5);
    CHECK(std::abs(state().instrument[0].envelope[0].attack-1000) < 60, "attack: half the bar is 1 s, got %d", state().instrument[0].envelope[0].attack);
    press_at(field(EnvSustain), 0.5);
    CHECK(std::fabs(state().instrument[0].envelope[0].sustain-0.5f) < 0.02f, "sustain %.2f", state().instrument[0].envelope[0].sustain);
    save_bmp(child, 1920, 1080, "editor_envelopes.bmp");
    wheel(field(EnvDest), -5);         // granular length: shares its slot, has its own bit
    wheel(field(EnvType), -2);
    CHECK(state().instrument[0].envelope[3].enable == 2 && state().instrument[0].envelope[3].loop == 1, "granular length LFO: %d", state().instrument[0].envelope[3].enable);
    wheel(field(LfoSpeed), -3);
    CHECK(state().instrument[0].lfo[3].speed == 3, "LFO speed %d", state().instrument[0].lfo[3].speed);
    save_bmp(child, 1920, 1080, "editor_envelopes_lfo.bmp");
    wheel(field(EnvType), -1);         // wavetable envelope
    wheel(field(WtWarpX), 3); wheel(field(WtWarpY), -2);
    CHECK(state().instrument[0].lfo[3].bend == 0x3e, "warp %02x", state().instrument[0].lfo[3].bend);
    save_bmp(child, 1920, 1080, "editor_envelopes_wt.bmp");

    v->lpVtbl->onKeyDown(v, 0, 46, 0); // performance
    { const int *r = field(PerfRow, 2); press((r[0]+r[2])/2, r[1]+(r[3]-r[1])*3/8); }   // tune, row 1
    wheel(field(PerfRow, 2), -2);
    CHECK(state().perf[2].fx == ptv::kPerfTune && state().perf[2].value[1] == 10, "tune value %d", state().perf[2].value[1]);
    wheel(field(PerfFx, 11), 1);
    CHECK(state().perf[11].fx == ptv::kPerfFinetuneLfo, "slot 12 effect %d", state().perf[11].fx);
    press_at(field(PerfTrack, 1), 0.5);
    save_bmp(child, 1920, 1080, "editor_performance.bmp");
    {   // a state without the performance block (0.11 and older) opens with the presets
        Stream s = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(s));
        ptv::Project q; ptv::EditorPrefs e;
        CHECK(ptv::load_state(q, e, s.d.data(), s.d.size()-(4+12*13)) && q.perf[2].value[1] == 12, "state without performance block");
    }
    // ---- the Tracker's own buttons ----
    struct Ev { int kind, index, value; };
    auto tracker = [&](std::initializer_list<Ev> list) {
        int n = 0;
        for (const Ev &e : list) { ti->tracker_event[n][0] = e.kind; ti->tracker_event[n][1] = e.index; ti->tracker_event[n++][2] = e.value; }
        ti->tracker_events = n;
        SendMessageW(child, WM_TIMER, 1, 0); paint();
    };
    auto tap = [&](int b) { tracker({{0, b, 1}, {0, b, 0}}); };
    const int screens[][2] = {{17, 3}, {14, 10}, {15, 5}, {16, 4}, {9, 8}, {12, 7}, {11, 9}, {13, 2}, {22, 0}};   // button, screen
    for (auto &s : screens) { tap(s[0]); CHECK(ti->screen == s[1], "Tracker button %d: screen %d", s[0], ti->screen); }
    tap(8); CHECK(ti->screen == 1 && ti->params_page == 0, "Params: %d", ti->screen);
    tap(8); CHECK(ti->screen == 1 && ti->params_page == 1, "Params again: effects");
    tap(8); CHECK(ti->screen == 6, "Params again: envelopes, %d", ti->screen);
    tap(2); CHECK(ti->tool_kind[ti->tool_focus] == EnvType, "button 3: the type, %d", ti->tool_kind[ti->tool_focus]);
    tap(8); CHECK(ti->screen == 1 && ti->params_page == 0, "and round");
    tap(12);                           // Mixer: button = mute, with Shift solo, held with the encoder = volume
    { ptv::Project a = state(); tap(2); ptv::Project q = state(); CHECK(q.mix[2].mute != a.mix[2].mute && q.mix[2].solo == a.mix[2].solo, "mute from the Tracker");
      tracker({{0, 29, 1}, {0, 2, 1}, {0, 2, 0}, {0, 29, 0}}); q = state(); CHECK(q.mix[2].solo != a.mix[2].solo && q.mix[2].mute != a.mix[2].mute, "solo from the Tracker");
      tracker({{0, 3, 1}, {0, 4, 1}, {2, 0, -12}, {0, 3, 0}, {0, 4, 0}}); q = state();
      CHECK(q.mix[3].volume == a.mix[3].volume-3 && q.mix[4].volume == a.mix[4].volume-3 && q.mix[3].mute == a.mix[3].mute, "volume from the Tracker: %d -> %d", a.mix[3].volume, q.mix[3].volume); }
    tap(9);                            // Performance: button = track, with Shift mute; pad = effect and value
    auto shown = [&](int kind, int index) { for (int i = 0; i < ti->tool_count; ++i) if (ti->tool_kind[i] == kind && ti->tool_index[i] == index) return ti->tool_value[i]; return -1; };
    auto tracks_on = [&]() { int m = 0; for (int i = 0; i < 16; ++i) if (shown(PerfTrack, i) == 1) m |= 1 << i; return m; };   // not saved, so not in state()
    CHECK(tracks_on() == 0, "performance starts without tracks: %x", tracks_on());
    { ptv::Project a = state(); tap(5); CHECK(tracks_on() == 0x20, "track 6: %x", tracks_on());
      tap(5); CHECK(tracks_on() == 0, "track 6 off");
      tracker({{0, 29, 1}, {0, 5, 1}, {0, 5, 0}, {0, 29, 0}}); CHECK(state().mix[5].mute != a.mix[5].mute && !tracks_on(), "mute track 6");
      tracker({{1, 2*12+1, 1}, {1, 2*12+1, 0}}); ptv::Project q = state();
      CHECK(shown(PerfRow, 1) == 2 && ti->tool_kind[ti->tool_focus] == PerfRow && ti->tool_index[ti->tool_focus] == 1, "pad: slot 2 row %d", shown(PerfRow, 1));
      tracker({{2, 0, -4}}); CHECK(state().perf[1].value[2] == q.perf[1].value[2]-1, "encoder on the pad's value: %d", state().perf[1].value[2]);
      tracker({{1, 1, 1}, {1, 1, 0}}); CHECK(shown(PerfRow, 1) == 0, "top row: off");
      tap(9); tap(0); CHECK(tracks_on() == (a.trackCount > 8 ? 0x100 : 1), "Performance again: tracks 9-16, %x of %d", tracks_on(), a.trackCount); }
    tap(16);                           // Recorder: Rec starts and stops it, not the record mode
    { int rec = ti->rec; tap(28); CHECK(ti->rec == rec, "Rec in the recorder leaves the record mode alone"); tap(0); }
    paint();
    v->lpVtbl->onKeyDown(v, 0, 40, 0); // pattern
    v->lpVtbl->onKeyDown(v, 'x', 0, 4);
    CHECK(state().pat.track[0].step[0].note == ptv::kNoteEmpty, "cut");
    v->lpVtbl->onKeyDown(v, 'z', 0, 4);
    CHECK(state().pat.track[0].step[0].note == 48, "undo");
    v->lpVtbl->onKeyDown(v, 'y', 0, 4);
    CHECK(state().pat.track[0].step[0].note == ptv::kNoteEmpty, "redo");
    v->lpVtbl->onKeyDown(v, 'v', 0, 4);
    CHECK(state().pat.track[0].step[0].note == 48, "paste");

    // ---- Note, Instr, Fx1, Fx2, Copy, Insert, Delete, File (CE fPatternEdit.cpp) ----
    enum { File = 10, Note = 18, Instr = 19, Fx1 = 20, Fx2 = 21, Copy = 24, Insert = 25, Up = 26, Delete = 27, Rec = 28, Shift = 29, Left = 30, Down = 31, Right = 32 };
    auto chord = [&](int hold, int b) { tracker({{0, hold, 1}, {0, b, 1}, {0, b, 0}, {0, hold, 0}}); };
    auto at = [&](int t, int r) { return state().pat.track[t].step[r]; };
    auto home = [&]() { chord(Shift, Insert); paint(); };
    // steps after a note: 1, the default of the fresh settings file
    {
        ptv::Project q = state();
        for (ptv::Track &t : q.pat.track) { t.length = 15; for (ptv::Step &x : t.step) x = ptv::Step{}; }
        for (int r = 0; r < 4; ++r) { ptv::Step &x = q.pat.track[0].step[r]; x.note = (int8_t)(40 + r); x.instrument = (uint8_t)r; x.fx[1] = {ptv::ce::FX_VOLUME, (uint8_t)(10 + r)}; x.fx[0] = {ptv::ce::FX_PANNING, (uint8_t)(20 + r)}; }
        q.patterns[q.pattern] = q.pat;
        Stream fresh = make_stream(ptv::save_state(q, ptv::EditorPrefs{}));
        in.comp->lpVtbl->setState(in.comp, IBS(fresh));
        SendMessageW(child, WM_TIMER, 1, 0); paint();
    }
    if (ti->rec) tap(Rec);
    paint(); tap(22); home();
    CHECK(ti->rec == 0 && ti->cursor_row == 0, "start: rec %d row %d", ti->rec, ti->cursor_row);
    {   // Fill: Ctrl+F, the lists side by side, Enter
        auto k = [&](int vk, int times = 1) { for (int i = 0; i < times; ++i) key(child, vk); paint(); };
        auto open = [&]() { v->lpVtbl->onKeyDown(v, 'f', 0, 4); paint(); };
        auto undo = [&]() { v->lpVtbl->onKeyDown(v, 'z', 0, 4); paint(); };
        auto click = [&](int x, int y) { SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y)); SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(x, y)); paint(); };
        const ptv::Project first = state();
        auto same = [&]() { const ptv::Project q = state(); for (int t = 0; t < 16; ++t) for (int r = 0; r < 16; ++r) { const ptv::Step &a = q.pat.track[t].step[r], &b = first.pat.track[t].step[r];
            if (a.note != b.note || a.instrument != b.instrument || a.fx[0].type != b.fx[0].type || a.fx[0].value != b.fx[0].value || a.fx[1].type != b.fx[1].type || a.fx[1].value != b.fx[1].value || a.volume != b.volume || a.micromove != b.micromove) return false; }
            return true; };
        // without Rec too, also the undo
        open(); CHECK(ti->fill == 1 && ti->rec == 0, "without Rec"); k(VK_RETURN); CHECK(at(0, 5).note == 40 && ti->rec == 0, "fills without Rec: %d", at(0, 5).note); undo(); CHECK(same(), "undone without Rec");
        // Micro-move and Volume: tabs 5 and 6, the pattern shows them
        open(); k('5'); CHECK(ti->fill == 1 && ti->mic_view == 1 && ti->cursor_col == 2 && ti->fill_count[2] == 0 && ti->fill_count[4] == 101, "Micro-move: view %d col %d", ti->mic_view, ti->cursor_col);
        while (ti->fill_place) k(VK_LEFT);
        k(VK_HOME); k(VK_RIGHT); k(VK_HOME); k(VK_DOWN); k(VK_RIGHT); CHECK(ti->fill_place == 4, "From: %d", ti->fill_place); k(VK_HOME); k(VK_DOWN, 10); k(VK_RIGHT); k(VK_HOME); k(VK_DOWN, 40);
        save_bmp(child, 1920, 1080, "fill_micromove.bmp"); k(VK_RETURN);
        CHECK(at(0, 0).micromove == 10 && at(0, 3).micromove == 16 && at(0, 4).micromove == -1 && at(0, 0).note == 40 && at(0, 0).volume == -1 && at(0, 0).fx[1].value == 10, "micro-move where notes are: %d %d %d", at(0, 0).micromove, at(0, 3).micromove, at(0, 4).micromove);
        open(); k('6'); CHECK(ti->mic_view == 1 && ti->cursor_col == 3 && ti->fill_sel[4] == 50, "Volume: col %d, %d", ti->cursor_col, ti->fill_sel[4]);
        k(VK_RETURN); CHECK(at(0, 0).volume == 50 && at(0, 15).volume == 50 && at(1, 0).volume == -1 && at(0, 0).micromove == 10, "volume: %d", at(0, 0).volume);
        save_bmp(child, 1920, 1080, "mic_view.bmp");
        // the Tracker changes and deletes them with Rec
        home(); tap(Rec); tracker({{2, 0, 8}}); CHECK(at(0, 0).volume == 52, "encoder: %d", at(0, 0).volume);
        tracker({{1, 47, 1}, {1, 47, 0}}); CHECK(at(0, 0).volume == 100, "last pad: %d", at(0, 0).volume);
        home(); tap(Fx1); tap(Delete); CHECK(at(0, 0).micromove == -1 && at(0, 0).volume == 100 && at(0, 0).fx[1].value == 10, "Delete takes only what is shown: %d", at(0, 0).micromove);
        for (int i = 0; i < 5; ++i) undo();
        CHECK(same(), "all undone"); home(); tap(Rec);
        {   // from the keyboard: digits, Enter, Delete, + and -
            CHECK(ti->mic_view == 1, "still shown"); home(); tap(Fx1); k('5'); CHECK(at(0, 0).micromove == -1, "digits need Rec: %d", at(0, 0).micromove);
            tap(Rec); k('4'); CHECK(at(0, 0).micromove == 4 && ti->cursor_row == 0, "first digit: %d", at(0, 0).micromove); k('5'); CHECK(at(0, 0).micromove == 45, "45: %d", at(0, 0).micromove);
            undo(); CHECK(same(), "a number is one undo step");
            home(); k('1'); k('0'); k(VK_NUMPAD0); CHECK(at(0, 0).micromove == 100, "100, number pad: %d", at(0, 0).micromove); k('7'); CHECK(at(0, 0).micromove == 7, "a fourth digit starts again: %d", at(0, 0).micromove);
            k(VK_RETURN); CHECK(ti->cursor_row == 1, "Enter goes on: %d", ti->cursor_row); k('3'); k(VK_DOWN); k('2'); CHECK(at(0, 1).micromove == 3 && at(0, 2).micromove == 2, "another step, another number: %d %d", at(0, 1).micromove, at(0, 2).micromove);
            v->lpVtbl->onKeyDown(v, '+', 0, 0); CHECK(at(0, 2).micromove == 3, "+: %d", at(0, 2).micromove); v->lpVtbl->onKeyDown(v, '-', 0, 0); CHECK(at(0, 2).micromove == 2, "-: %d", at(0, 2).micromove);
            home(); k(VK_RIGHT); k('8'); k('0'); CHECK(at(0, 0).volume == 80 && at(0, 0).micromove == 7 && at(0, 0).note == 40 && at(0, 0).instrument == 0, "Volume: %d", at(0, 0).volume);
            k(VK_BACK); CHECK(at(0, 0).volume == -1 && ti->cursor_row == 0, "Backspace: %d", at(0, 0).volume); k(VK_LEFT); k(VK_DELETE); CHECK(at(0, 0).micromove == -1 && at(0, 0).note == 40 && ti->cursor_row == 1, "Delete keeps the note, row %d", ti->cursor_row);
            home(); tracker({{0, Shift, 1}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Shift, 0}}); k('6'); k('0');
            CHECK(at(0, 0).micromove == 60 && at(0, 2).micromove == 60 && at(0, 3).micromove == -1, "the selection: %d %d", at(0, 0).micromove, at(0, 2).micromove);
            k(VK_DELETE); CHECK(at(0, 0).micromove == -1 && at(0, 2).micromove == -1 && at(0, 2).note == 42 && at(0, 2).fx[1].value == 12, "Delete in a selection keeps the steps");
            CHECK(same(), "all as before");
            // the effects: what is typed is what the step shows
            v->lpVtbl->onKeyDown(v, 'm', 0, 4); paint(); CHECK(ti->mic_view == 0, "effects again");
            auto type = [&](const char *t) { for (; *t; ++t) v->lpVtbl->onKeyDown(v, (Steinberg_char16)*t, 0, 0); paint(); };
            home(); tap(Fx2); type("20"); CHECK(at(0, 0).fx[0].type == ptv::ce::FX_PANNING && at(0, 0).fx[0].value == 70, "P 20: %d", at(0, 0).fx[0].value);
            k(VK_RETURN); type("-35"); CHECK(at(0, 1).fx[0].value == 15 && at(0, 0).fx[0].value == 70 && ti->cursor_row == 1, "P-35: %d", at(0, 1).fx[0].value);
            type("+"); CHECK(at(0, 1).fx[0].value == 16, "+: %d", at(0, 1).fx[0].value);
            home(); tap(Fx1); type("64"); CHECK(at(0, 0).fx[1].type == ptv::ce::FX_VOLUME && at(0, 0).fx[1].value == 64 && at(0, 0).note == 40, "V 64: %d", at(0, 0).fx[1].value);
            for (int i = 0; i < 4; ++i) k(VK_DOWN);
            type("5"); CHECK(at(0, 4).fx[1].type == ptv::ce::FX_VOLUME && at(0, 4).fx[1].value == 5 && at(0, 4).noteEmpty(), "an empty step gets the effect used last: %d %d", at(0, 4).fx[1].type, at(0, 4).fx[1].value);
            k(VK_BACK); CHECK(at(0, 4).fx[1].type == 0, "Backspace takes the effect away");
            home(); tracker({{0, Shift, 1}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Shift, 0}}); type("33");
            CHECK(at(0, 0).fx[1].value == 33 && at(0, 3).fx[1].value == 33 && at(0, 4).fx[1].type == 0, "selection: steps with an effect only: %d %d", at(0, 0).fx[1].value, at(0, 3).fx[1].value);
            k(VK_DELETE); CHECK(at(0, 0).fx[1].type == 0 && at(0, 3).fx[1].type == 0 && at(0, 3).note == 43 && at(0, 3).fx[0].type == ptv::ce::FX_PANNING, "Delete takes this column only");
            for (int i = 0; i < 12 && !same(); ++i) undo();
            CHECK(same(), "undone"); home(); tap(Fx1); tap(Note); tap(Rec); k(VK_RETURN); CHECK(ti->cursor_row == 0, "Enter without Rec does nothing");
            bool more = false;
            const struct { uint8_t type; const char *text; int now, want; } texts[] = {{ptv::ce::FX_TEMPO, "120", 60, 60}, {ptv::ce::FX_TEMPO, "121", 60, 60}, {ptv::ce::FX_TEMPO, "1", 60, -1}, {ptv::ce::FX_TEMPO, "0", 60, 4},
                {ptv::ce::FX_TEMPO, "401", 60, 200}, {ptv::ce::FX_TEMPO, "402", 60, -1}, {ptv::ce::FX_SWING, "7", 50, -1}, {ptv::ce::FX_SWING, "75", 50, 75}, {ptv::ce::FX_MICROTUNING, "-99", 99, 0}, {ptv::ce::FX_TUNE, "24", 24, 48},
                {ptv::ce::FX_SAMPLE_SLICE, "1", 5, 0}, {ptv::ce::FX_SAMPLE_SLICE, "0", 5, -1}, {ptv::ce::FX_AMP_ENV, "1F", 0, 0x1F}, {ptv::ce::FX_AMP_ENV, "FF", 0, 255}, {ptv::ce::FX_ROLL, "4", 9, 13}, {ptv::ce::FX_ROLL, "16", 0, 8},
                {ptv::ce::FX_FILTER_LFO, "32", 0, 4}, {ptv::ce::FX_FILTER_LFO, "13", 0, 18}, {ptv::ce::FX_REVERSE_PLAYBACK, "1", 0, 1}, {ptv::ce::FX_CHANCE, "50", 0, 50}, {ptv::ce::FX_MIDI_CHORD, "5A", 0, 8}, {ptv::ce::FX_ARP, "8", 1, 1}, {ptv::ce::FX_ARP, "8", 14, 12}, {ptv::ce::FX_VOLUME, "101", 0, -1}};
            for (const auto &x : texts) { const int got = ptv::ce::fx_typed(x.type, x.text, (uint8_t)x.now, more); CHECK(got == x.want, "effect %d typed %s: %d, not %d", x.type, x.text, got, x.want); }
            // every plain number can be typed as it is shown
            for (uint8_t fx : {ptv::ce::FX_VOLUME, ptv::ce::FX_PANNING, ptv::ce::FX_MICROTUNING, ptv::ce::FX_TUNE, ptv::ce::FX_SLIDE_UP, ptv::ce::FX_SEND_CC_A})
                for (int n = ptv::ce::fx_min(fx); n <= ptv::ce::fx_max(fx); ++n) {
                    char text[5]; ptv::ce::fx_text({fx, (uint8_t)n}, text); std::string plain; for (const char *x = text + 1; *x; ++x) if (*x != ' ') plain += *x;
                    if (const int got = ptv::ce::fx_typed(fx, plain, 0, more); got != n) CHECK(false, "effect %d shown %s: %d, not %d", fx, plain.c_str(), got, n);
                }
        }
        open(); k('3'); CHECK(ti->mic_view == 0, "Fx 1 shows the effects again"); k(VK_ESCAPE);
        v->lpVtbl->onKeyDown(v, 'm', 0, 4); paint(); CHECK(ti->mic_view == 1, "Ctrl+M"); v->lpVtbl->onKeyDown(v, 'm', 0, 4); paint(); CHECK(ti->mic_view == 0, "and back");
        tap(Note); CHECK(ti->mic_view == 0 && ti->cursor_col == 0, "Note goes to its column first"); tap(Note); CHECK(ti->mic_view == 1, "Note again: the other view");
        tracker({{0, Note, 1}, {2, 0, 4}, {2, 0, -4}, {0, Note, 0}}); CHECK(ti->mic_view == 1, "not when it was held for something else"); tap(Note); CHECK(ti->mic_view == 0, "back"); home();
        tap(Rec); open();
        while (ti->fill_place) k(VK_LEFT);           // it remembers the column used last
        CHECK(ti->fill == 1 && ti->fill_place == 0 && ti->fill_sel[0] == 5 && ti->fill_count[1] == 128 && ti->fill_count[5] == 0 && ti->fill_sel[4] == 40, "Fill: %d, where %d, value %d", ti->fill, ti->fill_sel[0], ti->fill_sel[4]);
        k(VK_RIGHT); k(VK_DOWN, 3); CHECK(ti->fill_place == 1 && ti->fill_sel[1] == 3, "every 4th: %d", ti->fill_sel[1]);
        k(VK_RIGHT, 2); CHECK(ti->fill_place == 3, "type: %d", ti->fill_place); k(VK_RIGHT, 3); CHECK(ti->fill_place == 4, "no To for a constant: %d", ti->fill_place);
        k('X'); CHECK(at(0, 0).note == 40, "keys do not play or write");
        k(VK_DOWN, 2); save_bmp(child, 1920, 1080, "fill_notes.bmp"); k(VK_RETURN);
        CHECK(ti->fill == 0 && at(0, 0).note == 42 && at(0, 1).note == 41 && at(0, 4).note == 42 && at(0, 8).note == 42 && at(0, 12).note == 42 && at(0, 5).noteEmpty(), "every 4th step: %d %d %d", at(0, 0).note, at(0, 4).note, at(0, 5).note);
        CHECK(at(0, 0).instrument == 0 && at(0, 4).instrument == ti->cur_instr && at(0, 0).fx[1].type == ptv::ce::FX_VOLUME && at(1, 0).noteEmpty(), "only what belongs to it");
        undo(); CHECK(same(), "one undo step");
        // From-To in C minor over a selection of two tracks
        for (int i = 0; i < 12; ++i) SendMessageW(child, WM_KEYDOWN, VK_DOWN, 1);
        home(); tracker({{0, Shift, 1}, {0, Right, 1}, {0, Right, 0}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Shift, 0}});
        paint(); tap(3); CHECK(ti->fill == 1, "fourth button of the Tracker");
        tap(1); tracker({{2, 0, -40}}); CHECK(ti->fill_place == 1 && ti->fill_sel[1] == 0, "button and encoder: %d", ti->fill_sel[1]);
        tap(2); tracker({{1, 0, 1}, {1, 0, 0}}); tap(2); CHECK(ti->fill_sel[2] == 1, "pad 1, then the button again: %d", ti->fill_sel[2]);
        tap(3); tap(3); CHECK(ti->fill_sel[3] == 1 && ti->fill_count[5] == 121, "From-To: %d", ti->fill_sel[3]);
        tap(4); k(VK_HOME); k(VK_DOWN, 48); tap(Right); CHECK(ti->fill_place == 5, "arrow of the Tracker: %d", ti->fill_place); k(VK_HOME); k(VK_DOWN, 60);
        tap(7); CHECK(ti->fill == 0 && at(0, 0).note == 48 && at(1, 4).note == 60 && at(1, 0).note == 48 && at(0, 5).noteEmpty() && at(2, 0).noteEmpty(), "From-To: %d %d", at(0, 0).note, at(1, 4).note);
        for (int r = 0; r < 5; ++r) CHECK(ptv::ce::in_scale(at(1, r).note, 1, 24), "in the scale: %d", at(1, r).note);
        undo(); CHECK(same(), "undone");
        // effects by mouse: random values; Undo took the selection away, so the whole track
        open(); click((ti->fill_tab[2][0] + ti->fill_tab[2][2]) / 2, (ti->fill_tab[2][1] + ti->fill_tab[2][3]) / 2);
        CHECK(ti->cursor_col == 2 && ti->fill_count[2] == 47 && ti->fill == 1, "tab Fx 1: col %d, %d effects", ti->cursor_col, ti->fill_count[2]);
        auto pick_row = [&](int place, int row) { click(ti->fill_col[place][0] + 20, ti->fill_row[0] + (row - ti->fill_top[place]) * ti->fill_row[1] + 3); };
        pick_row(3, 2); CHECK(ti->fill_sel[3] == 2, "clicked Random: %d", ti->fill_sel[3]);
        POINT q = {ti->fill_col[2][0] + 20, ti->fill_row[0] + 5}; ClientToScreen(child, &q);
        SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), MAKELPARAM(q.x, q.y)); paint(); CHECK(ti->fill_sel[2] == ptv::ce::fx_place(ptv::ce::FX_PANNING) + 1, "wheel: %d", ti->fill_sel[2]);
        save_bmp(child, 1920, 1080, "fill_fx.bmp");
        click((ti->fill_col[7][0] + ti->fill_col[7][2]) / 2, (ti->fill_col[7][1] + ti->fill_col[7][3]) / 2);
        for (int r = 0; r < 16; ++r) { const ptv::Fx f = at(1, r).fx[1]; CHECK(f.type == ptv::ce::FX_PANNING && f.value >= ptv::ce::fx_min(f.type) && f.value <= ptv::ce::fx_max(f.type), "row %d: %d %d", r, f.type, f.value); }
        CHECK(at(1, 0).noteEmpty() && at(0, 0).fx[0].type == ptv::ce::FX_PANNING && at(0, 0).fx[0].value == 20, "notes and Fx 2 stay");
        undo(); CHECK(same(), "undone");
        // instruments only where there are notes; nothing fits: said, nothing changed; Cancel
        while (ti->cursor_track) k(VK_LEFT);
        open(); k('2'); CHECK(ti->cursor_col == 1 && ti->fill_count[2] == 0 && ti->fill_count[4] == 48, "key 2: instruments");
        while (ti->fill_place) k(VK_LEFT);
        k(VK_HOME); CHECK(ti->fill_count[1] == 0, "no density for Note"); k(VK_RIGHT); CHECK(ti->fill_place == 3, "columns without a use are skipped: %d", ti->fill_place);
        k(VK_RIGHT); k(VK_HOME); k(VK_DOWN, 9); k(VK_RETURN); CHECK(at(0, 0).instrument == 9 && at(0, 3).instrument == 9 && at(0, 4).noteEmpty() && at(1, 0).noteEmpty(), "instruments: %d", at(0, 0).instrument); CHECK(ti->fill == 0, "closed");
        undo(); CHECK(same(), "undone");
        open(); tap(6); CHECK(ti->fill == 0 && same(), "Cancel");
        open(); k(VK_ESCAPE); CHECK(ti->fill == 0 && ti->rec == 1, "Esc closes only Fill");
        open(); v->lpVtbl->onKeyDown(v, 0, 45, 0); paint(); CHECK(ti->fill == 0, "another screen closes it"); v->lpVtbl->onKeyDown(v, 0, 40, 0); paint(); CHECK(ti->fill == 0, "and it stays closed");
        // Length and Step of the Tracker: held, with the encoder
        tracker({{0, 1, 1}, {2, 0, 8}, {0, 1, 0}}); CHECK(state().pat.length() == 18, "Length held: %d", state().pat.length()); undo();
        tracker({{0, 2, 1}, {2, 0, 12}, {0, 2, 0}}); CHECK(settings_file().find("edit_step=4") != std::string::npos, "Step held");
        tracker({{0, 2, 1}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, Down, 1}, {0, Down, 0}, {0, 2, 0}}); CHECK(settings_file().find("edit_step=1") != std::string::npos, "Step held + arrow");
        // the rules themselves
        ptv::Pattern one; std::mt19937 rnd(1); ptv::pfill::Settings f; f.where = ptv::pfill::kEuclidean; f.density[f.where] = 3; f.from = 60;
        for (ptv::Track &t : one.track) t.length = 7;
        CHECK(ptv::pfill::apply(one, 0, 0, 0, 7, 0, f, 24, 5, rnd) == 3 && one.track[0].step[0].note == 60 && one.track[0].step[3].note == 60 && one.track[0].step[5].note == 60, "Euclidean 3 of 8");
        f.where = ptv::pfill::kRandom; f.density[f.where] = 100; CHECK(ptv::pfill::apply(one, 8, 9, 0, 20, 0, f, 24, 5, rnd) == 16 && one.track[8].step[7].instrument == 53, "100 %% fills all, MIDI channel on track 9, not behind the end");
        f.param = 0; f.where = ptv::pfill::kEach; ptv::pfill::apply(one, 0, 7, 0, 7, 2, f, 24, 5, rnd);
        bool good = true; for (int t = 0; t < 8; ++t) for (int r = 0; r < 8; ++r) { const int e = one.track[t].step[r].fx[1].type; good = good && e && e != ptv::ce::FX_TEMPO && e != ptv::ce::FX_BREAK_PATTERN; }
        CHECK(good, "random effects without tempo and break");
        tap(Rec); home(); tap(Fx1); tap(Note); paint(); CHECK(same() && ti->cursor_col == 0 && ti->cursor_track <= 1, "as before");
        while (ti->cursor_track) k(VK_LEFT);
        while (ti->cursor_col) k(VK_LEFT);
        home(); CHECK(ti->rec == 0 && ti->cursor_row == 0, "back: rec %d row %d", ti->rec, ti->cursor_row);
    }
    {   // Alt held: the instruments, AltGr held: the effects; arrows choose, the release takes over
        const int hold = std::exchange(ti->tracker_hold, 1);
        const LPARAM ext = 1 << 24;
        auto alt = [&](bool right, bool down) {       // AltGr of a German keyboard comes with Ctrl and as WM_KEYDOWN
            if (right) { SendMessageW(child, down ? WM_KEYDOWN : WM_KEYUP, VK_CONTROL, 1); SendMessageW(child, down ? WM_KEYDOWN : WM_SYSKEYUP, VK_MENU, 1 | ext); }
            else SendMessageW(child, down ? WM_SYSKEYDOWN : WM_SYSKEYUP, VK_MENU, 1);
            paint();
        };
        auto arrow = [&](bool right, int vk, int times = 1) { for (int i = 0; i < times; ++i) SendMessageW(child, right ? WM_KEYDOWN : WM_SYSKEYDOWN, (WPARAM)vk, 1 | ext); paint(); };
        auto undo = [&]() { v->lpVtbl->onKeyDown(v, 'z', 0, 4); paint(); };
        // without Rec: only chosen
        alt(false, true); CHECK(ti->pick == 3 && ti->pick_count == 48 && ti->pick_sel == ti->cur_instr, "Alt: list %d, %d entries, at %d", ti->pick, ti->pick_count, ti->pick_sel);
        const int before = ti->cur_instr; arrow(false, VK_HOME); arrow(false, VK_DOWN, 3); arrow(false, VK_RIGHT);
        CHECK(ti->pick_sel == 15 && ti->cursor_row == 0 && ti->cur_instr == before, "arrows move in the list: %d", ti->pick_sel);
        save_bmp(child, 1920, 1080, "pick_instrument.bmp");
        alt(false, false); CHECK(ti->pick == 0 && ti->cur_instr == 15 && at(0, 0).instrument == 0, "released: instrument %d, step %d", ti->cur_instr, at(0, 0).instrument);
        alt(true, true); arrow(true, VK_DOWN); alt(true, false); CHECK(at(0, 0).fx[1].type == ptv::ce::FX_VOLUME, "no effect without Rec");
        tap(Note); tap(Rec);
        // effects: Fx 1 from the note column, the list starts at the effect of the step
        alt(true, true); CHECK(ti->pick == 1 && ti->cursor_col == 2 && ti->pick_count == 46 && ti->pick_sel == 2, "AltGr: list %d, col %d, at %d", ti->pick, ti->cursor_col, ti->pick_sel);
        arrow(true, VK_DOWN); CHECK(ti->pick_sel == 3 && at(0, 0).fx[1].type == ptv::ce::FX_VOLUME && ti->cur_instr == 15, "nothing written while held: %d", ti->pick_sel);
        save_bmp(child, 1920, 1080, "pick_fx.bmp");
        alt(true, false); CHECK(at(0, 0).fx[1].type == ptv::ce::FX_PANNING && at(0, 0).fx[1].value == 50 && ti->cursor_col == 2 && ti->pick == 0, "effect taken over: %d %d", at(0, 0).fx[1].type, at(0, 0).fx[1].value);
        undo(); CHECK(at(0, 0).fx[1].type == ptv::ce::FX_VOLUME && at(0, 0).fx[1].value == 10, "one undo step");
        alt(true, true); arrow(true, '2'); CHECK(ti->pick == 2 && ti->cursor_col == 3 && ti->pick_sel == 3, "2: the second column, %d", ti->pick_sel);
        arrow(true, VK_END); CHECK(ti->pick_sel == 45, "End: %d", ti->pick_sel); arrow(true, VK_DOWN); CHECK(ti->pick_sel == 45, "no further");
        arrow(true, VK_HOME); alt(true, false); CHECK(at(0, 0).fx[0].type == 0 && at(0, 0).fx[0].value == 0 && at(0, 0).fx[1].type == ptv::ce::FX_VOLUME, "None clears Fx 2");
        undo(); tap(Note);
        // nothing chosen, Esc, focus lost: nothing changes, the column comes back
        alt(true, true); alt(true, false); CHECK(ti->cursor_col == 0 && at(0, 0).fx[1].value == 10, "only tapped: column %d", ti->cursor_col);
        alt(true, true); arrow(true, VK_DOWN); SendMessageW(child, WM_KEYDOWN, VK_ESCAPE, 1); paint(); CHECK(ti->pick == 0 && ti->rec == 1, "Esc closes the list only");
        SendMessageW(child, WM_KEYDOWN, VK_MENU, 1 | ext | 1 << 30); paint(); CHECK(ti->pick == 0, "stays closed while the key repeats"); alt(true, false);
        alt(false, true); arrow(false, VK_DOWN); SendMessageW(child, WM_KILLFOCUS, 0, 0); paint(); CHECK(ti->pick == 0 && ti->cur_instr == 15 && at(0, 0).instrument == 0, "Alt+Tab changes nothing: %d", ti->cur_instr);
        alt(false, false);
        // instrument with Rec, by click and wheel, then a key that keeps ringing would be bad
        alt(false, true); POINT q = {ti->pick_box[0] + 20, ti->pick_row[0] + (17 - ti->pick_top) * ti->pick_row[1] + 3};
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(q.x, q.y)); SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(q.x, q.y)); paint(); CHECK(ti->pick_sel == 17, "click: %d", ti->pick_sel);
        ClientToScreen(child, &q); SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), MAKELPARAM(q.x, q.y)); paint(); CHECK(ti->pick_sel == 16, "wheel: %d", ti->pick_sel);
        alt(false, false); CHECK(at(0, 0).instrument == 16 && at(0, 0).note == 40 && ti->cur_instr == 16 && ti->cursor_col == 0, "instrument written: %d", at(0, 0).instrument);
        undo(); CHECK(at(0, 0).instrument == 0, "undone");
        // MIDI tracks: 16 channels; other screens: only instruments
        for (int i = 0; i < 32; ++i) key(child, VK_RIGHT);
        paint(); CHECK(ti->cursor_track == 8, "track 9: %d", ti->cursor_track);
        alt(false, true); CHECK(ti->pick_count == 16, "channels: %d", ti->pick_count); arrow(false, VK_HOME); arrow(false, VK_DOWN, 4); alt(false, false);
        CHECK(at(8, 0).instrument == 52 && at(8, 0).note == 60, "MIDI channel 5: %d %d", at(8, 0).instrument, at(8, 0).note);
        for (int i = 0; i < 28; ++i) key(child, VK_RIGHT);
        paint(); alt(true, true); CHECK(ti->pick_box[0] == 0, "on the left when it would hide the cursor: %d", ti->pick_box[0]); save_bmp(child, 1920, 1080, "pick_left.bmp"); alt(true, false);
        v->lpVtbl->onKeyDown(v, 0, 45, 0); paint(); alt(true, true); CHECK(ti->pick == 0, "no effects in the mixer"); alt(true, false);
        alt(false, true); CHECK(ti->pick == 3 && ti->pick_count == 48, "instruments in the mixer"); arrow(false, VK_HOME); alt(false, false); CHECK(ti->cur_instr == 0, "chosen there: %d", ti->cur_instr);
        v->lpVtbl->onKeyDown(v, 0, 40, 0); paint();
        // a lost release: the timer sees that the key is up
        alt(false, true); ti->tracker_hold = 0; SendMessageW(child, WM_TIMER, 1, 0); paint(); CHECK(ti->pick == 0, "closed by the timer");
        ti->tracker_hold = hold;
        tap(Rec);
        ptv::Project fresh = state();
        for (int r = 0; r < 4; ++r) { ptv::Step &x = fresh.pat.track[0].step[r]; x = ptv::Step{}; x.note = (int8_t)(40 + r); x.instrument = (uint8_t)r; x.fx[1] = {ptv::ce::FX_VOLUME, (uint8_t)(10 + r)}; x.fx[0] = {ptv::ce::FX_PANNING, (uint8_t)(20 + r)}; }
        fresh.pat.track[8].step[0] = ptv::Step{}; fresh.patterns[fresh.pattern] = fresh.pat;
        Stream again = make_stream(ptv::save_state(fresh, ptv::EditorPrefs{})); in.comp->lpVtbl->setState(in.comp, IBS(again));
        SendMessageW(child, WM_TIMER, 1, 0); paint();
        for (int i = 0; i < 70; ++i) key(child, VK_LEFT);
        paint(); home();
        CHECK(ti->rec == 0 && ti->cursor_row == 0 && ti->cursor_track == 0, "as before: rec %d row %d track %d", ti->rec, ti->cursor_row, ti->cursor_track);
    }
    for (int c : {1, 2, 3, 0}) { tap(Note + c); CHECK(ti->cursor_col == c, "column button %d: %d", c, ti->cursor_col); }
    tap(Delete); tap(Insert); chord(Shift, Delete);
    CHECK(at(0, 0).note == 40 && at(0, 1).note == 41, "nothing changes without Rec");
    tracker({{2, 0, 8}}); CHECK(ti->cursor_row == 2, "without Rec the encoder moves the cursor: %d", ti->cursor_row);
    home(); tap(Rec);
    tracker({{2, 0, 8}}); CHECK(at(0, 0).note == 42 && ti->cursor_row == 0, "with Rec it changes the note: %d", at(0, 0).note);
    v->lpVtbl->onKeyDown(v, 'z', 0, 4); CHECK(at(0, 0).note == 40, "one turn is one undo step: %d", at(0, 0).note);
    tracker({{0, Shift, 1}, {2, 0, 4}, {0, Shift, 0}}); CHECK(at(0, 0).note == 52, "Shift: an octave, %d", at(0, 0).note);
    v->lpVtbl->onKeyDown(v, 'z', 0, 4);
    tap(Fx1); tap(Delete);
    CHECK(at(0, 0).fx[1].type == 0 && at(0, 0).fx[0].type == ptv::ce::FX_PANNING && at(0, 0).note == 40 && ti->cursor_row == 1, "Delete in Fx1");
    tap(Fx2); tap(Delete); CHECK(at(0, 1).fx[0].type == 0 && at(0, 1).fx[1].value == 11 && ti->cursor_row == 2, "Delete in Fx2");
    tracker({{2, 0, 4}}); CHECK(at(0, 2).fx[0].value == 23, "encoder in Fx2: %d", at(0, 2).fx[0].value);
    tracker({{0, Fx2, 1}, {2, 0, 4}, {0, Fx2, 0}}); CHECK(at(0, 2).fx[0].type == ptv::ce::FX_MICROTUNING && at(0, 2).fx[0].value == 99, "Fx held + encoder: the next effect, %d", at(0, 2).fx[0].type);
    tracker({{0, Fx1, 1}, {1, 11, 1}, {1, 11, 0}, {0, Fx1, 0}}); CHECK(at(0, 2).fx[1].type == ptv::ce::FX_ROLL && at(0, 2).fx[1].value == 1, "Fx held + pad 12: %d", at(0, 2).fx[1].type);
    tracker({{2, 0, -40}}); CHECK(at(0, 2).fx[1].value == 0, "not below the least value: %d", at(0, 2).fx[1].value);
    tracker({{2, 0, 400}}); CHECK(at(0, 2).fx[1].value == 53, "nor above the greatest: %d", at(0, 2).fx[1].value);
    tap(Note); tracker({{0, Instr, 1}, {1, 6, 1}, {1, 6, 0}, {0, Instr, 0}});
    CHECK(at(0, 2).instrument == 6 && ti->cur_instr == 6 && ti->cursor_col == 0, "Instr held + pad 7: %d, back in the note column %d", at(0, 2).instrument, ti->cursor_col);
    chord(Instr, Down); CHECK(at(0, 2).instrument == 7 && ti->cur_instr == 7, "Instr held + arrow: %d", at(0, 2).instrument);
    tap(Instr); CHECK(ti->cursor_col == 1, "Instr alone stays in its column");
    tap(Delete); CHECK(at(0, 2).note == ptv::kNoteEmpty && at(0, 2).fx[1].type != 0, "Delete in the instrument column keeps the effects");
    tap(Note); tap(Delete); CHECK(at(0, 3).note == ptv::kNoteEmpty && at(0, 3).fx[1].type == 0 && ti->cursor_row == 4, "Delete in the note column clears the step");
    home(); tap(Insert);
    CHECK(at(0, 0).note == ptv::kNoteEmpty && at(0, 1).note == 40 && at(0, 2).note == 41 && at(1, 0).note == ptv::kNoteEmpty && ti->cursor_row == 0, "Insert: %d %d", at(0, 1).note, at(0, 2).note);
    tap(Down); chord(Shift, Delete); CHECK(at(0, 0).note == 40 && at(0, 1).note == 41 && ti->cursor_row == 0, "Shift + Delete: %d %d row %d", at(0, 0).note, at(0, 1).note, ti->cursor_row);
    // a block of two steps, pasted twice; the cursor goes on behind it
    tracker({{0, Shift, 1}, {0, Down, 1}, {0, Down, 0}, {0, Shift, 0}}); tap(Copy);
    tap(Down); tap(Down); tap(Down); CHECK(ti->cursor_row == 4, "row %d", ti->cursor_row);
    chord(Shift, Copy); CHECK(at(0, 4).note == 40 && at(0, 5).note == 41 && ti->cursor_row == 6, "paste: %d %d row %d", at(0, 4).note, at(0, 5).note, ti->cursor_row);
    tracker({{0, Fx1, 1}, {0, Shift, 1}, {0, Copy, 1}, {0, Copy, 0}, {0, Shift, 0}, {0, Fx1, 0}});
    CHECK(at(0, 6).note == ptv::kNoteEmpty && at(0, 7).fx[1].value == 11 && at(0, 7).fx[0].type == 0, "paste only Fx1: %d", at(0, 7).fx[1].value);
    for (int k = 0; k < 7; ++k) tap(Down);
    CHECK(ti->cursor_row == 15, "last row %d", ti->cursor_row);
    tap(Delete); CHECK(ti->cursor_row == 0, "behind the last step comes the first: %d", ti->cursor_row);
    tap(Right); tap(Note); { ptv::Pattern a = state().pat; tap(Delete); chord(22, Copy);
      ptv::Pattern now = state().pat; CHECK(now.track[0].step[4].note == a.track[0].step[4].note, "copy changes nothing"); tap(Delete); tap(Delete); tap(Delete); tap(Delete); tap(Delete);
      tracker({{0, 22, 1}, {0, Shift, 1}, {0, Copy, 1}, {0, Copy, 0}, {0, Shift, 0}, {0, 22, 0}});
      bool same = true; ptv::Pattern b = state().pat; for (int t = 0; t < 16; ++t) for (int r = 0; r < 16; ++r) same &= b.track[t].step[r].note == now.track[t].step[r].note;
      CHECK(same, "Pattern + Shift + Copy: the whole pattern"); }
    {   // the pads: notes, instruments, effect values, chords (here: record mode, stopped)
        auto pad = [&](int k) { tracker({{1, k, 1}, {1, k, 0}}); };
        home(); for (int k = 0; k < 80 && ti->cursor_track > 3; ++k) tap(Left);
        for (int k = 0; k < 4 && ti->cursor_track < 3; ++k) { key(child, VK_TAB); paint(); }
        CHECK(ti->cursor_track == 3, "track 4: %d", ti->cursor_track);
        tap(Note); home();
        pad(36); pad(0); pad(47);
        CHECK(at(3, 0).note == 36 && at(3, 1).note == 72 && at(3, 2).note == 47 && ti->cursor_row == 3, "pads: %d %d %d, row %d", at(3, 0).note, at(3, 1).note, at(3, 2).note, ti->cursor_row);
        CHECK(at(3, 0).instrument == ti->cur_instr, "with the instrument chosen: %d", at(3, 0).instrument);
        home(); tap(Instr); pad(4);
        CHECK(at(3, 0).instrument == 4 && at(3, 0).note == 36 && ti->cur_instr == 4 && ti->cursor_row == 1, "instrument column: %d", at(3, 0).instrument);
        home(); tap(Note); pad(37); CHECK(at(3, 0).instrument == 4 && at(3, 0).note == 37, "a step with a note keeps its instrument: %d", at(3, 0).instrument);
        home(); tap(Fx1); if (ti->mic_view) v->lpVtbl->onKeyDown(v, 'm', 0, 4);      // Note pressed twice above shows Micro-move and Volume
        tracker({{0, Fx1, 1}, {1, 2, 1}, {1, 2, 0}, {0, Fx1, 0}});
        pad(47); CHECK(at(3, 0).fx[1].type == ptv::ce::FX_VOLUME && at(3, 0).fx[1].value == 100 && ti->cursor_row == 1, "effect value, last pad: %d", at(3, 0).fx[1].value);
        pad(0); CHECK(at(3, 1).fx[1].type == ptv::ce::FX_VOLUME && at(3, 1).fx[1].value == 0, "an empty step gets the effect used last: %d", at(3, 1).fx[1].type);
        tap(Note); tap(Down); tap(Down); const int row = ti->cursor_row; ti->tracker_hold = 1;
        tracker({{0, Shift, 1}, {0, Right, 1}, {0, Right, 0}, {0, Right, 1}, {0, Right, 0}, {0, Shift, 0}});
        tracker({{1, 36, 1}, {1, 40, 1}, {1, 43, 1}});
        CHECK(at(3, row).note == 36 && at(4, row).note == 40 && at(5, row).note == 43 && ti->cursor_row == row, "chord: %d %d %d", at(3, row).note, at(4, row).note, at(5, row).note);
        tracker({{1, 36, 0}, {1, 40, 0}}); CHECK(ti->cursor_row == row, "still held");
        tracker({{1, 43, 0}}); CHECK(ti->cursor_row == row + 1, "released: the next step, %d", ti->cursor_row);
        ti->tracker_hold = 0;
        v->lpVtbl->onKeyDown(v, 'z', 0, 4); CHECK(at(3, row).note == ptv::kNoteEmpty && at(5, row).note == ptv::kNoteEmpty, "a chord is one undo step");
        tap(Rec); tap(Left); tap(Note); { ptv::Pattern a = state().pat; pad(36); pad(10); bool same = true; ptv::Pattern b = state().pat;
          for (int t = 0; t < 16; ++t) for (int r = 0; r < 16; ++r) same &= a.track[t].step[r].note == b.track[t].step[r].note; CHECK(same, "without Rec the pads only play"); }
        tap(Rec); home();
    }
    { const int was = state().pattern; chord(22, Up); CHECK(state().pattern == was + 1, "Pattern + up: the next one, %d", state().pattern); chord(22, Down); CHECK(state().pattern == was, "and back: %d", state().pattern); }
    {   // Delete held clears on and on, and one undo takes it back
        home(); while (ti->cursor_track) tap(Left);
        tap(Note); home(); CHECK(at(0, 1).note >= 0, "something to clear");
        const ptv::Pattern a = state().pat;
        ti->tracker_events = 0;
        tracker({{0, Delete, 1}});
        for (int k = 0; k < 2; ++k) { tracker({{0, Delete, 0}, {0, Delete, 1}}); }
        tracker({{0, Delete, 0}});
        CHECK(at(0, 1).note == ptv::kNoteEmpty && ti->cursor_row == 3, "three deleted, row %d", ti->cursor_row);
        for (int k = 0; k < 3; ++k) v->lpVtbl->onKeyDown(v, 'z', 0, 4);
        CHECK(at(0, 0).note == a.track[0].step[0].note && at(0, 1).note == a.track[0].step[1].note, "undo of each press");
        home(); ti->tracker_hold = 1;
        tracker({{0, Delete, 1}});
        for (int k = 0; k < 3; ++k) { Sleep(k ? 100 : 420); SendMessageW(child, WM_TIMER, 1, 0); }
        tracker({{0, Delete, 0}}); paint();
        const int row = ti->cursor_row;
        Sleep(450); SendMessageW(child, WM_TIMER, 1, 0); paint();
        CHECK(row == 4 && ti->cursor_row == row && at(0, 1).note == ptv::kNoteEmpty, "Delete held: row %d, released %d", row, ti->cursor_row);
        v->lpVtbl->onKeyDown(v, 'z', 0, 4);
        CHECK(at(0, 1).note == a.track[0].step[1].note && at(0, 0).note == a.track[0].step[0].note, "held is one undo step: %d", at(0, 1).note);
        home(); const ptv::Pattern b = state().pat;
        tracker({{0, Insert, 1}}); Sleep(420); SendMessageW(child, WM_TIMER, 1, 0); tracker({{0, Insert, 0}}); paint();
        CHECK(at(0, 3).note == b.track[0].step[1].note && ti->cursor_row == 0, "Insert held: %d", at(0, 3).note);
        v->lpVtbl->onKeyDown(v, 'z', 0, 4);
        CHECK(at(0, 1).note == b.track[0].step[1].note, "and back");
        ti->tracker_hold = 0; SendMessageW(child, WM_TIMER, 1, 0);
    }
    tap(Rec);
    // defaults, slots, instruments
    tracker({{0, Instr, 1}, {1, 0, 1}, {1, 0, 0}, {0, Instr, 0}}); CHECK(ti->cur_instr == 0, "instrument 1 chosen: %d", ti->cur_instr);
    v->lpVtbl->onKeyDown(v, 0, 41, 0); tap(1); tracker({{2, 0, 40}}); { const int was = state().instrument[0].panning; tap(Delete); CHECK(was != 50 && state().instrument[0].panning == 50, "Delete on Panning: %d -> %d", was, state().instrument[0].panning); }
    tap(12); tracker({{0, 1, 1}, {0, Delete, 1}, {0, Delete, 0}, {0, 1, 0}}); { ptv::Project q = state(); CHECK(q.mix[1].volume == ptv::TrackMix{}.volume, "Delete with a track button: %d", q.mix[1].volume); }
    tap(9); tracker({{1, 2, 1}, {1, 2, 0}}); tap(Copy); tracker({{1, 5, 1}, {1, 5, 0}}); chord(Shift, Copy);
    { ptv::Project q = state(); CHECK(q.perf[5].fx == q.perf[2].fx && !memcmp(q.perf[5].value, q.perf[2].value, sizeof q.perf[5].value), "effect pasted: %d %d", q.perf[5].fx, q.perf[2].fx); }
    tap(17); { ptv::Project a = state(); tap(Insert); CHECK(ti->screen == 3 && state().song == a.song, "Insert alone does nothing in Song"); }
    tap(22); tap(File); CHECK(ti->menu_open == 0, "File opens its menu: %d", ti->menu_open);
    tap(Right); CHECK(ti->menu_open == 1, "arrow: the next menu, %d", ti->menu_open);
    tap(File); CHECK(ti->menu_open == -1, "File closes it");
    tap(File); tap(Delete); CHECK(ti->menu_open == -1, "so does Delete");
    tap(File); tap(Right); tap(Right); tap(Down); paint(); tap(Insert); CHECK(ti->menu_open == -1, "Insert chooses an entry: %d", ti->menu_open);
    tap(File); tap(17); CHECK(ti->menu_open == -1 && ti->screen == 3, "another key closes the menu and works");
    v->lpVtbl->removed(v); v->lpVtbl->release(v); DestroyWindow(parent);
    stop_inst(in); close_inst(in);
}

// ---------------- envelopes, LFOs, saving and stems (engine and export linked into the test) ----------------
static std::vector<uint8_t> tone_wav(int frames, const std::function<float(int)> &f)
{
    std::vector<uint8_t> d(44 + (size_t)frames*2, 0);
    memcpy(d.data(), "RIFF", 4); put32(d, 4, (uint32_t)d.size()-8); memcpy(&d[8], "WAVEfmt ", 8);
    put32(d, 16, 16); put16(d, 20, 1); put16(d, 22, 1); put32(d, 24, 44100); put32(d, 28, 88200);
    put16(d, 32, 2); put16(d, 34, 16); memcpy(&d[36], "data", 4); put32(d, 40, (uint32_t)frames*2);
    for (int i = 0; i < frames; ++i) put16(d, 44 + (size_t)i*2, (uint16_t)(int16_t)(f(i)*32767));
    return d;
}
struct Sound {
    std::vector<float> l, r;
    double rms(double from, double to, bool right = false) const
    {
        const auto &x = right ? r : l;
        size_t a = (size_t)(from*44100), b = std::min(x.size(), (size_t)(to*44100));
        double s = 0;
        for (size_t i = a; i < b; ++i) s += x[i]*x[i];
        return b > a ? std::sqrt(s/(b-a)) : 0;
    }
    int crossings(double from, double to) const
    {
        int n = 0;
        for (size_t i = (size_t)(from*44100)+1; i < (size_t)(to*44100) && i < l.size(); ++i) n += l[i-1] < 0 && l[i] >= 0;
        return n;
    }
};
// Plays note C4 of instrument 1 for `seconds` at 120 BPM (one step = 0.125 s); key up at `off` if >= 0.
static Sound play_note(const ptv::Project &p, double seconds, double off = -1)
{
    ptv::AudioEngine a;
    a.prepare(44100); a.publish(p);
    Sound s; int n = (int)(seconds*44100), at = 0;
    s.l.resize(n); s.r.resize(n);
    a.begin();
    a.key(0, 60, true, 1, 44100);
    while (at < n) {
        if (off >= 0 && at >= off*44100) { a.key(0, 60, false, 1, 44100); off = -1; }
        int k = std::min(64, n-at);
        a.render(&s.l[at], &s.r[at], k, false, 0, 120, 44100, false);
        at += k;
    }
    a.end();
    return s;
}

static void grp_engine()
{
    using namespace ptv;
    std::wstring dir(g_out.begin(), g_out.end());
    std::wstring sine = dir + L"\\engine_sine.wav", ramp = dir + L"\\engine_ramp.wav";
    write_bytes(sine, tone_wav(44100, [](int i) { return 0.25f*(float)std::sin(i*2*3.14159265358979*441/44100); }));
    write_bytes(ramp, tone_wav(44100, [](int i) { return i/44100.0f*0.9f; }));
    Project base;
    Instrument &bi = base.instrument[0];
    for (TrackMix &m : base.mix) m.volume = 86;      // 0 dB
    bi.active = true; bi.source_path = to_utf8(sine); bi.volume = 50; bi.panning = 50; bi.end = 65535;
    bi.loop2 = 65535; bi.play_mode = 1; bi.bit_depth = 16;
    {   // the pitch of the Tracker (play_memory.cpp): a sample as recorded at C5, a wavetable with 440 Hz at A4
        auto hertz = [](const Project &x, int note) {
            AudioEngine a; a.prepare(44100); a.publish(x); a.begin(); a.key(0, note + 12, true, 1, 44100);
            std::vector<float> l(44100), r(44100); for (int i = 0; i < 44100; i += 63) a.render(&l[i], &r[i], 63, false, 0, 120, 44100, false);
            a.end(); int n = 0; for (int i = 1; i < 44100; ++i) n += l[i-1] < 0 && l[i] >= 0; return n;
        };
        CHECK(std::abs(hertz(base, 60)-441) <= 2 && std::abs(hertz(base, 48)-220) <= 2, "sample: C5 %d Hz, C4 %d Hz", hertz(base, 60), hertz(base, 48));
        Project x = base; const std::wstring cycle = dir + L"\\engine_cycle.wav";
        write_bytes(cycle, tone_wav(2048, [](int i) { return 0.25f*(float)std::sin(i*2*3.14159265358979/256); }));
        x.instrument[0].source_path = to_utf8(cycle); x.instrument[0].play_mode = 6; x.instrument[0].wavetable_size = 256; x.instrument[0].wavetable_window = 0;
        CHECK(std::abs(hertz(x, 57)-440) <= 2, "wavetable: A4 %d Hz", hertz(x, 57));
    }
    double plain = play_note(base, 1).rms(0.1, 0.9);
    CHECK(plain > 0.17 && plain < 0.185, "plain tone %.4f", plain);

    {   // micro-move and volume of a step, played, as MIDI and in the stems
        Step e; CHECK(ce::micromove_delay(e) == 0, "no note, no delay"); e.note = 60; CHECK(ce::micromove_delay(e) == 0, "no micro-move");
        e.micromove = 49; CHECK(std::fabs(ce::micromove_delay(e) - 0.5) < 1e-9, "half a step: %f", ce::micromove_delay(e));
        e.micromove = 100; CHECK(std::fabs(ce::micromove_delay(e) - 47/48.0) < 1e-9, "never into the next step"); e.fx[1] = {ce::FX_MICROMOVE, 49}; CHECK(std::fabs(ce::micromove_delay(e) - 0.5) < 1e-9, "the effect counts more");
        Project q = base; q.tempo = 120;
        for (Track &t : q.pat.track) t.length = 7;
        Step &n = q.pat.track[0].step[4]; n.note = 60; n.instrument = 0;
        q.pat.track[8].step[2].note = 60; q.pat.track[8].step[2].instrument = 48; q.pat.track[8].step[2].micromove = 49;
        q.patterns[1] = q.pat; q.song = {1};
        std::vector<std::pair<int, int>> midi;       // frame, on
        struct Ctx { std::vector<std::pair<int, int>> *list; int at; };
        auto play = [&](int block) {
            AudioEngine a; a.prepare(44100); a.publish(q);
            Sound s; s.l.resize(44100); s.r.resize(44100); midi.clear();
            a.begin();
            for (int at = 0; at < 44100; at += block) {
                Ctx c{&midi, at};
                a.render(&s.l[at], &s.r[at], std::min(block, 44100-at), true, at/22050.0, 120, 44100, 0, nullptr, nullptr,
                         [](void *x, int offset, int, int, bool on, float, int) { Ctx &c = *(Ctx *)x; c.list->push_back({c.at + offset, on}); return true; }, &c);
            }
            a.end();
            return s;
        };
        auto onset = [](const Sound &s) { size_t i = 0; while (i < s.l.size() && std::fabs(s.l[i]) < 1e-4f) ++i; return i/44100.0; };
        CHECK(std::fabs(onset(play(441)) - 0.5) < 0.002, "on the step: %.4f", onset(play(441)));
        CHECK(!midi.empty() && midi[0].second == 1 && std::abs(midi[0].first - (int)(0.3125*44100)) <= 2, "MIDI note half a step late: %d", midi.empty() ? -1 : midi[0].first);
        n.micromove = 49;
        const double late = onset(play(441)), odd = onset(play(500));
        CHECK(std::fabs(late - 0.5625) < 0.002 && std::fabs(late - odd) < 0.0002, "half a step late: %.4f %.4f", late, odd);
        n = Step{}; Step &m = q.pat.track[0].step[0]; m.note = 60; m.volume = 30;
        Sound s = play(441); const double first = s.rms(0.03, 0.11), after = s.rms(0.2, 0.36);
        CHECK(first > 0.01 && std::fabs(first/after - 1) < 0.03, "the volume stays until the next note: %.4f %.4f", first, after);
        q.instrument[0].volume = 10; Sound soft = play(441); CHECK(std::fabs(soft.rms(0.03, 0.11)/first - 1) < 0.03, "instead of the volume of the instrument: %.4f", soft.rms(0.03, 0.11));
        q.instrument[0].volume = 50; q.pat.track[0].step[4].volume = 80; s = play(441);
        CHECK(s.rms(0.55, 0.9) > 2*s.rms(0.2, 0.45), "volume on a step without a note: %.4f %.4f", s.rms(0.2, 0.45), s.rms(0.55, 0.9));
        m = Step{}; q.pat.track[0].step[4] = Step{}; q.pat.track[0].step[4].note = 60; q.pat.track[0].step[4].micromove = 49;
        q.patterns[1] = q.pat;
        const std::wstring to = dir + L"\\micro_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount()); CreateDirectoryW(to.c_str(), nullptr);
        std::string err; CHECK(export_stems(to, q, err), "stems: %s", err.c_str());
        std::ifstream f(std::filesystem::path(to) / L"track_01.wav", std::ios::binary); std::vector<char> w((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        size_t i = 44; for (; i + 1 < w.size(); i += 2) { int16_t x; memcpy(&x, &w[i], 2); if (std::abs((int)x) > 5) break; }
        CHECK(std::fabs((i-44)/4/44100.0 - 0.5625) < 0.002, "stem: %.4f", (i-44)/4/44100.0);
    }
    {   // a track switched off at one place of the song: silent there, also what sounded before
        Project q = base;
        for (Track &t : q.pat.track) t.length = 3;
        q.pat.track[1].step[0].note = 48; q.pat.track[1].step[0].instrument = 0;
        q.patterns[1] = q.pat; q.song = {1, 1, 1}; q.song_off = {0, 2, 0};
        auto play = [&](int song) {
            AudioEngine a; a.prepare(44100); a.publish(q);
            Sound s; s.l.resize(66150); s.r.resize(66150);
            a.begin();
            for (int at = 0; at < 66150; at += 441) a.render(&s.l[at], &s.r[at], 441, true, at/22050.0, 120, 44100, song);
            a.end();
            return s;
        };
        Sound s = play(1);
        CHECK(s.rms(0.1, 0.45) > 0.05 && s.rms(0.51, 0.99) < 1e-6 && s.rms(1.1, 1.4) > 0.05, "off in the middle: %.4f %.6f %.4f", s.rms(0.1, 0.45), s.rms(0.51, 0.99), s.rms(1.1, 1.4));
        { Project keep = q; q.song = {9}; q.song_off.clear(); CHECK(play(1).rms(0.0, 1.4) < 1e-6, "a pattern nothing was written into is silent"); q = keep; }
        CHECK(play(3).rms(0.1, 1.4) < 1e-6 && play(0).rms(0.6, 0.9) > 0.05, "loop of the entry is silent, the pattern alone is not");
        std::wstring to = dir + L"\\stems_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
        CreateDirectoryW(to.c_str(), nullptr);
        std::string err;
        q.tempo = 120;
        CHECK(export_stems(to, q, err), "stems: %s", err.c_str());
        std::ifstream f(std::filesystem::path(to) / L"track_02.wav", std::ios::binary);
        std::vector<char> w((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        auto loud = [&](double from, double until) { int m = 0; for (size_t i = 44 + (size_t)(from*44100)*4; i + 1 < w.size() && i < 44 + (size_t)(until*44100)*4; i += 2) { int16_t x; memcpy(&x, &w[i], 2); m = std::max(m, std::abs((int)x)); } return m; };
        CHECK(loud(0.1, 0.4) > 500 && loud(0.51, 0.99) == 0 && loud(1.1, 1.4) > 500, "stem: %d %d %d", loud(0.1, 0.4), loud(0.51, 0.99), loud(1.1, 1.4));
    }
    {   // tempo effects: from their step on, until the end of playback
        Project q = base;
        for (Track &t : q.pat.track) t.length = 7;
        q.tempo = 120;
        q.pat.track[0].step[0].note = 48; q.pat.track[0].step[0].instrument = 0;
        q.pat.track[0].step[4].note = kNoteOffCut;
        q.pat.track[9].step[2].fx[1] = {ce::FX_TEMPO, 120};          // 240 BPM, on a MIDI track
        q.patterns[1] = q.pat; q.song = {1};
        auto end_of = [](const Sound &s) { size_t n = s.l.size(); while (n && std::fabs(s.l[n-1]) < 1e-5f) --n; return n/44100.0; };
        auto play = [&](bool follow, int block) {
            AudioEngine a; a.prepare(44100); a.publish(q);
            Sound s; s.l.resize(21168); s.r.resize(21168);
            a.begin(); a.follow_tempo(follow);
            double at = 0;
            for (int n = 0; n < 21168; n += block) { int k = std::min(block, 21168-n); a.render(&s.l[n], &s.r[n], k, true, at, 120, 44100, 1); at = a.position(); }
            a.end();
            return s;
        };
        double with = end_of(play(true, 441)), small = end_of(play(true, 64)), without = end_of(play(false, 441));
        CHECK(std::fabs(with-0.375) < 0.002 && std::fabs(small-with) < 0.0005 && without > 0.47, "tempo effect: ends at %.4f, %.4f, without %.4f", with, small, without);
        std::wstring to = dir + L"\\tempo_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
        CreateDirectoryW(to.c_str(), nullptr);
        std::string err;
        CHECK(export_stems(to, q, err), "tempo stems: %s", err.c_str());
        std::vector<uint8_t> w = file_bytes(to + L"\\track_01.wav");
        size_t last = w.size(); while (last > 46 && !w[last-1] && !w[last-2]) last -= 2;
        CHECK(std::abs((int)(w.size()-44)/4 - 27562) <= 2 && std::fabs((last-44)/4/44100.0 - 0.375) < 0.002, "stem: %zu frames, tone ends at %.4f", (w.size()-44)/4, (last-44)/4/44100.0);

        // the mixdown: as playback sounds, the tempo change in its length, no first step of the next round at the end
        const std::wstring mixed = to + L"\\mix.wav";
        float peak = 0; double seconds = 0;
        q.pat.track[9].step[2].fx[1].value = 120; q.patterns[1] = q.pat;
        auto pcm = [&]() { std::vector<uint8_t> b = file_bytes(mixed); std::vector<float> x; for (size_t i = 44; i + 3 < b.size(); i += 4) x.push_back((int16_t)(b[i] | b[i+1] << 8)/32767.0f); return x; };
        CHECK(export_mixdown(mixed, q, err, peak, seconds), "mixdown: %s", err.c_str());
        std::vector<float> x = pcm();
        CHECK(std::abs((int)x.size()-27562) <= 2 && std::fabs(seconds-0.625) < 0.001, "mixdown: %zu frames, %.4f s", x.size(), seconds);
        Sound live = play(true, 256); float off = 0;
        for (size_t i = 0; i < std::min(x.size(), live.l.size()); i++) off = std::max(off, std::fabs(x[i]-live.l[i]));
        CHECK(off < 0.0002f && peak > 0.05f, "mixdown is not what is heard: %.5f, peak %.3f", off, peak);
        float rest = 0; for (size_t i = 44100*4/10; i < x.size(); i++) rest = std::max(rest, std::fabs(x[i]));
        CHECK(rest < 1e-4f, "the song starts again at the end: %.5f", rest);
        Project mix = q; mix.song = {1, 1, 1}; mix.pat.track[9].step[2].fx[1] = {}; mix.patterns[1] = mix.pat;
        CHECK(export_mixdown(mixed, mix, err, peak, seconds) && std::fabs(seconds-3) < 0.001, "three rounds: %.4f s", seconds);
        mix.song.clear();
        CHECK(export_mixdown(mixed, mix, err, peak, seconds) && std::fabs(seconds-1) < 0.001, "without a song the pattern: %.4f s", seconds);
        mix.pat.track[0].step[4] = {}; mix.instrument[0].reverb_send = 100;
        mix.pat.track[0].step[6].note = kNoteOffCut;
        CHECK(export_mixdown(mixed, mix, err, peak, seconds) && seconds > 1.2 && seconds < 21, "the reverb fades out: %.4f s", seconds);
        const std::vector<uint8_t> keep = file_bytes(mixed);
        Project silent; CHECK(!export_mixdown(mixed, silent, err, peak, seconds) && file_bytes(mixed) == keep && !std::filesystem::exists(mixed + L".part"), "a silent song leaves the old file: %s", err.c_str());

        // the transport: own playback follows, a clock from outside stays in charge
        auto run = [](Instance &in, int blocks) {
            float l[441], r[441]; AudioTime t{};
            for (int i = 0; i < blocks; ++i) {
                in.audio.begin(); t = begin_transport(in, false, false, 0, false, 0, 441);
                in.audio.render(l, r, 441, t.playing, t.ppq, t.tempo, t.rate, t.song); end_transport(in, t, 441); in.audio.end();
            }
            return t.tempo;
        };
        auto fresh = [&](Instance &in) { in.project = q; in.project_rev++; in.sample_rate = 44100; in.audio.prepare(44100); in.sync_audio(); in.local_play = true; in.local_start_serial++; };
        Instance one; fresh(one);
        double tempo = run(one, 50);                                 // 0.25 s at 120, 0.25 s at 240
        CHECK(tempo == 240 && std::fabs(one.local_ppq-1.5) < 1e-3 && one.transport.tempo == 240, "transport: %.1f at %.4f", tempo, one.local_ppq);
        one.local_play = false; CHECK(run(one, 1) == 120, "stopped: tempo of the project");
        one.local_play = true; one.local_start_serial++; CHECK(run(one, 1) == 120, "starts at the tempo of the project");
        run(one, 40); one.project.tempo = 100; one.project_rev++; one.sync_audio();
        CHECK(run(one, 1) == 100, "a tempo set by hand counts at once");
        Instance two; fresh(two); two.sync_tempo = 120;
        CHECK(run(two, 50) == 120 && std::fabs(two.local_ppq-1) < 1e-3, "MIDI clock in charge: %.4f", two.local_ppq);
        q.pat.track[9].step[2].fx[1].value = 4; q.patterns[1] = q.pat; // STP
        Instance three; fresh(three); run(three, 60);
        CHECK(!three.local_play && !three.transport.playing && std::fabs(three.local_ppq-0.75) < 1e-3, "STP ends after its step: %d %.4f", (int)three.local_play, three.local_ppq);
        three.local_play = true; three.local_start_serial++; run(three, 5);
        CHECK(three.local_play, "plays again after STP");
    }
    {   // Performance FX act on armed tracks only, and add to what the instrument sets
        Project q = base;
        q.instrument[0].cutoff = 1;
        q.pat.track[1].step[0].note = 48; q.pat.track[1].step[0].instrument = 0;
        float level = 0;
        auto track = [&](int fx, int value, bool armed = true) {
            Project r = q;
            r.perf[0] = perf_preset(fx); r.perf[0].row = 1; r.perf[0].value[1] = (int16_t)value;
            r.perf_tracks = armed ? 2 : 1;
            AudioEngine a; a.prepare(44100); a.publish(r);
            Sound s; s.l.resize(44100); s.r.resize(44100);
            a.begin();
            for (int at = 0; at < 44100; at += 100) a.render(&s.l[at], &s.r[at], 100, true, at/22050.0, 120, 44100, false);
            a.end();
            level = a.take_level(1);
            return s;
        };
        auto crossings = [](const Sound &s) { int n = 0; for (int i = 20001; i < 40000; ++i) n += (s.l[i-1] < 0) != (s.l[i] < 0); return n; };
        Sound dry = track(kPerfVolume, 0);
        CHECK(std::fabs(dry.rms(0.1, 0.9)-plain) < 0.01 && level > 0.2 && level < 0.3, "track level %.3f, meter %.3f", dry.rms(0.1, 0.9), level);
        CHECK(track(kPerfVolume, -100).rms(0.1, 0.9) < 1e-4, "volume -100");
        double quieter = track(kPerfVolume, -10).rms(0.1, 0.9)/plain;
        CHECK(quieter > 0.2 && quieter < 0.9, "volume -10: x%.2f", quieter);
        CHECK(std::fabs(track(kPerfVolume, -100, false).rms(0.1, 0.9)-plain) < 0.01, "effect on a track that is not armed");
        CHECK(std::abs(crossings(track(kPerfTune, 12)) - 2*crossings(dry)) <= 4, "tune +12");
        Sound left = track(kPerfPanning, -100);
        CHECK(left.rms(0.1, 0.9) > 0.1 && left.rms(0.1, 0.9, true) < 1e-4, "panning -100");
        CHECK(track(kPerfLowPass, -90).rms(0.1, 0.9) < plain*0.2, "low-pass on an instrument without filter");
        CHECK(track(kPerfHighPass, -90).rms(0.1, 0.9) > plain*0.8, "high-pass at 40 Hz");
        CHECK(track(kPerfOverdrive, 100).rms(0.1, 0.9) > plain*1.5, "overdrive");
        Sound echo = track(kPerfDelay, 100);
        CHECK(std::fabs(echo.rms(0.6, 0.95)-dry.rms(0.6, 0.95)) > 0.02, "delay send");

        // Position effects on a rising ramp: the value tells the place in the sample. A step is 5512.5 frames.
        q = base;
        q.instrument[0].source_path = to_utf8(ramp); q.instrument[0].play_mode = 0;
        q.pat.track[1].step[0].note = 60;            // as recorded
        auto at = [](const Sound &s, double step) { return s.l[(size_t)(step*5512.5)+300]/0.9; };   // 0-1, 7 ms into the step
        const double skip = 300/44100.0, one = 5512.5/44100;
        auto near_to = [](double a, double b) { return std::fabs(a-b) < 0.004; };
        Sound plain_ramp = track(kPerfPosition, 0);
        CHECK(near_to(at(plain_ramp, 0), skip) && near_to(at(plain_ramp, 4), skip+4*one), "ramp %.3f %.3f", at(plain_ramp, 0), at(plain_ramp, 4));
        CHECK(near_to(at(track(kPerfPosition, 25), 0), 0.25+skip), "sample position");
        CHECK(near_to(at(track(kPerfPosition, 25, false), 0), skip), "sample position on a track that is not armed");
        Sound cut = track(kPerfEnd, -50);
        CHECK(cut.rms(0.4, 0.49) > 0.3 && cut.rms(0.55, 0.9) == 0, "sample end %.3f %.3f", cut.rms(0.4, 0.49), cut.rms(0.55, 0.9));
        CHECK(near_to(at(track(kPerfDirection, 1), 0), 1-skip), "sample playback reversed");
        Sound again = track(kPerfRepeat, 7);        // every 2 steps
        CHECK(near_to(at(again, 1), skip+one) && near_to(at(again, 2), skip) && near_to(at(again, 3), skip+one) && near_to(at(again, 6), skip),
              "step repeater %.3f %.3f %.3f", at(again, 1), at(again, 2), at(again, 6));
        again = track(kPerfRepeat, 9);              // every half step
        CHECK(near_to(at(again, 0.5), skip) && near_to(at(again, 3.5), skip), "step repeater 1/2");
        // Loop 40-60 %, position +50: the loop keeps its length
        q.instrument[0].play_mode = 1; q.instrument[0].loop1 = 26214; q.instrument[0].loop2 = 39321;
        Sound moved = track(kPerfPosition, 50);
        CHECK(near_to(at(moved, 0), 0.5+skip) && near_to(at(moved, 2), 0.5+skip+2*one-0.2), "loop pushed along: %.3f %.3f", at(moved, 0), at(moved, 2));
        // Pattern effects: steps 1-8 hold notes with their own start through FX_POSITION (10, 20, ...)
        q.instrument[0].play_mode = 0;
        q.pat.track[1].length = 7;
        for (int i = 0; i < 8; ++i) {
            q.pat.track[1].step[i].note = 48; q.pat.track[1].step[i].instrument = 0;
            q.pat.track[1].step[i].fx[0] = {22, (uint8_t)(10*i)};
        }
        auto played = [&](const Sound &s) { std::string o; for (int i = 0; i < 8; ++i) o += (char)('1' + (int)std::lround((at(s, i)-skip)*10)); return o; };
        std::string fwd = played(track(kPerfPlayMode, 0)), back = played(track(kPerfPlayMode, 1)), rnd = played(track(kPerfPlayMode, 2));
        CHECK(fwd == "12345678" && back == "87654321", "play mode %s %s", fwd.c_str(), back.c_str());
        CHECK(rnd != fwd && rnd.find_first_not_of("12345678") == std::string::npos, "random %s", rnd.c_str());
        CHECK(played(track(kPerfPlayMode, 3)) == "12341234", "C1 %s", played(track(kPerfPlayMode, 3)).c_str());
        CHECK(played(track(kPerfPatternLength, 2)) == "12121212", "pattern length 2");
        CHECK(played(track(kPerfPatternLength, 3, false)) == "12341234", "pattern length needs no armed track");
        // the repeater on a MIDI track
        q.pat.track[8].step[0].note = 48; q.pat.track[8].step[0].instrument = 48;
        q.perf[0] = perf_preset(kPerfRepeat); q.perf[0].row = 1; q.perf[0].value[1] = 8; q.perf_tracks = 1 << 8;
        AudioEngine a; a.prepare(44100); a.publish(q);
        int ons = 0; std::vector<float> l(44100), r(44100);
        a.begin();
        for (int n = 0; n < 44100; n += 100) a.render(&l[n], &r[n], 100, true, n/22050.0, 120, 44100, false, nullptr, nullptr,
            [](void *c, int, int, int note, bool on, float, int) { if (on && note == 60) ++*(int *)c; return true; }, &ons);
        a.end();
        CHECK(ons == 8, "MIDI repeats: %d", ons);
        CHECK(perf_text(kPerfRepeat, 9) == "1/2" && perf_text(kPerfPlayMode, 22) == "C20" && perf_text(kPerfPatternLength, 8) == "128" &&
              perf_text(kPerfDirection, 1) == "<<<" && perf_text(kPerfTune, 5) == "+5" && perf_text(kPerfVolume, 0) == "---", "effect values as text");
    }
    // LFO amount (not the envelope's) and speed in steps: square, 8 steps = 1 s at 120 BPM
    Project p = base;
    Envelope &amp = p.instrument[0].envelope[0]; Lfo &al = p.instrument[0].lfo[0];
    amp.enable = 1; amp.loop = 1; amp.amount = 1; al.shape = 3; al.speed = 3; al.amount = 0;
    Sound s = play_note(p, 1);
    CHECK(std::fabs(s.rms(0.6, 0.9)/plain-1) < 0.02, "LFO amount 0 still modulates");
    al.amount = 1; s = play_note(p, 1);
    CHECK(s.rms(0.1, 0.45) > plain*0.95 && s.rms(0.55, 0.95) < plain*0.02, "amp LFO %.4f %.4f", s.rms(0.1, 0.45), s.rms(0.55, 0.95));
    al.amount = 0.5f; s = play_note(p, 1);
    CHECK(std::fabs(s.rms(0.55, 0.95)/plain-0.5) < 0.03, "amp LFO half %.3f", s.rms(0.55, 0.95)/plain);

    // loop 2, one-shot staircase up (shape 112: 2 steps) over 0.8 s; note off does not cut it
    amp.loop = 2; amp.decay = 800; al.shape = 112; al.amount = 0; al.sustain = 0;
    s = play_note(p, 1.2, 0.1);
    CHECK(s.rms(0.05, 0.35) < plain*0.02 && s.rms(0.45, 0.75) > plain*0.95 && s.rms(0.85, 1.1) == 0,
          "WT env %.4f %.4f %.4f", s.rms(0.05, 0.35), s.rms(0.45, 0.75), s.rms(0.85, 1.1));
    // freeze point: held, then released over 100 ms
    amp.release = 100; al.shape = 0; al.sustain = 50;
    s = play_note(p, 1.5, 1.0);
    CHECK(std::fabs(s.rms(0.6, 0.95)/plain - std::sqrt(0.5)) < 0.03 && s.rms(1.15, 1.4) == 0,
          "WT freeze %.3f, after release %.4f", s.rms(0.6, 0.95)/plain, s.rms(1.15, 1.4));
    // loop 3: gate shape 48 (2 pulses of 50 %) over 8 steps
    amp.loop = 3; al.shape = 48; al.speed = 3; al.amount = 1; al.sustain = 0;
    s = play_note(p, 1);
    CHECK(s.rms(0.05, 0.2) > plain*0.95 && s.rms(0.3, 0.45) < plain*0.02 && s.rms(0.55, 0.7) > plain*0.95 && s.rms(0.8, 0.95) < plain*0.02,
          "WT LFO %.4f %.4f %.4f %.4f", s.rms(0.05, 0.2), s.rms(0.3, 0.45), s.rms(0.55, 0.7), s.rms(0.8, 0.95));

    // pan and cutoff with loop 3
    p = base;
    Instrument *in = &p.instrument[0];
    in->envelope[1].enable = 1; in->envelope[1].loop = 3; in->lfo[1].shape = 48; in->lfo[1].speed = 8; in->lfo[1].amount = 1;
    s = play_note(p, 1);
    CHECK(s.rms(0.05, 0.2) < plain*0.02 && s.rms(0.05, 0.2, true) > plain*0.9 && s.rms(0.3, 0.45, true) < plain*0.02, "WT pan");
    p = base; in = &p.instrument[0];
    in->filter_enable = true; in->cutoff = 0.5f;
    in->envelope[2].enable = 1; in->envelope[2].loop = 3; in->lfo[2].shape = 48; in->lfo[2].speed = 8; in->lfo[2].amount = 0.5f;
    s = play_note(p, 1);
    CHECK(s.rms(0.05, 0.2) > plain*0.8 && s.rms(0.35, 0.45) < plain*0.1, "WT cutoff %.4f %.4f", s.rms(0.05, 0.2), s.rms(0.35, 0.45));

    // fine tune envelope: +100 cents once the attack is over
    p = base; in = &p.instrument[0];
    int before = play_note(p, 2).crossings(0.5, 2);
    in->envelope[5].enable = 1; in->envelope[5].amount = 1;
    int after = play_note(p, 2).crossings(0.5, 2);
    CHECK(std::fabs((double)after/before - std::pow(2, 1/12.0)) < 0.004, "fine tune %d -> %d", before, after);

    // grain position and length: the ramp's value tells where the grain is
    p = base; in = &p.instrument[0];
    in->source_path = to_utf8(ramp); in->play_mode = 7; in->grain_length = 441; in->grain_position = 13107; in->grain_shape = 0; in->grain_type = 0;
    double low = play_note(p, 0.5).rms(0.1, 0.4);
    in->envelope[4].enable = 1; in->envelope[4].amount = 0.5f;
    double high = play_note(p, 0.5).rms(0.1, 0.4);
    CHECK(std::fabs(low-0.18) < 0.01 && std::fabs(high-0.63) < 0.01, "grain position %.3f -> %.3f", low, high);
    in->envelope[4].enable = 0; in->grain_position = 32768;
    auto spread = [&]() { Sound x = play_note(p, 0.9); auto r = std::minmax_element(x.l.begin()+4410, x.l.end()); return *r.second-*r.first; };
    float narrow = spread();
    in->envelope[3].enable = 1; in->envelope[3].amount = 0.5f;   // wavetable position bit: no effect on grains
    CHECK(std::fabs(spread()-narrow) < 0.001, "wavetable bit moved the grain length");
    in->envelope[3].enable = 2;
    CHECK(narrow < 0.02 && spread() > 0.3, "grain length %.3f -> %.3f", narrow, spread());

    // saving a loaded project keeps envelope changes and every other byte
    std::wstring src = dir + L"\\engine_src", dst = dir + L"\\engine_dst", stems = dir + L"\\engine_stems";
    auto cleanup = [&]() {
        for (const std::wstring &d : {src, dst, stems}) {
            for (const wchar_t *sub : {L"\\instruments", L"\\patterns", L"\\samples", L""}) {
                for (const std::wstring &f : dir_list(d + sub + L"\\*", false)) DeleteFileW((d + sub + L"\\" + f).c_str());
                RemoveDirectoryW((d + sub).c_str());
            }
        }
    };
    cleanup();
    std::string err; LoadReport rep;
    Project made; made.name = "engine_src";
    CHECK(save_project_folder(src, made, err), "make project: %s", err.c_str());
    std::vector<uint8_t> pti = make_pti(9, 372, 64);
    for (int i = 76; i < 244; ++i) pti[16+(size_t)i] = 0;
    putf(pti, 16+76, 1); put16(pti, 16+76+6, 25); pti[16+76+19] = 1;
    write_bytes(src + L"\\instruments\\1 kick.pti", pti);
    Project q;
    CHECK(load_project_folder(src, q, rep, err) && q.instrument[0].envelope[0].attack == 25, "load: %s", err.c_str());
    q.name = "engine_dst";
    q.instrument[0].envelope[0].attack = 1234; q.instrument[0].envelope[2].loop = 3; q.instrument[0].lfo[2].shape = 77;
    q.instrument[0].lfo[2].amount = 0.25f; q.instrument[0].edited = q.instrument[0].env_edited = true;
    CHECK(save_project_folder(dst, q, err), "save: %s", err.c_str());
    Project back;
    CHECK(load_project_folder(dst, back, rep, err), "reload: %s", err.c_str());
    const Instrument &b = back.instrument[0];
    CHECK(!memcmp(b.envelope, q.instrument[0].envelope, sizeof b.envelope) && !memcmp(b.lfo, q.instrument[0].lfo, sizeof b.lfo), "envelopes lost on save");
    std::vector<uint8_t> out = file_bytes(dst + L"\\instruments\\1 kick.pti");
    CHECK(out.size() == pti.size(), "size %zu", out.size());
    int other = 0;
    for (size_t i = 0; i < out.size() && i < pti.size(); ++i) if (out[i] != pti[i] && !(i >= 92 && i < 260) && !(i >= 388 && i < 392)) other++;
    CHECK(!other, "%d other bytes changed", other);
    // a DAW state from before version 6 knows no envelopes: the file keeps its own
    for (Envelope &e : q.instrument[0].envelope) e = Envelope{};
    for (Lfo &l : q.instrument[0].lfo) l = Lfo{};
    q.instrument[0].env_edited = false;
    for (const wchar_t *sub : {L"\\instruments", L"\\patterns", L"\\samples", L""}) {
        for (const std::wstring &f : dir_list(dst + sub + L"\\*", false)) DeleteFileW((dst + sub + L"\\" + f).c_str());
        RemoveDirectoryW((dst + sub).c_str());
    }
    CHECK(save_project_folder(dst, q, err) && load_project_folder(dst, back, rep, err) && back.instrument[0].envelope[0].attack == 25,
          "unknown envelopes overwrote the file");
    q.instrument[0].edited = q.instrument[0].env_edited = true;
    EditorPrefs prefs; Project st;
    std::vector<uint8_t> bytes = save_state(q, prefs);
    CHECK(load_state(st, prefs, bytes.data(), bytes.size()) && st.instrument[0].edited && st.instrument[0].env_edited, "edited flags in the state");

    {   // .pti export: stereo as the Tracker keeps it, first all of the left side, then all of the right
        const int n = 1000;
        std::vector<uint8_t> two = make_wav(44100, 16, 2, n, 1, false);
        for (int i = 0; i < n; i++) { put16(two, two.size()-4*n+4*i, (uint16_t)(int16_t)(i*20)); put16(two, two.size()-4*n+4*i+2, (uint16_t)(int16_t)(-i*10)); }
        const std::wstring pair = dir + L"\\engine_stereo.wav", to = dir + L"\\pti_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
        write_bytes(pair, two);
        CreateDirectoryW(to.c_str(), nullptr);
        Project x = base;
        x.instrument[4] = x.instrument[0]; x.instrument[4].source_path = to_utf8(pair); x.instrument[4].sample = "Wide pad"; x.instrument[4].volume = 33; x.instrument[4].glide = 21;
        x.instrument[0].sample = "sine.wav";
        CHECK(export_instruments(to, x, err), "instruments: %s", err.c_str());
        std::vector<uint8_t> f = file_bytes(to + L"\\05 Wide pad.pti");
        CHECK(f.size() == 392u+4*n && file_bytes(to + L"\\01 sine.pti").size() == 392u+2*44100, "file sizes %zu %zu", f.size(), file_bytes(to + L"\\01 sine.pti").size());
        auto at = [&](size_t i) { return f.size() >= 392u+4*n ? (int)(int16_t)(f[392+2*i] | f[393+2*i] << 8) : -1; };
        CHECK(at(0) == 0 && at(1) == 20 && at(999) == 19980 && at(1000) == 0 && at(1001) == -10 && at(1999) == -9990, "order of the channels: %d %d %d", at(1), at(1001), at(1999));
        ce::InstrumentInfo ii; std::string why;
        CHECK(ce::read_instrument_file(f.data(), f.size(), f.size(), ii, why) && ii.in.volume == 33 && ii.in.glide == 21 && ii.in.sample == "Wide pad", "header: '%s' %d", ii.in.sample.c_str(), ii.in.volume);
        // and read again, as an instrument that was loaded from the .pti
        Project y = base; y.instrument[4] = x.instrument[4]; y.instrument[4].source_path = to_utf8(to + L"\\05 Wide pad.pti");
        std::vector<float> xs, ys;
        CHECK(load_sample_audio(x, 4, xs) && load_sample_audio(y, 4, ys) && xs == ys && xs.size() == 2u*n, "read again: %zu %zu", xs.size(), ys.size());
        {   // beat slices of other programs: the header announces 10 frames more than the file has (it was silent)
            std::vector<uint8_t> d = make_pti(9, 372, 8000);
            const int frames = 4010;
            d[16+44] = frames & 255; d[16+45] = frames >> 8; d[16+60] = 5; d[16+253] = 0; put16(d, 16+260, 50); d[16+262] = 0;
            for (int i = 76; i < 244; ++i) d[16+(size_t)i] = 0;
            d[16+360] = 2; put16(d, 16+264, 0); put16(d, 16+266, 32768); d[16+263] = 0; d[16+368] = 0; d[16+369] = 0; d[16+370] = 16;
            for (int i = 0; i < 4000; ++i) put16(d, 392+(size_t)i*2, (uint16_t)(int16_t)(i < 2005 ? 8000 : -8000));
            write_bytes(to + L"\\slices.pti", d);
            Project z; Instrument &w = z.instrument[0]; std::vector<float> a;
            CHECK(ce::read_instrument_file(d.data(), d.size(), d.size(), ii, why), "%s", why.c_str());
            w = ii.in; w.active = true; w.source_path = to_utf8(to + L"\\slices.pti");
            CHECK(load_sample_audio(z, 0, a) && a.size() == 2u*frames && a[0] > 0.2f && a[2*3999] < -0.2f && a[2*4000] == 0 && a[2*4009+1] == 0, "too long a header: %zu", a.size());
            float got[2] = {};
            for (int k = 0; k < 2; ++k) {        // note 24 and 25 = MIDI 36 and 37
                AudioEngine en; en.prepare(44100); en.publish(z); en.begin(); en.key(0, 36+k, true, 1, 44100, 1);
                float l[256], r[256]; en.render(l, r, 256, false, 0, 120, 44100, false); en.end(); got[k] = l[200];
            }
            CHECK(got[0] > 0.01f && got[1] < -0.01f, "slices are heard: %.3f %.3f", got[0], got[1]);
            w.tune = 0; w.fine_tune = 0;
            // played by hand: the first slice goes on into the second one while the key is held, with a position
            auto last_level = [&](const Live &live, int pitch, int blocks, long long *at) {
                AudioEngine en; en.prepare(44100); en.publish(z); en.begin(); en.key(0, pitch, true, 1, 44100, 1, live);
                float l[256], r[256], out = 0;
                for (int k = 0; k < blocks; ++k) { en.render(l, r, 256, false, 0, 120, 44100, false); out = l[255]; if (at) at[k] = en.live_position(0); }
                CHECK(en.live_position(1) == -1, "another instrument");
                en.end(); return out;
            };
            long long where[16] = {};
            const float stop = last_level({}, 36, 9, nullptr), on = last_level({true}, 36, 9, where);
            CHECK(stop == 0 && on < -0.01f, "through the next slice: %g %g", stop, on);
            CHECK(where[0] >= 254 && where[0] <= 257 && where[1] > where[0] && where[8] > 2005, "the position moves, a slice at its own speed: %lld %lld %lld", where[0], where[1], where[8]);
            CHECK(last_level({true}, 36, 16, where) == 0 && where[15] == -1, "silent behind the end: %lld", where[15]);
            // Sample Editor: only the selection, at the pitch of the key, whatever the play mode is
            const Live part{true, 3000, 3600};
            CHECK(last_level(part, 48, 1, where) < -0.01f && where[0] >= 3000 && where[0] < 3300, "selection: %lld", where[0]);
            const long long slow = where[0]-3000; last_level(part, 60, 1, where);
            CHECK(std::llabs((where[0]-3000) - 2*slow) <= 2, "an octave up is twice as fast: %lld %lld", slow, where[0]-3000);
            last_level(part, 60, 6, where); CHECK(where[5] == -1, "ends with the selection: %lld", where[5]);
            write_bytes(to + L"\\short.pti", make_pti(9, 372, 0)); w.source_path = to_utf8(to + L"\\short.pti");
            CHECK(!load_sample_audio(z, 0, a), "no sample in the file");
        }
        const std::wstring again = to + L"\\again"; CreateDirectoryW(again.c_str(), nullptr);
        y.instrument[4].volume = 44; y.instrument[4].edited = true;
        CHECK(export_instruments(again, y, err), "from .pti: %s", err.c_str());
        std::vector<uint8_t> g = file_bytes(again + L"\\05 Wide pad.pti");
        CHECK(g.size() == f.size() && std::equal(g.begin()+392, g.end(), f.begin()+392) && ce::read_instrument_file(g.data(), g.size(), g.size(), ii, why) && ii.in.volume == 44, "copied with the changes: %d", ii.in.volume);
        CHECK(export_samples(again, y, err), "samples: %s", err.c_str());
        x = Project(); CHECK(!export_instruments(again, x, err) && !err.empty(), "nothing to export");
        char env[MAX_PATH] = {}; GetEnvironmentVariableA("PTVST_TEST_PROJECTS", env, MAX_PATH);
        LoadReport lr; Project real;
        if (env[0] && load_project_folder(from_utf8(env) + L"\\Isobutane - Fifuci", real, lr, err)) {
            const std::wstring all = to + L"\\real"; CreateDirectoryW(all.c_str(), nullptr);
            float peak = 0; double seconds = 0; const DWORD t0 = GetTickCount();
            CHECK(export_mixdown(all + L"\\mix.wav", real, err, peak, seconds), "real song: %s", err.c_str());
            printf("  mixdown of a real song: %.1f s of music in %.1f s, peak %.2f\n", seconds, (GetTickCount()-t0)/1000.0, peak);
            CHECK(export_instruments(all, real, err), "real instruments: %s", err.c_str());
            int active = 0, files = 0; for (const Instrument &i : real.instrument) active += i.active;
            for (const std::wstring &name : dir_list(all + L"\\*.pti", false)) { (void)name; files++; }
            CHECK(active > 0 && files == active, "%d of %d instruments", files, active);
            std::filesystem::remove_all(all);
        }
    }

    // stems are as loud as playback
    Project song = base;
    song.pat.track[0].step[0].note = 48; song.tempo = 120;
    song.patterns.clear(); song.patterns[1] = song.pat; song.pattern = 1; song.song = {1};
    CreateDirectoryW(stems.c_str(), nullptr);
    CHECK(export_stems(stems, song, err), "stems: %s", err.c_str());
    std::vector<uint8_t> w = file_bytes(stems + L"\\track_01.wav");
    double sum = 0; int count = 0;
    for (size_t i = 44 + 4*4410; i + 1 < w.size() && count < 30000; i += 4, ++count) {
        double x = (int16_t)(w[i] | (w[i+1] << 8)) / 32768.0; sum += x*x;
    }
    double stem = count ? std::sqrt(sum/count) : 0;
    CHECK(std::fabs(stem/plain-1) < 0.02, "stem level %.4f, playback %.4f", stem, plain);
    {   // the mixer: volumes on the Tracker's curve, stems sound the same, master level is what comes out
        auto heard = [&](float *peak) {
            AudioEngine a; a.prepare(44100); a.publish(song);
            Sound s; s.l.resize(22050); s.r.resize(22050);
            a.begin();
            for (int at = 0; at < 22050; at += 441) a.render(&s.l[at], &s.r[at], 441, true, at/22050.0, 120, 44100, 1);
            a.end();
            for (int i = 0; i < 2; i++) { peak[i] = a.take_master(i); if (a.take_master(i) != 0) peak[i] = -1; }
            return s;
        };
        const std::pair<int, double> curve[] = {{100, 1.9953}, {86, 1.0}, {80, 0.7586}, {0, 0.0}};
        for (auto [volume, gain] : curve) {
            song.mix[0].volume = (uint8_t)volume;
            float peak[2]; Sound now = heard(peak);
            CHECK(std::fabs(now.rms(0.1, 0.4) - plain*gain) < 0.004, "volume %d: %.4f, wanted %.4f", volume, now.rms(0.1, 0.4), plain*gain);
            float top = 0; for (float x : now.l) top = std::max(top, std::abs(x));
            CHECK(std::fabs(peak[0]-top) < 1e-4 && std::fabs(peak[1]-top) < 0.01, "master %.4f %.4f, output %.4f", peak[0], peak[1], top);
        }
        song.mix[0].volume = 70; song.mix[0].pan = 80;
        float peak[2]; Sound panned = heard(peak);
        CHECK(peak[1] > peak[0]*2 && peak[0] > 0, "master with pan: %.4f %.4f", peak[0], peak[1]);
        std::wstring again = dir + L"\\mix_stems_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
        CreateDirectoryW(again.c_str(), nullptr);
        CHECK(export_stems(again, song, err), "stems: %s", err.c_str());
        w = file_bytes(again + L"\\track_01.wav");
        double of[2]{}; int frames = 0;
        for (size_t i = 44 + 4*4410; i + 3 < w.size() && frames < 13230; i += 4, ++frames)
            for (int c = 0; c < 2; c++) { double x = (int16_t)(w[i+2*c] | (w[i+2*c+1] << 8)) / 32768.0; of[c] += x*x; }
        for (int c = 0; c < 2; c++) {
            double have = frames ? std::sqrt(of[c]/frames) : 0, want = panned.rms(0.1, 0.4, c == 1);
            CHECK(want > 0.01 && std::fabs(have/want-1) < 0.02, "stem side %d: %.4f, playback %.4f", c, have, want);
        }
    }
    cleanup();
    DeleteFileW(sine.c_str()); DeleteFileW(ramp.c_str());
}

static void grp_screens()
{
    using namespace ptv;
    // ---- instrument files like cFileManager::loadInstrumentFormFileStruct ----
    {
        std::vector<uint8_t> d = make_pti(9, 372, 64);
        ce::InstrumentInfo ii;
        std::string err;
        CHECK(ce::read_instrument_file(d.data(), 392, d.size(), ii, err), "v9: %s", err.c_str());
        const Instrument &i = ii.in;
        CHECK(i.active && i.sample == "kick.wav" && i.play_mode == 1 && ii.data_offset == 392, "v9 head: %d '%s' %d %u", i.active, i.sample.c_str(), i.play_mode, ii.data_offset);
        CHECK(i.start == 100 && i.loop1 == 200 && i.loop2 == 300 && i.end == 65535 && i.slices == 3 && i.glide == 7, "v9 points");
        CHECK(i.cutoff == 0.5f && i.resonance == 2.15f && i.filter_type == 1 && i.filter_enable, "v9 filter");
        CHECK(i.tune == -12 && i.fine_tune == 25 && i.volume == 50 && i.panning == 75 && i.delay_send == 40, "v9 values %d %d %d %d", i.tune, i.fine_tune, i.volume, i.panning);
        CHECK(i.reverb_send == 60 && i.overdrive == 10 && i.bit_depth == 12, "v9 effects %d %d %d", i.reverb_send, i.overdrive, i.bit_depth);
        std::vector<uint8_t> m = make_pti(9, 372, 0, false);   // metadata only, no CRC
        CHECK(ce::read_instrument_file(m.data(), m.size(), m.size(), ii, err) && ii.data_offset == 388, "no CRC: %u", ii.data_offset);
        std::vector<uint8_t> o = make_pti(4, 368, 0);            // old, 4 bytes smaller
        CHECK(ce::read_instrument_file(o.data(), o.size(), o.size(), ii, err), "v4: %s", err.c_str());
        CHECK(ii.in.reverb_send == 0 && ii.in.overdrive == 0 && ii.in.bit_depth == 16 &&
                  ii.in.volume == ce::volume_1300_to_1302(ce::volume_1117_to_1118(50)),
              "v4 recovery: %d %d %d vol %d", ii.in.reverb_send, ii.in.overdrive, ii.in.bit_depth, ii.in.volume);
        std::vector<uint8_t> bad = make_pti(9, 300, 0);
        CHECK(!ce::read_instrument_file(bad.data(), bad.size(), bad.size(), ii, err), "wrong size taken");
        bad = make_pti(10, 372, 0);
        CHECK(!ce::read_instrument_file(bad.data(), bad.size(), bad.size(), ii, err), "version 10 taken");
        bad = make_pti(9, 372, 0);
        bad[10] = 8;
        CHECK(!ce::read_instrument_file(bad.data(), bad.size(), bad.size(), ii, err), "mixed version bytes taken");
        CHECK(!ce::read_instrument_file(d.data(), 100, d.size(), ii, err), "short read taken");
        bad = make_pti(9, 372, 0);
        bad[0] = 'X';
        CHECK(!ce::read_instrument_file(bad.data(), bad.size(), bad.size(), ii, err), "not TI taken");
    }
    // ---- texts as the CE instrument editor shows them ----
    {
        char b[32];
        screens::volume_text(0, b, sizeof b);
        CHECK(!strcmp(b, "-inf dB"), "volume 0: %s", b);
        screens::volume_text(50, b, sizeof b);
        CHECK(!strcmp(b, "0.00 dB"), "volume 50: %s", b);
        screens::volume_text(100, b, sizeof b);
        CHECK(!strcmp(b, "24.00 dB"), "volume 100: %s", b);
        screens::send_text(100, b, sizeof b);
        CHECK(!strcmp(b, "0.00 dB"), "send 100: %s", b);
        screens::send_text(0, b, sizeof b);
        CHECK(!strcmp(b, "-inf dB"), "send 0: %s", b);
        Instrument in;
        CHECK(!strcmp(screens::filter_name(in), "Disabled") && screens::instrument_label(2, in) == "3.", "empty instrument");
        in.active = true; in.sample = "kick.wav"; in.filter_enable = true; in.filter_type = 2;
        CHECK(!strcmp(screens::filter_name(in), "Band-pass") && screens::instrument_label(2, in) == "3. kick.wav", "label '%s'", screens::instrument_label(2, in).c_str());
    }
    // ---- a folder to browse: build\test\out\browse ----
    std::wstring root = ptv::from_utf8(g_out) + L"\\browse";
    {
        // clear what an earlier run left (only this test folder)
        SHFILEOPSTRUCTW op = {};
        std::wstring from = root + L'\0';
        op.wFunc = FO_DELETE;
        op.pFrom = from.c_str();
        op.fFlags = FOF_NO_UI;
        if (GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES) SHFileOperationW(&op);
    }
    CreateDirectoryW(root.c_str(), nullptr);
    for (const wchar_t *d : {L"Drums", L"zeta", L".git", L"Workspace"}) CreateDirectoryW((root + L"\\" + d).c_str(), nullptr);
    write_bytes(root + L"\\A.WAV", make_wav(44100, 16, 1, 1000, 1, false));
    write_bytes(root + L"\\b.wav", std::vector<uint8_t>(64, 7));
    write_bytes(root + L"\\inst.pti", make_pti(9, 372, 16));
    write_bytes(root + L"\\notes.txt", std::vector<uint8_t>(4, 1));
    write_bytes(root + L"\\.hidden.wav", make_wav(44100, 16, 1, 10, 1, false));
    write_bytes(root + L"\\hid.wav", make_wav(44100, 16, 1, 10, 1, false));
    SetFileAttributesW((root + L"\\hid.wav").c_str(), FILE_ATTRIBUTE_HIDDEN);
    write_bytes(root + L"\\Drums\\snare.wav", make_wav(48000, 32, 2, 480, 3, true));
    {
        screens::Browser b;
        screens::browse(b, root + L"\\");
        std::string all;
        for (const screens::Entry &e : b.items) all += screens::entry_text(e) + "|";
        CHECK(all == "/..|/Drums|/zeta|A.WAV|b.wav|inst.pti|", "list: %s", all.c_str());
        CHECK(b.dir == root, "trailing backslash kept");
        b.sel = 1;
        CHECK(screens::browse_enter(b) && b.dir == root + L"\\Drums" && b.items.size() == 2 &&
                  screens::entry_text(b.items[1]) == "snare.wav", "into Drums: %zu", b.items.size());
        b.sel = 0;
        CHECK(screens::browse_enter(b) && b.dir == root && b.sel == 1, "/.. back: sel %d", b.sel);
        b.sel = 3;
        CHECK(!screens::browse_enter(b) && b.dir == root, "Enter on a file");
        CHECK(screens::entry_path(b, b.items[3]) == root + L"\\A.WAV", "path");
        screens::browse(b, L"C:\\");
        CHECK(b.dir == L"C:\\" && !b.items.empty() && b.items[0].up, "C: root");
        screens::browse_up(b);
        CHECK(b.dir.empty() && b.sel >= 0 && b.sel < (int)b.items.size() && screens::entry_text(b.items[b.sel]) == "C:",
              "drive list: %zu, sel %d", b.items.size(), b.sel);
        CHECK(screens::browse_enter(b) && b.dir == L"C:\\", "into C:");
        screens::browse(b, root + L"\\missing");
        CHECK(b.items.size() == 1 && b.items[0].up, "missing folder: %zu", b.items.size());
    }
    // ---- WAV facts ----
    {
        screens::WavInfo w = screens::read_wav_info(root + L"\\A.WAV");
        CHECK(w.ok && w.rate == 44100 && w.bits == 16 && w.channels == 1 && w.frames == 1000 && w.format == 1, "A.WAV: %d %d %d %u", w.rate, w.bits, w.channels, w.frames);
        w = screens::read_wav_info(root + L"\\Drums\\snare.wav");
        CHECK(w.ok && w.rate == 48000 && w.bits == 32 && w.channels == 2 && w.frames == 480 && w.format == 3, "extensible: %d %d %d %u fmt %d", w.rate, w.bits, w.channels, w.frames, w.format);
        CHECK(!screens::read_wav_info(root + L"\\b.wav").ok, "junk read as WAV");
        std::vector<std::string> fi = screens::file_info(root + L"\\A.WAV");
        CHECK(fi.size() == 5 && fi[0] == "A.WAV" && fi[1] == "WAV, 44100 Hz" && fi[2] == "16 bit, mono" && fi[3] == "0.02 s" && fi[4] == "1000 samples",
              "info: %s / %s / %s", fi.size() > 1 ? fi[1].c_str() : "", fi.size() > 2 ? fi[2].c_str() : "", fi.size() > 3 ? fi[3].c_str() : "");
        fi = screens::file_info(root + L"\\inst.pti");
        CHECK(fi.size() == 4 && fi[1] == "Tracker instrument" && fi[2] == "Sample: kick.wav" && fi[3] == "Mode: Forward loop", "pti info");
    }

    // ---- the screens in the plugin window ----
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    start_inst(in);
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    v->lpVtbl->attached(v, parent, "HWND");
    HWND child = GetWindow(parent, GW_CHILD);
    const int W = 1600, H = 900;
    view_size(v, W, H);
    PtvstTestInfo *ti = g_info();
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->screen == 0, "start screen %d", ti->screen);
    // F2: Instrument Parameters of an empty slot, as the Tracker shows it
    CHECK(v->lpVtbl->onKeyDown(v, 0, 41, 0) == Steinberg_kResultTrue, "F2 refused");
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->screen == 1 && ti->params_page == 0 && ti->params_col == 0, "F2: screen %d page %d", ti->screen, ti->params_page);
    const char *names1[8] = {"Volume", "Panning", "Tune", "Finetune", "Filter Type", "Cutoff", "Resonance", "More"};
    const char *values1[8] = {"-inf dB", "-50", "0", "0", "Disabled", "0", "0", ""};
    for (int i = 0; i < 8; i++)
        CHECK(!strcmp(ti->param_name[i], names1[i]) && !strcmp(ti->param_value[i], values1[i]), "page 1 col %d: '%s' '%s'", i, ti->param_name[i], ti->param_value[i]);
    CHECK(ti->param_col[0][0] == 0 && ti->param_col[7][2] == W && ti->param_col[1][0] == W / 8, "columns %d %d %d", ti->param_col[0][0], ti->param_col[7][2], ti->param_col[1][0]);
    save_bmp(child, W, H, "editor_params.bmp");
    key(child, VK_RIGHT);
    key(child, VK_RIGHT);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->params_col == 2, "Right twice: col %d", ti->params_col);
    // the chosen column has the red frame
    CHECK(pixel_at(child, W, H, ti->param_col[2][0] + 1, (ti->param_col[2][1] + ti->param_col[2][3]) / 2) == 0xcd1818, "no red frame");
    click_rect(child, ti->param_col[7]);   // More
    pixel_at(child, W, H, 0, 0);
    const char *names2[8] = {"Overdrive", "Bit depth", "Reverb send", "Delay send", "Instrument", "", "Save .pti", "Back"};
    CHECK(ti->params_page == 1 && ti->params_col == 7, "More: page %d col %d", ti->params_page, ti->params_col);
    for (int i = 0; i < 8; i++) CHECK(!strcmp(ti->param_name[i], names2[i]), "page 2 col %d: '%s'", i, ti->param_name[i]);
    CHECK(!strcmp(ti->param_value[2], "-inf dB") && !strcmp(ti->param_value[4], "MIDI Mapping"), "page 2 values");
    save_bmp(child, W, H, "editor_effects.bmp");
    key(child, VK_RETURN);                   // on Back: page 1 again
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->params_page == 0, "Enter on Back: page %d", ti->params_page);
    v->lpVtbl->onKeyDown(v, 0, 14, 4);       // Ctrl+Down: next instrument
    key(child, VK_NEXT);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->cur_instr == 2, "Ctrl+Down, PgDn: instrument %d", ti->cur_instr);
    v->lpVtbl->onKeyDown(v, 0, 12, 4);
    key(child, VK_PRIOR);
    key(child, VK_PRIOR);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->cur_instr == 0, "back to the first instrument: %d", ti->cur_instr);

    // F3: Sample Loader in the test folder
    wcsncpy(ti->loader_dir, root.c_str(), 259);
    CHECK(v->lpVtbl->onKeyDown(v, 0, 42, 0) == Steinberg_kResultTrue, "F3 refused");
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->screen == 2 && ti->browse_count == 6 && !strcmp(ti->browse_item[1], "/Drums") && !strcmp(ti->browse_item[3], "A.WAV"),
          "loader: screen %d, %d entries, '%s'", ti->screen, ti->browse_count, ti->browse_item[1]);
    CHECK(!strcmp(ti->loader_info[0], "/..") && !strcmp(ti->loader_info[1], "One folder up"), "info of /..: '%s'", ti->loader_info[0]);
    for (int i = 0; i < 3; i++) key(child, VK_DOWN);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->browse_sel == 3 && !strcmp(ti->loader_info[1], "WAV, 44100 Hz") && !strcmp(ti->loader_info[2], "16 bit, mono"), "A.WAV chosen: %d '%s'", ti->browse_sel, ti->loader_info[1]);
    save_bmp(child, W, H, "editor_loader.bmp");
    key(child, VK_UP);
    key(child, VK_UP);
    key(child, VK_RETURN);                   // into /Drums
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->browse_count == 2 && !strcmp(ti->browse_item[1], "snare.wav") && strstr(ti->browse_dir, "\\Drums"), "Drums: %d '%s'", ti->browse_count, ti->browse_dir);
    key(child, VK_BACK);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->browse_count == 6 && ti->browse_sel == 1, "Backspace: %d sel %d", ti->browse_count, ti->browse_sel);
    // double click on /zeta (row 2) goes in
    int ry = ti->list_y + 2 * ti->list_row_h + ti->list_row_h / 2;
    SendMessageW(child, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(ti->files_rect[0] + 30, ry));
    pixel_at(child, W, H, 0, 0);
    CHECK(strstr(ti->browse_dir, "\\zeta") && ti->browse_count == 1, "double click: '%s'", ti->browse_dir);
    // the footer button Enter on "/.."
    click_rect(child, ti->footer_rect[0]);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->browse_count == 6 && ti->browse_sel == 2, "Enter button: %d sel %d", ti->browse_count, ti->browse_sel);
    // instrument list: Right gives it the focus, a click chooses
    key(child, VK_RIGHT);
    key(child, VK_DOWN);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->loader_focus == 1 && ti->cur_instr == 1, "instrument list: focus %d instr %d", ti->loader_focus, ti->cur_instr);
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(ti->instrs_rect[0] + 30, ti->list_y + 5 * ti->list_row_h + 3));
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->cur_instr == 5, "click on row 5: %d", ti->cur_instr);
    // the wheel over the file list moves its selection (the window is at 0,0 of the screen)
    SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)(-WHEEL_DELTA)), MAKELPARAM(ti->files_rect[0] + 30, ti->list_y + 4));
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->loader_focus == 0 && ti->browse_sel == 3, "wheel: focus %d sel %d", ti->loader_focus, ti->browse_sel);
    // VIEW menu: back to the pattern
    click_rect(child, ti->mbar[2]);
    pixel_at(child, W, H, 0, 0);
    int e_pat = menu_entry(ti, "Pattern"), e_ld = menu_entry(ti, "Sample Loader");
    CHECK(menu_entry(ti, "Fill...") == 0, "VIEW: Fill first");
    CHECK(ti->menu_open == 2 && e_pat >= 0 && e_ld >= 0 && (ti->menu_item_flags[e_ld] & 2) && !(ti->menu_item_flags[e_pat] & 2), "VIEW menu");
    if (e_pat >= 0) click_rect(child, ti->menu_item[e_pat]);
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->screen == 0, "Pattern from the menu: %d", ti->screen);
    CHECK(v->lpVtbl->onKeyDown(v, 0, 42, 0) == Steinberg_kResultTrue, "F3 again");
    pixel_at(child, W, H, 0, 0);
    CHECK(ti->screen == 2 && ti->browse_count == 6 && ti->browse_sel == 3, "the loader keeps its folder: %d sel %d", ti->browse_count, ti->browse_sel);
    v->lpVtbl->onKeyDown(v, 0, 40, 0);

    // with a real project: the values of its instruments
    char envdir[MAX_PATH] = {};
    GetEnvironmentVariableA("PTVST_TEST_PROJECTS", envdir, MAX_PATH);
    std::wstring dir = ptv::from_utf8(envdir) + L"\\Isobutane - Fifuci";
    Project pr;
    LoadReport rep;
    std::string err;
    if (envdir[0] && load_project_folder(dir, pr, rep, err)) {
        wcsncpy(ti->open_dir, dir.c_str(), 259);
        v->lpVtbl->onKeyDown(v, 'o', 0, 4);
        int first = -1;
        for (int i = 0; i < kInstruments && first < 0; i++) if (pr.instrument[i].active) first = i;
        CHECK(first >= 0, "no active instrument");
        v->lpVtbl->onKeyDown(v, 0, 41, 0);
        for (int i = 0; i < kInstruments; i++) v->lpVtbl->onKeyDown(v, 0, 12, 4);   // Ctrl+Up to the first
        for (int i = 0; i < first; i++) v->lpVtbl->onKeyDown(v, 0, 14, 4);
        pixel_at(child, W, H, 0, 0);
        if (first >= 0) {
            const Instrument &is = pr.instrument[first];
            char vol[32], pan[16];
            screens::volume_text(is.volume, vol, sizeof vol);
            snprintf(pan, sizeof pan, "%d", is.panning - 50);
            CHECK(ti->cur_instr == first && !strcmp(ti->param_value[0], vol) && !strcmp(ti->param_value[1], pan) &&
                      !strcmp(ti->param_value[4], screens::filter_name(is)),
                  "instrument %d: '%s' '%s' '%s'", first + 1, ti->param_value[0], ti->param_value[1], ti->param_value[4]);
            printf("  instrument %d '%s': %s, pan %s, tune %d, fine %d, %s, cutoff %s, reso %s\n", first + 1, is.sample.c_str(),
                   ti->param_value[0], ti->param_value[1], is.tune, is.fine_tune, ti->param_value[4], ti->param_value[5], ti->param_value[6]);
        }
        // instrument 5 as the emulator shows it with this project (PT-Emulator, CE 1.2.0b)
        for (int i = 0; i < kInstruments; i++) v->lpVtbl->onKeyDown(v, 0, 12, 4);
        for (int i = 0; i < 4; i++) v->lpVtbl->onKeyDown(v, 0, 14, 4);
        pixel_at(child, W, H, 0, 0);
        CHECK(pr.instrument[4].sample == "tapeloop3" && pr.instrument[0].sample == "101 bass1", "names '%s' '%s'", pr.instrument[4].sample.c_str(), pr.instrument[0].sample.c_str());
        const char *emu1[7] = {"-2.40 dB", "0", "0", "0", "Disabled", "100", "0"};
        for (int i = 0; i < 7; i++) CHECK(!strcmp(ti->param_value[i], emu1[i]), "instrument 5 col %d: '%s', emulator '%s'", i, ti->param_value[i], emu1[i]);
        save_bmp(child, W, H, "editor_params_project.bmp");
        v->lpVtbl->onKeyDown(v, 0, 41, 0);     // F2 again: page 2
        pixel_at(child, W, H, 0, 0);
        const char *emu2[4] = {"0", "16", "-12.40 dB", "-inf dB"};
        for (int i = 0; i < 4; i++) CHECK(!strcmp(ti->param_value[i], emu2[i]), "instrument 5 effects col %d: '%s', emulator '%s'", i, ti->param_value[i], emu2[i]);
        save_bmp(child, W, H, "editor_effects_project.bmp");
        v->lpVtbl->onKeyDown(v, 0, 42, 0);
        pixel_at(child, W, H, 0, 0);
        save_bmp(child, W, H, "editor_loader_project.bmp");
        v->lpVtbl->onKeyDown(v, 0, 40, 0);
    } else {
        printf("  (no sample projects: instrument values not compared)\n");
    }

    v->lpVtbl->removed(v);
    v->lpVtbl->release(v);
    DestroyWindow(parent);
    stop_inst(in);
    close_inst(in);
}

// ---------------- the Tracker link (src/tracker_link.cpp, compiled into this program) ----------------
// Its log lines land here instead of ptvst.log.
static std::string g_link_log;
namespace ptv {
void logf(const char *tag, const char *fmt, ...)
{
    char b[600];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    g_link_log += std::string(tag) + ": " + b + "\n";
}
} // namespace ptv

// A Tracker with the VST firmware as the link sees it: its ports, its answers, its drive. Each change
// of mode or drive makes it sign on anew: its ports are gone for 2 s, the old handles are dead.
struct FakeTracker : ptv::link::Backend {
    uint32_t now = 1000;
    bool vst = false, storage = false, card = true, present = true, busy = false;
    uint32_t back_at = 0;
    bool dead = false;                 // handles from before the last sign-on
    bool deaf = false;                 // takes everything, but nothing arrives any more
    bool asked = false;                // state asked since the port was opened (later questions are only counted)
    int pings = 0, opened = 0;
    bool in_open = false, out_open = false, in_use = false;
    void (*recv)(uint32_t) = nullptr;
    std::vector<uint32_t> shorts;      // short messages to the Tracker (pad lights)
    std::vector<int> commands;         // commands it got
    bool lock_fails = false, locked = false, closed_while_locked = false, autoplay = false;
    int locks = 0, releases = 0;

    bool gone() const { return !present || (int32_t)(now - back_at) < 0; }
    int flags() const { return (vst ? 1 : 0) | (storage ? 2 : 0) | (card ? 4 : 0); }
    std::vector<std::string> inputs() override
    {
        std::vector<std::string> v = {"Some Keyboard"};
        if (!gone()) v.push_back(vst ? "Tracker VST" : "Tracker");
        return v;
    }
    std::vector<std::string> outputs() override
    {
        std::vector<std::string> v = {"Microsoft GS Wavetable Synth"};
        if (!gone()) v.push_back(vst ? "Tracker VST" : "Tracker");
        return v;
    }
    bool open_input(int i, void (*r)(uint32_t), std::string &err) override
    {
        if (in_use || gone() || i != 1) { err = "already open in another program"; return false; }
        in_open = true;
        dead = deaf = asked = false;
        opened++;
        recv = r;
        return true;
    }
    void close_input() override { in_open = false; }
    bool open_output(int i, std::string &err) override
    {
        if (in_use || gone() || i != 1) { err = "already open in another program"; return false; }
        out_open = true;
        dead = false;
        return true;
    }
    void close_output() override { out_open = false; }
    bool alive() const { return out_open && !dead && !gone(); }
    bool send_short(uint32_t m) override
    {
        if (!alive()) return false;
        shorts.push_back(m);
        return true;
    }
    bool send_sysex(const uint8_t *d, size_t n) override
    {
        if (!alive()) return false;
        if (deaf) return true;
        if (n == 6 && !memcmp(d, ptv::link::kSysExHeader, 4) && d[5] == 0xF7) command(d[4]);
        return true;
    }
    void command(int cmd)
    {
        if (cmd == 5 && asked) pings++; else commands.push_back(cmd);
        if (cmd == 5) asked = true;
        int status = 0;
        bool anew = false;
        switch (cmd) {
        case 1: if (busy) status = 1; else if (!vst) { vst = true; anew = true; } break;
        case 2: if (vst) { if (storage) closed_while_locked = locked; vst = storage = false; anew = true; } break;
        case 3: if (!vst) status = 5; else if (!card) status = 4; else if (!storage) { storage = true; anew = true; } break;
        case 4: if (!vst) status = 5; else if (storage) { closed_while_locked = locked; storage = false; anew = true; } break;
        case 5: break;
        default: return;
        }
        if (in_open && recv) {     // answers only reach an open input
            recv(0xBF | (uint32_t)(0x60 + cmd) << 8 | (uint32_t)(status << 3 | flags()) << 16);
            if (cmd == 5) recv(0xBF | 0x6Fu << 8 | 1u << 16);
        }
        if (anew) sign_on_anew(2000);
    }
    void sign_on_anew(uint32_t ms)
    {
        back_at = now + ms;
        dead = true;
    }
    wchar_t find_drive() override { return storage && !gone() ? L'T' : 0; }
    bool lock_drive(wchar_t, std::string &err) override
    {
        locks++;
        if (lock_fails) { err = "an Explorer window"; return false; }
        locked = true;
        return true;
    }
    void release_drive() override
    {
        if (locked) releases++;
        locked = false;
    }
    uint32_t now_ms() override { return now; }
    void hold_autoplay(bool h) override { autoplay = h; }
    void control(uint32_t status, uint32_t d1, uint32_t d2)
    {
        if (in_open && !dead && !deaf && !gone() && recv) recv(status | d1 << 8 | d2 << 16);
    }
    bool sent(uint32_t m) const
    {
        for (uint32_t s : shorts) if (s == m) return true;
        return false;
    }
};

static void run_link(FakeTracker &t, int ms)
{
    for (int i = 0; i < ms; i += 20) {
        t.now += 20;
        ptv::link::step();
    }
}

static void grp_link()
{
    using namespace ptv::link;
    FakeTracker t;
    set_backend(&t);
    acquire();
    run_link(t, 600);
    Status s = status();
    CHECK(s.port == Port::kNormal && !s.open && s.flags == -1, "normal Tracker: port %d open %d flags %d", (int)s.port, s.open, s.flags);
    CHECK(t.commands.empty() && !t.out_open, "the normal port must stay free for the DAW");

    // VST mode on through the normal port, which is closed again at once
    request(Request::kVstOn);
    run_link(t, 40);
    CHECK(t.commands == std::vector<int>({1}) && !t.out_open && status().waiting, "VST on: commands %zu, out open %d", t.commands.size(), t.out_open);
    run_link(t, 3000);
    s = status();
    CHECK(s.port == Port::kVst && s.open && s.flags == 5 && !s.waiting && s.message.empty(),
          "VST mode: port %d open %d flags %d waiting %d '%s'", (int)s.port, s.open, s.flags, s.waiting, s.message.c_str());
    CHECK(t.commands.size() == 2 && t.commands[1] == 5, "state asked after the port came");

    // the controls arrive as events
    t.control(0x90, 26, 127);
    t.control(0x80, 26, 64);
    t.control(0x91, 47, 127);
    t.control(0x91, 3, 0);        // note on with velocity 0 = released
    t.control(0xB2, 1, 64 + 12);
    t.control(0xB2, 1, 64 - 8);
    t.control(0xB5, 1, 70);       // other channels are not the Tracker's controls
    run_link(t, 40);
    Event e[8];
    int n = 0;
    while (n < 8 && next_event(e[n])) n++;
    CHECK(n == 6, "%d events", n);
    if (n == 6) {
        CHECK(e[0].kind == Event::kButton && e[0].index == 26 && e[0].pressed && e[1].kind == Event::kButton && !e[1].pressed,
              "button events");
        CHECK(e[2].kind == Event::kPad && e[2].index == 47 && e[2].pressed && e[3].kind == Event::kPad && !e[3].pressed,
              "pad events");
        CHECK(e[4].kind == Event::kEncoder && e[4].counts == 12 && e[5].counts == -8, "encoder %d %d", e[4].counts, e[5].counts);
    }

    // pad lights: note on channel 2, velocity = brightness; off = note off; nothing twice
    set_pad_light(5, 31);
    set_pad_light(47, 10);
    set_pad_light(6, 99);         // more than 31 is 31
    run_link(t, 40);
    CHECK(t.sent(0x1F0591) && t.sent(0x0A2F91) && t.sent(0x1F0691), "pad lights not sent (%zu messages)", t.shorts.size());
    size_t before = t.shorts.size();
    set_pad_light(5, 31);
    run_link(t, 40);
    CHECK(t.shorts.size() == before, "same light sent again");
    set_pad_light(5, 0);
    run_link(t, 40);
    CHECK(t.sent(0x000581), "pad light off");
    pads_off();
    run_link(t, 40);
    CHECK(t.sent(0x007BB1), "all pad lights off");
    set_pad_light(3, 20);
    run_link(t, 40);

    // the card as a drive: AutoPlay held back from the request on
    t.shorts.clear();
    request(Request::kStorageOpen);
    run_link(t, 40);
    CHECK(t.commands.back() == 3 && t.autoplay && status().waiting, "storage open: command %d autoplay %d", t.commands.back(), t.autoplay);
    run_link(t, 3500);
    s = status();
    CHECK(s.open && s.flags == 7 && s.drive == L'T' && !s.waiting && t.autoplay, "drive open: open %d flags %d drive %c autoplay %d",
          s.open, s.flags, (char)s.drive, t.autoplay);
    CHECK(t.sent(0x140391), "pad lights again after signing on anew");

    // closing: Windows lets go of the drive first, and only then the Tracker takes it back
    request(Request::kStorageClose);
    run_link(t, 40);
    CHECK(t.commands.back() == 4 && t.locks == 1 && t.closed_while_locked, "close: command %d locks %d locked %d", t.commands.back(), t.locks,
          t.closed_while_locked);
    run_link(t, 3500);
    s = status();
    CHECK(s.flags == 5 && s.drive == 0 && t.releases == 1 && !t.locked && !t.autoplay, "drive closed: flags %d drive %d releases %d autoplay %d",
          s.flags, (int)s.drive, t.releases, t.autoplay);

    // a drive that Windows cannot let go of stays with the computer
    request(Request::kStorageOpen);
    run_link(t, 3500);
    t.lock_fails = true;
    size_t sent_before = t.commands.size();
    request(Request::kStorageClose);
    run_link(t, 600);
    s = status();
    CHECK(t.commands.size() == sent_before && t.storage && s.flags == 7 && s.message.find("in use") != std::string::npos,
          "lock failed: %zu commands sent, '%s'", t.commands.size() - sent_before, s.message.c_str());
    t.lock_fails = false;
    request(Request::kStorageClose);
    run_link(t, 3500);
    s = status();
    CHECK(!t.storage && s.flags == 5 && s.message.empty(), "second try: flags %d '%s'", s.flags, s.message.c_str());

    // no card: refused, the state says so
    t.card = false;
    request(Request::kStorageOpen);
    run_link(t, 3500);
    s = status();
    CHECK(s.flags == 1 && !t.storage && s.message.find("no card") != std::string::npos && !s.waiting && !t.autoplay,
          "no card: flags %d '%s' waiting %d", s.flags, s.message.c_str(), s.waiting);
    t.card = true;

    // VST mode off: the normal Tracker comes back
    request(Request::kVstOff);
    run_link(t, 3500);
    s = status();
    CHECK(t.commands.back() == 2 && s.port == Port::kNormal && !s.open && s.flags == -1 && !s.waiting, "VST off: port %d open %d flags %d",
          (int)s.port, s.open, s.flags);

    // the DAW holds the normal port: a clear message
    t.in_use = true;
    request(Request::kVstOn);
    run_link(t, 100);
    s = status();
    CHECK(t.commands.back() == 2 && s.message.find("in use") != std::string::npos, "normal port in use: '%s'", s.message.c_str());
    // VST mode from the Tracker's own menu while the DAW holds the new port: tried again later
    t.vst = true;
    t.sign_on_anew(500);
    run_link(t, 1500);
    s = status();
    CHECK(s.port == Port::kVst && !s.open && s.message.find("in use") != std::string::npos, "VST port in use: open %d '%s'", s.open, s.message.c_str());
    t.in_use = false;
    run_link(t, 3500);
    s = status();
    CHECK(s.open && s.flags == 5 && s.message.empty(), "VST port free again: open %d flags %d '%s'", s.open, s.flags, s.message.c_str());

    // unplugged
    t.present = false;
    run_link(t, 600);
    s = status();
    CHECK(s.port == Port::kNone && !s.open && !t.in_open, "unplugged: port %d open %d", (int)s.port, s.open);
    t.present = true;
    run_link(t, 600);
    CHECK(status().open, "plugged in again");

    // ---- the card without VST mode ----
    request(Request::kVstOff);
    run_link(t, 3500);
    CHECK(status().port == Port::kNormal && status().control, "normal again: port %d", (int)status().port);
    t.commands.clear(); t.locks = t.releases = 0;
    request(Request::kStorageOpen);
    run_link(t, 40);
    s = status();
    CHECK(t.commands == std::vector<int>({1}) && !s.control && s.waiting && t.autoplay && !t.out_open, "card mode: %zu commands, control %d", t.commands.size(), s.control);
    run_link(t, 7000);
    s = status();
    CHECK(t.commands == std::vector<int>({1, 5, 3, 5}) && s.flags == 7 && s.drive == L'T' && !s.control && !s.waiting && t.autoplay && s.message.empty(),
          "card open alone: %zu commands, flags %d drive %d '%s'", t.commands.size(), s.flags, (int)s.drive, s.message.c_str());
    auto press_play = [&]() { t.control(0x90, 23, 127); t.control(0x80, 23, 64); run_link(t, 40); Event x; int k = 0; while (next_event(x)) k++; return k; };
    CHECK(press_play() == 0, "the controls do nothing in card mode");
    // VST mode on and off beside it: the drive stays, the Tracker does not sign on anew
    request(Request::kVstOn);
    run_link(t, 3000);
    s = status();
    CHECK(s.control && s.flags == 7 && s.drive == L'T' && t.commands == std::vector<int>({1, 5, 3, 5}) && press_play() == 2, "VST mode added: control %d flags %d", s.control, s.flags);
    request(Request::kVstOff);
    run_link(t, 3000);
    s = status();
    CHECK(!s.control && s.open && t.storage && s.flags == 7 && s.drive == L'T' && t.locks == 0 && t.commands.size() == 4 && press_play() == 0, "VST mode off, card stays: flags %d locks %d", s.flags, t.locks);
    // the card off as well: only after Windows let go of it, then the normal Tracker
    t.lock_fails = true;
    request(Request::kStorageClose);
    run_link(t, 600);
    s = status();
    CHECK(t.storage && !s.control && s.drive == L'T' && t.commands.size() == 4 && s.message.find("in use") != std::string::npos, "drive in use: '%s'", s.message.c_str());
    t.lock_fails = false;
    request(Request::kStorageClose);
    run_link(t, 3500);
    s = status();
    CHECK(t.commands.back() == 2 && t.closed_while_locked && !t.locked && !t.vst && s.port == Port::kNormal && s.control && !s.drive && !t.autoplay && s.message.empty(),
          "card mode off: command %d port %d '%s'", t.commands.back(), (int)s.port, s.message.c_str());
    // the card off while VST mode is on: VST mode stays
    request(Request::kStorageOpen); run_link(t, 7000);
    request(Request::kVstOn); run_link(t, 100);
    request(Request::kStorageClose); run_link(t, 3500);
    s = status();
    CHECK(s.port == Port::kVst && s.control && s.flags == 5 && t.commands.back() == 5, "VST mode stays: port %d flags %d", (int)s.port, s.flags);
    request(Request::kVstOff); run_link(t, 3500);
    // no card: the Tracker goes back to normal by itself, the message stays
    t.card = false;
    request(Request::kStorageOpen);
    run_link(t, 12000);
    s = status();
    CHECK(!t.vst && s.port == Port::kNormal && s.control && !s.waiting && !t.autoplay && s.message.find("no card") != std::string::npos, "card mode without a card: port %d '%s'", (int)s.port, s.message.c_str());
    t.card = true;
    // Power on the Tracker leaves card mode
    request(Request::kStorageOpen); run_link(t, 7000);
    t.vst = t.storage = false; t.sign_on_anew(2000); run_link(t, 3500);
    s = status();
    CHECK(s.port == Port::kNormal && s.control && !s.drive && !t.autoplay, "left with Power: port %d", (int)s.port);
    // the DAW holds the port
    t.in_use = true;
    request(Request::kStorageOpen); run_link(t, 200);
    s = status();
    CHECK(s.control && !s.waiting && !t.autoplay && s.message.find("in use") != std::string::npos, "port in use: '%s'", s.message.c_str());
    t.in_use = false;
    // the Tracker does not answer: nothing keeps waiting
    t.busy = true;
    request(Request::kStorageOpen); run_link(t, 11000);
    s = status();
    CHECK(!s.waiting && s.control && !t.autoplay && s.message.find("did not come back") != std::string::npos, "no answer: '%s'", s.message.c_str());
    t.busy = false;

    // ---- an open port that is dead: Windows restarted its driver, the port is still listed ----
    request(Request::kVstOn); run_link(t, 4000);
    CHECK(status().open && status().flags == 5 && press_play() == 2, "VST mode again: flags %d", status().flags);
    int opened = t.opened, pings = t.pings;
    uint32_t rev = status().rev;
    run_link(t, 10000);
    CHECK(t.opened == opened && t.pings >= pings + 8 && status().rev == rev, "a living port stays open: opened %d, %d questions, rev %u/%u", t.opened - opened, t.pings - pings, status().rev, rev);
    t.dead = true;
    CHECK(press_play() == 0, "a dead port delivers nothing");
    run_link(t, 3000);
    CHECK(t.opened == opened + 1 && status().open && press_play() == 2, "dead port opened anew: %d", t.opened - opened);
    t.deaf = true;
    run_link(t, 3000);
    CHECK(t.opened == opened + 2 && press_play() == 2, "silent port opened anew: %d", t.opened - opened);
    // a click on a dead port is not lost
    t.dead = true;
    request(Request::kStorageOpen); run_link(t, 5000);
    s = status();
    CHECK(t.storage && s.flags == 7 && s.drive == L'T' && s.message.empty() && press_play() == 2, "card on a dead port: flags %d '%s'", s.flags, s.message.c_str());
    t.dead = true;
    request(Request::kStorageClose); run_link(t, 5000);
    s = status();
    CHECK(!t.storage && t.closed_while_locked && !t.locked && s.flags == 5, "card off on a dead port: flags %d", s.flags);
    t.dead = true;
    request(Request::kVstOff); run_link(t, 5000);
    CHECK(!t.vst && status().port == Port::kNormal, "VST mode off on a dead port: %d", (int)status().port);

    // ---- Power in VST mode with the card open: the card comes back alone; Power again: all off ----
    auto power = [&]() { t.vst = t.storage = false; t.sign_on_anew(500); run_link(t, 10000); };
    request(Request::kVstOn); run_link(t, 4000);
    request(Request::kStorageOpen); run_link(t, 4000);
    CHECK(status().flags == 7 && status().control, "VST mode with card: flags %d", status().flags);
    power();
    s = status();
    CHECK(t.storage && !s.control && s.flags == 7 && s.drive == L'T' && t.autoplay && press_play() == 0, "Power keeps the card: control %d flags %d '%s'", s.control, s.flags, s.message.c_str());
    power();
    s = status();
    CHECK(!t.vst && s.port == Port::kNormal && s.control && !t.autoplay, "Power again: port %d", (int)s.port);
    // the end of the program: VST mode and card off together, also in card mode; a drive in use stops it
    for (bool control : {true, false}) {
        if (control) { request(Request::kVstOn); run_link(t, 4000); }
        request(Request::kStorageOpen); run_link(t, 7000);
        CHECK(status().flags == 7 && status().control == control && leaving() == Leaving::kBusy, "before the end: flags %d", status().flags);
        t.lock_fails = true;
        request(Request::kLeave); run_link(t, 100);
        CHECK(leaving() == Leaving::kFailed && t.storage && status().message.find("in use") != std::string::npos, "drive in use: '%s'", status().message.c_str());
        t.lock_fails = false; t.closed_while_locked = false;
        request(Request::kLeave);
        CHECK(leaving() == Leaving::kBusy, "the old message does not count");
        run_link(t, 1500);
        CHECK(leaving() == Leaving::kDone && !t.vst && t.closed_while_locked, "left at the end");
        run_link(t, 8000);
        CHECK(!t.vst && status().port == Port::kNormal && status().control && !t.locked && !t.autoplay, "stays normal: port %d", (int)status().port);
    }
    // Power without the card, and the cable pulled out: nothing comes back by itself
    request(Request::kVstOn); run_link(t, 4000);
    power();
    CHECK(!t.vst && status().port == Port::kNormal, "Power without the card");
    request(Request::kVstOn); run_link(t, 4000);
    request(Request::kStorageOpen); run_link(t, 4000);
    t.present = false; t.vst = t.storage = false; run_link(t, 8000);
    t.present = true; run_link(t, 8000);
    CHECK(!t.vst && status().port == Port::kNormal && !t.autoplay, "cable: port %d", (int)status().port);

    release();
    set_backend(nullptr);
    CHECK(!t.in_open && !t.out_open && !t.autoplay, "after release: ports %d %d", t.in_open, t.out_open);
    CHECK(g_link_log.find("Tracker VST port open") != std::string::npos && g_link_log.find("stopped") != std::string::npos,
          "log lines missing");
}

// The plugin's own link (Windows MIDI): buttons and status. A real Tracker is never sent anything here.
static void grp_hardware()
{
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    start_inst(in);
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    v->lpVtbl->attached(v, parent, "HWND");
    HWND child = GetWindow(parent, GW_CHILD);
    view_size(v, 1920, 1080);
    PtvstTestInfo *ti = g_info();
    Sleep(700);                    // the link looks for the Tracker every 500 ms
    SendMessageW(child, WM_TIMER, 1, 0);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(!strncmp(ti->tracker_text, "Tracker: ", 9), "status bar: '%s'", ti->tracker_text);
    CHECK(ti->hardware_menu[2] > ti->hardware_menu[0], "hardware menu missing");
    click_rect(child, ti->hardware_menu);
    pixel_at(child, 1920, 1080, 0, 0);
    int drive = menu_entry(ti, "Card as drive"), vst = menu_entry(ti, "VST mode");
    CHECK(drive >= 0 && vst >= 0, "hardware entries missing");
    if (drive >= 0) CHECK(!(ti->menu_item_flags[drive] & 1) || !strstr(ti->tracker_text, "not found"), "drive enabled without a Tracker");
    Sleep(100);
    pixel_at(child, 1920, 1080, 0, 0);
    CHECK(!strstr(ti->tracker_text, " ..."), "Drive started something: '%s'", ti->tracker_text);
    if (strstr(ti->tracker_text, "not found")) {
        if (vst >= 0 && (ti->menu_item_flags[vst] & 1)) click_rect(child, ti->menu_item[vst]);
        Sleep(150);
        SendMessageW(child, WM_TIMER, 1, 0);
        pixel_at(child, 1920, 1080, 0, 0);
        CHECK(strstr(ti->tracker_text, "not found") != nullptr, "VST mode without a Tracker: '%s'", ti->tracker_text);
    } else {
        printf("  (a Tracker is connected: \"%s\"; VST mode not clicked)\n", ti->tracker_text);
    }
    save_bmp(child, 1920, 1080, "editor_tracker.bmp");
    v->lpVtbl->removed(v);
    v->lpVtbl->release(v);
    DestroyWindow(parent);
    stop_inst(in);
    close_inst(in);
}

// ---------------- ASIO host against a simulated driver ----------------
struct FakeAsio {
    iasio face;
    int refs = 1, started = 0, stopped = 0, disposed = 0, type = ASIOST_Int32LSB, inputs = 2, frames = 0;
    bool init_ok = true;
    asio_callbacks *cb = nullptr;
    std::vector<std::vector<uint8_t>> mem;
};
static FakeAsio *fake(iasio *p) { return (FakeAsio *)p; }
static iasio_vtbl fake_asio_vtbl()
{
    iasio_vtbl v{};
    v.Release = [](iasio *p) { return (uint32_t)--fake(p)->refs; };
    v.init = [](iasio *p, void *) { return (asio_bool)fake(p)->init_ok; };
    v.getDriverName = [](iasio *, char *n) { strcpy(n, "Fake"); };
    v.getErrorMessage = [](iasio *, char *n) { strcpy(n, "unplugged"); };
    v.start = [](iasio *p) { fake(p)->started++; return (asio_error)ASE_OK; };
    v.stop = [](iasio *p) { fake(p)->stopped++; return (asio_error)ASE_OK; };
    v.getChannels = [](iasio *p, int32_t *i, int32_t *o) { *i = fake(p)->inputs; *o = 4; return (asio_error)ASE_OK; };
    v.getLatencies = [](iasio *, int32_t *i, int32_t *o) { *i = 64; *o = 96; return (asio_error)ASE_OK; };
    v.getBufferSize = [](iasio *, int32_t *a, int32_t *b, int32_t *c, int32_t *g) { *a = 16; *b = 2048; *c = 256; *g = -1; return (asio_error)ASE_OK; };
    v.getSampleRate = [](iasio *, double *r) { *r = 96000; return (asio_error)ASE_OK; };
    v.getChannelInfo = [](iasio *p, asio_channel_info *c) { c->type = fake(p)->type; return (asio_error)ASE_OK; };
    v.createBuffers = [](iasio *p, asio_buffer_info *b, int32_t n, int32_t size, asio_callbacks *cb) {
        FakeAsio *f = fake(p);
        f->cb = cb; f->frames = size; f->mem.assign((size_t)n*2, std::vector<uint8_t>((size_t)size*8));
        for (int i = 0; i < n*2; ++i) b[i/2].buffers[i%2] = f->mem[(size_t)i].data();
        return (asio_error)ASE_OK;
    };
    v.disposeBuffers = [](iasio *p) { fake(p)->disposed++; return (asio_error)ASE_OK; };
    v.outputReady = [](iasio *) { return (asio_error)ASE_NotPresent; };
    return v;
}
static double g_asio_rate;
static float g_asio_in;
static int g_asio_notified;
// ---------------- Sample Editor: the effects, then both F4 screens ----------------
static void grp_sample()
{
    using namespace ptv;
    std::wstring dir(g_out.begin(), g_out.end());
    auto rms = [](const edit::Clip &c, size_t a, size_t b, int ch = 0) {
        double s = 0; for (size_t i = a; i < b; ++i) s += (double)c.ch[ch][i]*c.ch[ch][i];
        return std::sqrt(s/(double)(b-a))/32768;
    };
    edit::Clip tone;                                   // 1 s, 441 Hz, left -12 dB, right half of it
    tone.channels = 2;
    for (int i = 0; i < 44100; ++i) for (int c = 0; c < 2; ++c)
        tone.ch[c].push_back((int16_t)std::lround(8000/(c+1)*std::sin(i*2*3.14159265358979*441/44100)));
    std::string err;
    auto run = [&](edit::Effect e, std::vector<float> set = {}, size_t from = 0, size_t to = 44100) {
        float v[edit::kMaxParams]{}; edit::default_params(e, v, 120, (double)(to-from)/44100);
        for (size_t i = 0; i < set.size(); ++i) v[i] = set[i];
        edit::Result r;
        CHECK(edit::process(tone, from, to, e, v, r, err), "%s: %s", edit::kEffectInfo[e].name, err.c_str());
        CHECK(r.clip.channels == 2 && r.clip.ch[0].size() == r.clip.ch[1].size() && r.to <= r.clip.frames(), "%s: shape", edit::kEffectInfo[e].name);
        return r;
    };
    const double dry = rms(tone, 0, 44100);
    for (int e = 0; e < edit::kEffects; ++e) {         // on a part: the rest stays, bit for bit
        edit::Result r = run((edit::Effect)e, {}, 10000, 30000);
        if (e == edit::Crop) { CHECK(r.clip.frames() == 20000 && r.clip.ch[0][0] == tone.ch[0][10000], "crop"); continue; }
        size_t tail = 44100-30000;
        CHECK(std::equal(tone.ch[0].begin(), tone.ch[0].begin()+10000, r.clip.ch[0].begin()) && r.clip.frames() == r.to+tail &&
              std::equal(tone.ch[1].begin()+30000, tone.ch[1].end(), r.clip.ch[1].begin()+(ptrdiff_t)r.to), "%s touches the rest", edit::kEffectInfo[e].name);
        CHECK(edit::map_frame((edit::Effect)e, 10000, 30000, r, 44100) == r.clip.frames(), "%s: end point", edit::kEffectInfo[e].name);
    }
    edit::Result r = run(edit::Normalizer, {50});
    CHECK(*std::max_element(r.clip.ch[0].begin(), r.clip.ch[0].end()) >= 16380 && std::fabs(rms(r.clip, 0, 44100, 1)/rms(r.clip, 0, 44100)-0.5) < 0.01, "normalizer 50 %%, stereo kept");
    CHECK(std::fabs(rms(run(edit::Amplifier, {2}).clip, 0, 44100)/dry-2) < 0.01, "amplifier x2");
    r = run(edit::Reverse); CHECK(r.clip.ch[0].front() == tone.ch[0].back() && r.clip.ch[0].back() == tone.ch[0].front(), "reverse");
    CHECK(rms(run(edit::Overdrive, {2, 0}).clip, 0, 44100) > dry*2.5, "overdrive");
    r = run(edit::Delay, {0.5f, 500}); CHECK(r.clip.frames() > 44100+22050 && rms(r.clip, 45000, 60000) > dry*0.1, "delay tail");
    r = run(edit::Bitcrusher, {16, 4410}); CHECK(r.clip.ch[0][1000] == r.clip.ch[0][1009] && r.clip.ch[0][1000] != r.clip.ch[0][1010], "bitcrusher rate");
    CHECK(run(edit::Chorus, {4096, 4}).clip.ch[0] != tone.ch[0] && run(edit::Flanger).clip.ch[0] != tone.ch[0], "chorus, flanger");
    double eq = rms(run(edit::Equalizer, {0, 80, 1, 12, 441, 1}).clip, 22050, 44100)/dry;
    CHECK(eq > 3.7 && eq < 4.1, "EQ +12 at the tone: x%.2f", eq);
    CHECK(std::fabs(rms(run(edit::Equalizer).clip, 0, 44100)/dry-1) < 0.01, "EQ flat");
    CHECK(rms(run(edit::Limiter, {-30, 3, 300}).clip, 22050, 44100) < dry*0.4 && std::fabs(rms(run(edit::Limiter, {0, 3, 300}).clip, 0, 44100)/dry-1) < 0.01, "limiter");
    double squeezed = 20*std::log10(rms(run(edit::Compressor, {-35, 4, 10, 50}).clip, 22050, 44100)/dry);
    CHECK(squeezed < -11 && squeezed > -16, "compressor %.1f dB", squeezed);
    r = run(edit::WtSmoother, {16, 256}, 0, 1024); CHECK(r.to == 16*256, "smoother");
    r = run(edit::FadeIn); CHECK(rms(r.clip, 0, 441) < dry*0.02 && rms(r.clip, 43000, 44100) > dry*0.95, "fade in");
    r = run(edit::FadeOut); CHECK(rms(r.clip, 43659, 44100) < dry*0.02, "fade out");
    for (float seconds : {0.5f, 2.0f}) {               // other length, same pitch and level
        r = run(edit::StretchNote, {seconds, 50});
        size_t n = r.clip.frames(); int crossings = 0;
        for (size_t i = n/4; i < n*3/4; ++i) crossings += (r.clip.ch[0][i-1] < 0) != (r.clip.ch[0][i] < 0);
        double hz = crossings/(seconds/2)/2;
        CHECK(std::abs((int)n-(int)(44100*seconds)) < 2 && std::fabs(hz-441) < 6 && std::fabs(rms(r.clip, n/4, n*3/4)/dry-1) < 0.05,
              "stretch to %.1f s: %zu frames, %.1f Hz, level %.3f", seconds, n, hz, rms(r.clip, n/4, n*3/4)/dry);
    }
    r = run(edit::StretchBeat, {120, 4}); CHECK(std::abs((int)r.clip.frames()-22050) < 2, "4 steps at 120 BPM: %zu", r.clip.frames());
    float none[edit::kMaxParams]{}; edit::Result unused;
    CHECK(!edit::process(tone, 5, 5, edit::Reverse, none, unused, err) && !err.empty(), "empty selection");

    // Slice Auto: 8 hits, 0.4 s apart, on a quiet bed. Each slice starts at its hit or a little before it.
    edit::Clip hits; hits.channels = 1;
    for (int i = 0; i < 8*17640; ++i) hits.ch[0].push_back((int16_t)std::lround(std::sin(i*0.09)*(60+20000*std::exp(-(i%17640)/3000.0))));
    auto check_hits = [&](const std::vector<uint16_t> &q, const char *what) {
        CHECK(q.size() == 8, "%s: %zu slices", what, q.size());
        for (size_t i = 0; i < q.size(); ++i) { int early = (int)(i*17640)-(int)(q[i]/65535.0*hits.frames()); CHECK(early >= 0 && early <= 6*128, "%s: slice %zu is %d frames early", what, i+1, early); }
    };
    check_hits(edit::find_slices(hits), "mono");
    { edit::Clip both = hits; both.channels = 2; both.ch[1] = both.ch[0]; check_hits(edit::find_slices(both), "stereo"); }
    { edit::Clip many; for (int i = 0; i < 9; ++i) many.ch[0].insert(many.ch[0].end(), hits.ch[0].begin(), hits.ch[0].end());
      std::vector<uint16_t> q = edit::find_slices(many); CHECK(q.size() == 48 && std::is_sorted(q.begin(), q.end()), "no more than 48: %zu", q.size()); }
    for (size_t n : {(size_t)0, (size_t)1, (size_t)10240, (size_t)10241, (size_t)12288, (size_t)12289, (size_t)30000}) {
        edit::Clip quiet; quiet.ch[0].assign(n, 0);
        CHECK(edit::find_slices(quiet) == std::vector<uint16_t>{0}, "silence of %zu frames", n);
        if (n) { quiet.ch[0].assign(hits.ch[0].end()-(ptrdiff_t)n, hits.ch[0].end()); CHECK(!edit::find_slices(quiet).empty(), "end of the hits, %zu", n); }
    }

    // file round trip is exact; a second one too
    std::wstring wav = dir + L"\\sample_edit.wav";
    Project p = demo_project();
    p.instrument[0] = Instrument{}; p.instrument[0].active = true; p.instrument[0].source_path = to_utf8(wav); p.instrument[0].sample = "tone";
    p.instrument[0].volume = 50; p.instrument[0].panning = 50; p.instrument[0].bit_depth = 16; p.instrument[0].end = 65535;
    edit::Clip loaded;
    CHECK(edit::write_wav(wav, tone) && edit::load_clip(p, 0, loaded) && loaded.channels == 2 && loaded.ch[0] == tone.ch[0] && loaded.ch[1] == tone.ch[1], "WAV round trip");

    {   // preview: 0.1 s, once, without instruments
        AudioEngine a; a.prepare(44100); a.publish(p);
        a.preview(std::make_shared<const std::vector<float>>(edit::stereo(tone, 0, 4410)));
        a.publish(p);                                  // an edit meanwhile does not end it
        std::vector<float> l(8820), rr(8820);
        long long mid = -2;
        a.begin(); for (int n = 0; n < 8820; n += 441) { a.render(&l[n], &rr[n], 441, false, 0, 120, 44100, false); if (n == 2205) mid = a.preview_position(); } a.end();
        CHECK(l[25] == tone.ch[0][25]/32768.0f && l[4390] != 0 && l[4420] == 0 && mid == 2646 && a.preview_position() == -1, "preview %lld", mid);
    }
    {   // saving: play settings arrive, and a .pti of the slot does not win over the edited sample
        SYSTEMTIME now; GetLocalTime(&now);
        std::wstring folder = dir + L"\\edit_" + std::to_wstring(GetTickCount64());
        Project q = p; q.name = "edit"; q.pattern = 1;
        CHECK(save_project_folder(folder, q, err), "save: %s", err.c_str());
        q.folder = to_utf8(folder);
        write_bytes(folder + L"\\instruments\\1 old.pti", make_pti(9, 372, 0));
        q.instrument[0].play_mode = 4; q.instrument[0].slices = 2; q.instrument[0].slice_points[1] = 30000; q.instrument[0].selected_slice = 1;
        q.instrument[0].edited = q.instrument[0].playback_edited = true;
        CHECK(save_project_folder(folder, q, err), "save again: %s", err.c_str());
        Project back; LoadReport rep;
        CHECK(load_project_folder(folder, back, rep, err) && back.instrument[0].play_mode == 4 && back.instrument[0].slices == 2 &&
              back.instrument[0].slice_points[1] == 30000 && back.instrument[0].selected_slice == 1, "edited instrument after loading: mode %d, %d slices", back.instrument[0].play_mode, back.instrument[0].slices);
        CHECK(GetFileAttributesW((folder + L"\\instruments\\1 old.pti.old").c_str()) != INVALID_FILE_ATTRIBUTES, "old instrument kept");
        back.instrument[0].play_mode = 7; back.instrument[0].grain_length = 5000; back.instrument[0].edited = back.instrument[0].playback_edited = true;
        Project last;                                  // the same without a new sample
        CHECK(save_project_folder(folder, back, err) && load_project_folder(folder, last, rep, err) && last.instrument[0].play_mode == 7 && last.instrument[0].grain_length == 5000, "play mode saved");
        std::vector<uint8_t> bytes = save_state(back, EditorPrefs{}); EditorPrefs prefs;
        CHECK(load_state(last, prefs, bytes.data(), bytes.size()) && last.instrument[0].playback_edited, "flag in the state");
    }

    // ---- the screens ----
    Inst in = open_inst();
    if (!in.comp || !in.ctrl) { CHECK(false, "no instance"); return; }
    Stream initial = make_stream(save_state(p, EditorPrefs{}));
    in.comp->lpVtbl->setState(in.comp, IBS(initial));
    start_inst(in);
    auto *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 2000, 1300, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(v && v->lpVtbl->attached(v, parent, "HWND") == OK, "sample editor window");
    HWND child = GetWindow(parent, GW_CHILD);
    int w = 1520, h = 820;
    view_size(v, w, h);
    PtvstTestInfo *ti = g_info();
    using namespace ptv::tools;
    auto state = [&]() {
        Stream s = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(s));
        Project q; EditorPrefs e; load_state(q, e, s.d.data(), s.d.size()); return q.instrument[0];
    };
    auto paint = [&]() { pixel_at(child, w, h, 0, 0); };
    static const int nowhere[4]{};
    auto has = [&](int kind) -> const int * { paint(); for (int i = 0; i < ti->tool_count; ++i) if (ti->tool_kind[i] == kind) return ti->tool_rect[i]; return nullptr; };
    auto field = [&](int kind) { const int *f = has(kind); CHECK(f, "field %d missing", kind); return f ? f : nowhere; };
    auto mouse = [&](UINT msg, int x, int y) { SendMessageW(child, msg, msg == WM_LBUTTONUP ? 0 : MK_LBUTTON, MAKELPARAM(x, y)); };
    auto click = [&](int kind) { const int *f = field(kind); mouse(WM_LBUTTONDOWN, (f[0]+f[2])/2, (f[1]+f[3])/2); mouse(WM_LBUTTONUP, (f[0]+f[2])/2, (f[1]+f[3])/2); paint(); };
    auto drag = [&](int kind, double a, double b) {
        const int *f = field(kind); int y = (f[1]+f[3])/2, x0 = f[0]+(int)((f[2]-f[0])*a), x1 = f[0]+(int)((f[2]-f[0])*b);
        mouse(WM_LBUTTONDOWN, x0, y); mouse(WM_MOUSEMOVE, x1, y); mouse(WM_LBUTTONUP, x1, y); paint();
    };
    auto wheel = [&](int kind, int notches) {
        const int *f = field(kind); POINT q = {(f[0]+f[2])/2, (f[1]+f[3])/2}; ClientToScreen(child, &q);
        SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, notches*WHEEL_DELTA), MAKELPARAM(q.x, q.y)); paint();
    };
    auto clip = [&]() { Project q; q.instrument[0] = state(); edit::Clip c; edit::load_clip(q, 0, c); return c; };
    auto f4 = [&]() { v->lpVtbl->onKeyDown(v, 0, 43, 0); paint(); };

    f4();
    CHECK(ti->screen == 5 && ti->tool_count == 9, "sample editor: screen %d, %d fields", ti->screen, ti->tool_count);
    drag(SeWave, 0.25, 0.75);
    save_bmp(child, w, h, "sample_editor.bmp");
    wheel(SeEffect, -1);                               // Normalizer -> Crop
    click(SeSelect);
    size_t cropped = clip().frames();
    CHECK(std::abs((int)cropped-22050) < 150, "crop to the selection: %zu", cropped);
    CHECK(state().source_path != p.instrument[0].source_path && state().end == 65535, "a new file is used");
    CHECK(edit::load_clip(p, 0, loaded) && loaded.frames() == 44100, "the original file is untouched");
    wheel(SeEffect, 1);                                // Normalizer
    click(SeSelect);
    CHECK(has(SeApply) && !has(SeWave), "parameter page");
    wheel(SeParam, -50);
    click(SePreview);
    save_bmp(child, w, h, "sample_params.bmp");
    click(SeApply);
    { edit::Clip c = clip(); int peak = *std::max_element(c.ch[0].begin(), c.ch[0].end()); CHECK(std::abs(peak-16383) < 40, "normalized to 50 %%: %d", peak); }
    click(SeUndo); CHECK(clip().frames() == cropped && rms(clip(), 0, 20000) < dry*1.02, "undo the normalizer");
    click(SeUndo); CHECK(state().source_path == p.instrument[0].source_path, "undo the crop");
    click(SeUndo); CHECK(state().source_path == p.instrument[0].source_path, "nothing left to undo");
    wheel(SeZoom, 5); wheel(SeStart, 3); wheel(SeEnd, -3);
    save_bmp(child, w, h, "sample_zoom.bmp");
    click(SeMore); CHECK(has(SeLoad) && has(SeExport) && !has(SeUndo), "second page");
    click(SeLoad); click(SeMore);                      // tests open no dialogs
    wheel(SeEffect, -9); click(SeSelect);              // Equalizer: nine parameters on three pages
    CHECK(has(SeMore) != nullptr, "more parameters"); click(SeMore); click(SeMore);
    { int n = 0; for (int i = 0; i < ti->tool_count; ++i) n += ti->tool_kind[i] == SeParam; CHECK(n == 1, "last page has %d", n); }
    key(child, VK_BACK); CHECK(has(SeWave) != nullptr, "Backspace leaves the parameters");

    f4();
    CHECK(ti->screen == 10 && has(PbStart) && !has(PbLoop1), "F4 F4: playback, screen %d", ti->screen); wheel(PbZoom, -30);   // the zoom is shared by both screens
    wheel(PbMode, -1);
    CHECK(state().play_mode == 1 && state().loop1 == 0 && state().loop2 == 65535 && has(PbLoop1), "forward loop");
    drag(PbWave, 0.02, 0.0);                           // the loop start lies on the start: both can be reached
    drag(PbWave, 0.98, 0.8);
    CHECK(state().end == 65535 || std::abs(state().end-52428) < 200, "end %d", state().end);
    wheel(PbLoop2, -200); wheel(PbLoop1, 100); wheel(PbEnd, -50); wheel(PbStart, 50);
    { Instrument i = state(); CHECK(i.start > 0 && i.start <= i.loop1 && i.loop1 < i.loop2 && i.loop2 <= i.end && i.end < 65535, "points %d %d %d %d", i.start, i.loop1, i.loop2, i.end); }
    int before = state().loop2; drag(PbWave, before/65535.0, before/65535.0-0.05);
    CHECK(std::abs(state().loop2-(before-3277)) < 200, "loop end dragged: %d -> %d", before, state().loop2);
    save_bmp(child, w, h, "playback_loop.bmp");
    click(PbPreview);
    wheel(PbMode, -3);                                 // Slice
    click(PbMore); wheel(PbCount, -4); click(PbEvenly);
    CHECK(state().play_mode == 4 && state().slices == 4 && std::abs(state().slice_points[1]-16384) < 2, "4 slices: %d", state().slices);
    click(PbThru); CHECK(state().slice_play_through, "play thru");
    click(PbMore); wheel(PbSlice, 1); click(PbAdd);
    CHECK(state().slices == 5 && state().selected_slice == 2 && std::abs(state().slice_points[2]-24576) < 2, "slice added at %d", state().slice_points[2]);
    drag(PbWave, 0.374, 0.42); CHECK(std::abs(state().slice_points[2]-27525) < 200, "slice dragged: %d", state().slice_points[2]);
    save_bmp(child, w, h, "playback_slices.bmp");
    click(PbRemove); CHECK(state().slices == 4 && std::abs(state().slice_points[2]-32768) < 2, "slice removed");
    click(PbMore); click(PbAuto); CHECK(state().slices == 4, "Auto asks before it replaces slices");
    click(PbMore); click(PbMore); click(PbAuto); CHECK(state().slices == 4, "anything else cancels");
    click(PbEvenly); CHECK(state().slices == 4, "Evenly asks too");
    click(PbAuto); save_bmp(child, w, h, "playback_confirm.bmp"); click(PbAuto);
    CHECK(state().slices == 1 && state().slice_points[0] == 0 && state().selected_slice == 0, "a steady tone is one slice: %d", state().slices);
    click(PbMore);
    wheel(PbMode, -2); wheel(PbPosition, 5);
    CHECK(state().play_mode == 6 && state().wavetable_size == 2048 && state().wavetable_window == 5, "wavetable window %u", (unsigned)state().wavetable_window);
    wheel(PbWindow, -1); CHECK(state().wavetable_size == 1024 && state().wavetable_window == 10, "window size");
    save_bmp(child, w, h, "playback_wavetable.bmp");
    wheel(PbMode, -1); wheel(PbLength, 20); wheel(PbShape, -1); wheel(PbLoopType, -1); drag(PbWave, 0.3, 0.6);
    CHECK(state().play_mode == 7 && state().grain_length == 924 && state().grain_shape == 2 && state().grain_type == 1 && std::abs(state().grain_position-39321) < 200, "grain %d %d %d %d", state().grain_length, state().grain_shape, state().grain_type, state().grain_position);
    save_bmp(child, w, h, "playback_granular.bmp");

    for (int size = 0; size < 3; ++size) for (int mode = 0; mode < 8; ++mode) {   // nothing overlaps or leaves the window
        const int ww[] = {1920, 1180, 800}, hh[] = {1080, 640, 480};
        w = ww[size]; h = hh[size]; view_size(v, w, h);
        wheel(PbMode, 8); wheel(PbMode, -mode);
        for (int page = 0; page < 2; ++page) {
            if (page && !has(PbMore)) break;
            if (page) click(PbMore);
            int bad = 0;
            for (int i = 0; i < ti->tool_count; ++i) {
                const int *a = ti->tool_rect[i];
                if (a[0] < 0 || a[1] < 0 || a[2] > w || a[3] > h) ++bad;
                for (int j = 0; j < i; ++j) { const int *b = ti->tool_rect[j]; if (a[0] < b[2] && b[0] < a[2] && a[1] < b[3] && b[1] < a[3]) ++bad; }
            }
            CHECK(!bad && ti->tool_count > 5, "playback mode %d at %d: %d fields, %d misplaced", mode, w, ti->tool_count, bad);
        }
        if (has(PbMore)) click(PbMore);
        if (size == 2 && (mode == 1 || mode == 4)) save_bmp(child, w, h, mode == 1 ? "playback_800.bmp" : "playback_slices_800.bmp");
    }
    f4(); save_bmp(child, w, h, "sample_editor_800.bmp");
    wheel(SeEffect, 20); wheel(SeEffect, -8); click(SeSelect); save_bmp(child, w, h, "sample_params_800.bmp");
    SendMessageW(child, WM_KEYDOWN, VK_DOWN, 0);
    SendMessageW(child, WM_KEYDOWN, VK_F4, 0); SendMessageW(child, WM_KEYDOWN, VK_F1, 0); paint();
    CHECK(ti->screen == 0, "back to the pattern");
    std::wstring drums = dir + L"\\slice_hits.wav";    // Slice Auto on the screen
    CHECK(edit::write_wav(drums, hits), "write hits");
    p.instrument[0].source_path = to_utf8(drums); p.instrument[0].sample = "hits"; p.instrument[0].play_mode = 5; p.instrument[0].slices = 0;
    Stream second = make_stream(save_state(p, EditorPrefs{})); in.comp->lpVtbl->setState(in.comp, IBS(second));
    w = 1520; h = 820; view_size(v, w, h);
    f4(); f4();
    if (!has(PbAuto)) click(PbMore);
    click(PbAuto); CHECK(state().slices == 8 && state().playback_edited, "Slice Auto: %d", state().slices);
    save_bmp(child, w, h, "playback_auto.bmp");
    {   // pads by hand: Sample Playback from the slice on, Sample Editor the selection at the pitch of the pad; a marker shows where
        stop_inst(in); start_inst(in);
        ti->tracker_hold = 1;
        auto pads = [&](int k, int down) { ti->tracker_event[0][0] = 1; ti->tracker_event[0][1] = k; ti->tracker_event[0][2] = down; ti->tracker_events = 1; SendMessageW(child, WM_TIMER, 1, 0); };
        float left[512], right[512]; float *chan[2] = {left, right};
        auto blocks_on = [&](int blocks) {
            for (int k = 0; k < blocks; ++k) {
                Steinberg_Vst_AudioBusBuffers out{}; out.numChannels = 2; out.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = chan;
                Steinberg_Vst_ProcessData d{}; d.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32; d.numSamples = 512; d.numOutputs = 1; d.outputs = &out;
                in.proc->lpVtbl->process(in.proc, &d);
            }
            SendMessageW(child, WM_TIMER, 1, 0);
        };
        blocks_on(1); CHECK(ti->marker == -1, "no marker yet: %d", ti->marker);
        const Instrument i = state(); const int frames = (int)clip().frames();
        auto place = [&](int slice) { return (int)((double)(frames-1)*i.slice_points[slice]/65535); };
        pads(2, 1); blocks_on(1); const int a = ti->marker;
        CHECK(a >= place(2) && a < place(3) && state().selected_slice == 2, "pad 3: marker %d, slice at %d, chosen %d", a, place(2), state().selected_slice);
        save_bmp(child, w, h, "playback_marker.bmp");
        for (int k = 0; k < 400 && ti->marker >= 0 && ti->marker < place(3); ++k) blocks_on(1);
        CHECK(ti->marker > place(3), "goes on into the next slice: %d of %d", ti->marker, place(3));
        pads(2, 0); blocks_on(3); CHECK(ti->marker == -1, "released: %d", ti->marker);
        f4(); CHECK(ti->screen == 5, "sample editor: %d", ti->screen);
        pads(36, 1); blocks_on(2); const int low = ti->marker; pads(36, 0); blocks_on(3);
        pads(24, 1); blocks_on(2); const int high = ti->marker; save_bmp(child, w, h, "editor_marker.bmp"); pads(24, 0); blocks_on(3);
        CHECK(low > 0 && std::abs(high-2*low) <= 3 && ti->marker == -1, "pads are pitches, from the start: %d %d", low, high);
        // the same with the PC keyboard and with a MIDI keyboard (they played slices, mostly the last one)
        auto keyboard = [&](unsigned scan, int vk) {
            SendMessageW(child, WM_KEYDOWN, (WPARAM)vk, (LPARAM)(1u | scan << 16)); blocks_on(2); const int at = ti->marker;
            SendMessageW(child, WM_KEYUP, (WPARAM)vk, (LPARAM)(1u | scan << 16 | 3u << 30)); blocks_on(3); return at;
        };
        const int z = keyboard(0x2c, 'Z'), up = keyboard(0x10, 'Q');
        CHECK(z > 0 && std::abs(up-2*z) <= 3, "PC keyboard: %d %d", z, up);
        TestEvents midi{&test_events_vt, {}};
        auto midi_key = [&](int pitch, bool down) {
            Steinberg_Vst_Event e{}; e.type = down ? Steinberg_Vst_Event_EventTypes_kNoteOnEvent : Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
            if (down) { e.Steinberg_Vst_Event_noteOn.pitch = (Steinberg_int16)pitch; e.Steinberg_Vst_Event_noteOn.velocity = 1; e.Steinberg_Vst_Event_noteOn.noteId = -1; }
            else { e.Steinberg_Vst_Event_noteOff.pitch = (Steinberg_int16)pitch; e.Steinberg_Vst_Event_noteOff.noteId = -1; }
            midi.events.push_back(e);
            Steinberg_Vst_AudioBusBuffers out{}; out.numChannels = 2; out.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = chan;
            Steinberg_Vst_ProcessData d{}; d.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32; d.numSamples = 512; d.numOutputs = 1; d.outputs = &out;
            d.inputEvents = (Steinberg_Vst_IEventList *)&midi; in.proc->lpVtbl->process(in.proc, &d); midi.events.clear();
        };
        auto midi_note = [&](int pitch) { midi_key(pitch, true); blocks_on(1); const int at = ti->marker; midi_key(pitch, false); blocks_on(3); return at; };
        const int m60 = midi_note(60), m72 = midi_note(72);
        CHECK(m60 == z && std::abs(m72-2*m60) <= 3 && ti->marker == -1, "MIDI keyboard: %d %d", m60, m72);
        drag(SeWave, 0.5, 0.9); SendMessageW(child, WM_TIMER, 1, 0); const int part = midi_note(60);
        CHECK(part > frames*49/100 && part < frames*52/100, "MIDI from the start of the selection: %d of %d", part, frames);
        ti->tracker_hold = 0; f4(); CHECK(ti->screen == 10, "playback again: %d", ti->screen);
        SendMessageW(child, WM_TIMER, 1, 0); const int m38 = midi_note(38);
        CHECK(m38 >= place(2) && m38 < place(3), "MIDI in Sample Playback: slice 3, %d", m38);
    }
    {   // the Tracker's Insert, Delete, Copy
        auto tracker = [&](std::initializer_list<std::array<int, 3>> list) {
            int n = 0;
            for (auto &x : list) { for (int k = 0; k < 3; ++k) ti->tracker_event[n][k] = x[k]; ++n; }
            ti->tracker_events = n; SendMessageW(child, WM_TIMER, 1, 0); paint();
        };
        auto tap = [&](int b) { tracker({{0, b, 1}, {0, b, 0}}); };
        auto slot = [&](int i) { Stream x = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(x)); Project q; EditorPrefs e; load_state(q, e, x.d.data(), x.d.size()); return q.instrument[i]; };
        click(PbMore);                                 // the page with the slices
        if (has(PbAuto)) click(PbMore);
        tap(27); CHECK(state().slices == 7, "Delete takes a slice out: %d", state().slices);
        tap(25); CHECK(state().slices == 8, "Insert adds one: %d", state().slices);
        tap(15); CHECK(ti->screen == 5, "sample editor");
        tap(13); CHECK(ti->screen == 2, "loader");
        if (ti->loader_focus != 1) { tap(32); }
        CHECK(ti->loader_focus == 1, "the instruments: %d", ti->loader_focus);
        const Instrument from = slot(0);
        tracker({{0, 29, 1}, {0, 24, 1}, {0, 24, 0}, {0, 29, 0}}); CHECK(slot(0).source_path == from.source_path, "nothing to paste yet");
        tap(24); tracker({{0, 19, 1}, {1, 9, 1}, {1, 9, 0}, {0, 19, 0}}); CHECK(ti->cur_instr == 9, "instrument 10: %d", ti->cur_instr);
        tracker({{0, 29, 1}, {0, 24, 1}, {0, 24, 0}, {0, 29, 0}});
        Project q; q.instrument[0] = from; q.instrument[1] = slot(9); edit::Clip a, b;
        CHECK(q.instrument[1].active && q.instrument[1].volume == from.volume && q.instrument[1].slices == from.slices && q.instrument[1].source_path != from.source_path, "instrument pasted: %s", ti->notice);
        CHECK(edit::load_clip(q, 0, a) && edit::load_clip(q, 1, b) && a.ch[0] == b.ch[0] && a.channels == b.channels, "with the same sample");
        tap(27); CHECK(slot(9).active, "Delete removes no instrument");
        tap(15); if (!has(SeUndo)) click(SeMore);
        click(SeUndo); CHECK(!slot(9).active, "Undo takes the paste back");
    }
    v->lpVtbl->removed(v); v->lpVtbl->release(v); DestroyWindow(parent);
    stop_inst(in); close_inst(in);
}

static void grp_asio()
{
    // every sample format there and back
    const float x[] = {0, 0.5f, -0.5f, 0.999f, -1, 0.25f};
    for (int type = 0; type < 28; ++type) {
        if (!asio_sample_bytes(type)) continue;
        uint8_t raw[64]; float y[6];
        asio_write_samples(type, raw, x, 1, 6);
        asio_read_samples(type, raw, y, 1, 6);
        double worst = 0;
        for (int i = 0; i < 6; ++i) worst = std::max(worst, (double)std::fabs(x[i]-y[i]));
        CHECK(worst < 1e-4, "format %d: error %g", type, worst);
    }
    iasio_vtbl vt = fake_asio_vtbl();
    auto prepare = [](double rate, void *) { g_asio_rate = rate; };
    auto render = [](const float *in, int nin, float *out, int n, void *) {
        g_asio_in = in && nin == 2 ? in[1] : 0;
        for (int i = 0; i < n; ++i) { out[2*i] = 0.5f; out[2*i+1] = -0.25f; }
    };
    auto notify = [](int what) { g_asio_notified = what; };
    FakeAsio d; d.face.v = &vt;
    asio_info info;
    CHECK(asio_host_open(&d.face, nullptr, 128, 0, prepare, render, nullptr, notify, &info) == 1, "open: %s", info.err);
    CHECK(info.bufsize == 128 && d.frames == 128 && g_asio_rate == 96000 && d.started == 1, "size %d rate %.0f", info.bufsize, g_asio_rate);
    const float input = 0.75f;
    if (d.mem.size() == 8) {
        asio_write_samples(d.type, d.mem[7].data(), &input, 1, 1);
        d.cb->bufferSwitch(1, 1);
        CHECK(((int32_t *)d.mem[1].data())[127] == 1073741824 && ((int32_t *)d.mem[3].data())[0] == -536870912, "output samples");
        CHECK(((int32_t *)d.mem[0].data())[0] == 0, "wrong half written");
        CHECK(std::fabs(g_asio_in-0.75f) < 1e-6, "input %.4f", g_asio_in);
    } else CHECK(false, "%zu buffers", d.mem.size());
    d.cb->asioMessage(kAsioResetRequest, 0, nullptr, nullptr);
    CHECK(g_asio_notified == 1, "reset request lost");
    asio_host_close();
    CHECK(d.stopped == 1 && d.disposed == 1 && d.refs == 0 && !asio_host_running(), "close: %d %d %d", d.stopped, d.disposed, d.refs);
    FakeAsio bad; bad.face.v = &vt; bad.init_ok = false;
    CHECK(!asio_host_open(&bad.face, nullptr, 1, 0, prepare, render, nullptr, notify, &info) && bad.refs == 0 &&
          strstr(info.err, "unplugged"), "failed init: '%s' refs %d", info.err, bad.refs);
}

static void grp_lifetime()
{
    // a view keeps the plugin alive after the host released the component
    Inst in = open_inst();
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    close_inst(in);
    CHECK(g_info()->plugins_alive == 1, "plugin died under its view: %d", g_info()->plugins_alive);
    v->lpVtbl->release(v);
    CHECK(g_info()->plugins_alive == 0, "plugins alive %d", g_info()->plugins_alive);
    // many instances
    Inst many[8];
    for (Inst &m : many) m = open_inst();
    CHECK(g_info()->plugins_alive == 8, "8 instances: %d", g_info()->plugins_alive);
    for (Inst &m : many) close_inst(m);
    CHECK(g_info()->plugins_alive == 0 && g_info()->views_alive == 0, "leak: plugins %d views %d", g_info()->plugins_alive, g_info()->views_alive);
}

// An external MIDI clock against audio blocks, both simulated: tempo found, no drift, tempo change, loss.
static void grp_midi()
{
    ptv::MidiClock c;
    const double rate = 48000;
    double ppq = 0, own = 100, tick_at = 0.0005, ext = 0, bpm = 125, now = 0, worst = 0;
    unsigned seed = 1;
    c.start(0);
    CHECK(c.tempo(0) == 0, "tempo before the first clock");
    auto run = [&](double until, double settle) {
        worst = 0;
        double from = now;
        while (now < until) {
            for (; tick_at <= now; tick_at += 60 / (24 * bpm)) {
                seed = seed * 1103515245 + 12345;
                double jitter = ((seed >> 16) % 1000) * 1e-6;             // up to 1 ms late, as over USB
                c.clock(std::min(now, tick_at + jitter), now, ppq);
                ext += 1 / 24.0;                                          // position after this clock
            }
            double t = c.tempo(now);
            if (t > 0) own = t;
            double ahead = ppq - (ext - 1 / 24.0 + (now - (tick_at - 60 / (24 * bpm))) * bpm / 60);
            if (now - from > settle) worst = std::max(worst, std::fabs(ahead));
            ppq += 480 * own / (60 * rate);
            now += 480 / rate;
        }
    };
    run(60, 5);
    CHECK(std::fabs(c.bpm(now) - 125) < 0.3 && worst < 0.03, "125 BPM: %.2f, off by %.4f beats", c.bpm(now), worst);
    bpm = 90;
    run(120, 6);
    CHECK(std::fabs(c.bpm(now) - 90) < 0.3 && worst < 0.03, "90 BPM: %.2f, off by %.4f beats", c.bpm(now), worst);
    CHECK(c.bpm(now + 0.6) == 0 && c.tempo(now + 0.6) == 0, "a lost clock is noticed");
    ppq += 3;
    run(now + 1, 0.2);
    CHECK(worst < 0.1, "a large offset is caught up: %.4f", worst);
    c.stop();
    double before = ppq;
    c.clock(now, now, ppq);
    CHECK(ppq == before && !c.running(), "stopped: the position is left alone");
}

// The Song screen (fSongEdit.cpp) and notes from the DAW in record mode, through a plugin that really processes.
static void grp_song()
{
    using namespace ptv;
    {   // the notes of the pads (CE mtPadBoard.cpp): chromatic, C major, rows a fourth apart
        CHECK(ce::pad_note(36, 0, 11, 24) == 36 && ce::pad_note(47, 0, 11, 24) == 47 && ce::pad_note(24, 0, 11, 24) == 48 && ce::pad_note(11, 0, 11, 24) == 83, "chromatic pads");
        CHECK(ce::pad_note(37, 2, 11, 24) == 38 && ce::pad_note(38, 2, 11, 24) == 40 && ce::pad_note(39, 2, 11, 24) == 41 && ce::pad_note(24, 2, 11, 24) == 57, "major: %d %d", ce::pad_note(37, 2, 11, 24), ce::pad_note(24, 2, 11, 24));
        CHECK(ce::pad_note(24, 0, 0, 24) == 37 && ce::pad_note(0, 0, 11, 36) == 84 && ce::pad_note(11, 5, 11, 60) == ce::kMaxNote, "layout 1, root, top: %d %d %d", ce::pad_note(24, 0, 0, 24), ce::pad_note(0, 0, 11, 36), ce::pad_note(11, 5, 11, 60));
        Project p, q; EditorPrefs e; p.pad_scale = 2; p.pad_layout = 4; p.pad_root = 26;
        std::vector<uint8_t> b = save_state(p, e);
        CHECK(load_state(q, e, b.data(), b.size()) && q.pad_scale == 2 && q.pad_layout == 4 && q.pad_root == 26 && q.mix[0].volume == p.mix[0].volume, "pads in the state");
        const std::wstring to = std::wstring(g_out.begin(), g_out.end()) + L"\\pads_" + std::to_wstring(GetTickCount64());
        std::string err; LoadReport rep; Project fresh;
        CHECK(save_project_folder(to, fresh, err) && load_project_folder(to, q, rep, err) && q.pad_layout == 11 && q.pad_root == 24, "a new project: layout %d %s", q.pad_layout, err.c_str());
        std::vector<uint8_t> mt = file_bytes(to + L"\\project.mt");
        CHECK(mt.size() > 280 && mt[278] == 11, "in project.mt: %d", mt.size() > 280 ? mt[278] : -1);
        mt[277] = 2; mt[278] = 4; write_bytes(to + L"\\project.mt", mt);
        CHECK(load_project_folder(to, q, rep, err) && q.pad_scale == 2 && q.pad_layout == 4, "read from project.mt: %d %d", q.pad_scale, q.pad_layout);
        q.pad_scale = 0; CHECK(save_project_folder(to, q, err), "%s", err.c_str());
        mt = file_bytes(to + L"\\project.mt"); CHECK(mt[277] == 2 && mt[278] == 4, "saving leaves them as they are");
        mt[278] = 0; write_bytes(to + L"\\project.mt", mt);
        CHECK(load_project_folder(to, q, rep, err) && q.pad_layout == 0, "layout 1 of the Tracker is kept: %d", q.pad_layout);
        std::vector<uint8_t> own = file_bytes(to + L"\\.ptvst-project"); CHECK(own.size() > 4 && own[3] == '2', "mark"); own[3] = 'S'; write_bytes(to + L"\\.ptvst-project", own);
        CHECK(load_project_folder(to, q, rep, err) && q.pad_layout == 11 && save_project_folder(to, q, err) && file_bytes(to + L"\\project.mt")[278] == 11, "the old mistake is repaired");
        q.pad_scale = 7; q.pad_layout = 0; q.pad_root = 30; q.pads_edited = true;      // chosen in PTVST
        b = save_state(q, e); Project r;
        CHECK(load_state(r, e, b.data(), b.size()) && r.pads_edited && save_project_folder(to, r, err), "%s", err.c_str());
        mt = file_bytes(to + L"\\project.mt"); CHECK(mt[277] == 7 && mt[278] == 0 && mt[279] == 30, "chosen values in project.mt: %d %d %d", mt[277], mt[278], mt[279]);
        CHECK(load_project_folder(to, q, rep, err) && q.pad_scale == 7 && q.pad_layout == 0 && q.pad_root == 30 && !q.pads_edited, "and read again");
    }
    Project start;
    start.trackCount = 16;
    auto pattern = [](int length, int track, int note) {
        Pattern p;
        for (Track &t : p.track) t.length = (uint8_t)(length - 1);
        p.track[track].step[0].note = (int8_t)note;
        if (track >= 8) p.track[track].step[0].instrument = 48;
        return p;
    };
    start.pat = start.patterns[1] = pattern(32, 0, 40);
    start.pat.track[8].step[0].note = 60; start.pat.track[8].step[0].instrument = 48;    // sent as MIDI: shows a second start
    start.patterns[1] = start.pat;
    start.patterns[2] = pattern(16, 3, 42);
    start.song = {1, 2, 1};
    {   // the model alone
        Project p = start;
        song::State g;
        CHECK(song::track_used(p.pat, 0) && song::track_used(p.pat, 8) && !song::track_used(p.pat, 1), "tracks used");
        CHECK(song::empty_pattern(p) == 3, "first empty pattern %d", song::empty_pattern(p));
        g.copied = true; g.clip = {0, 1, 0, 1}; g.track = g.from_track = 9; g.from_row = 1;
        song::copy_blocks(p, g, 1);
        CHECK(p.patterns[2].track[9].step[0].note == kNoteEmpty && p.patterns[2].length() == 32, "sample notes stay out of MIDI tracks");
        int row = 1;
        CHECK(song::undo(p, g, row) && p.patterns[2].length() == 16 && !song::undo(p, g, row), "undo of a copy");
        CHECK(song::undo(p, g, row, true) && p.patterns[2].length() == 32 && song::undo(p, g, row) && p.patterns[2].length() == 16, "redo of a copy");
        g.clip = {0, 16, 1, 1}; g.track = 15; g.from_track = 0; g.from_row = 0;
        song::copy_blocks(p, g, 0);          // a whole pattern takes its length along, also into the one shown
        CHECK(p.pat.length() == 16 && p.pat.track[3].step[0].note == 42 && p.pat.track[0].step[0].note == kNoteEmpty, "whole pattern copied");
    }
    {   // names in patterns/patternsMetadata: layout of the CE, unknown bytes kept, a whole save and load
        std::vector<uint8_t> f;
        ce::write_pattern_names(f, {{1, "Intro"}, {255, std::string(30, 'z')}});
        CHECK(f.size() == 12816 && !memcmp(f.data(), "PAMD\1\0", 6) && f[8] == 0x10 && f[9] == 0x32 && !memcmp(f.data() + 66, "Intro\0", 6), "file of %zu bytes", f.size());
        f[66 + 40] = 77;
        ce::write_pattern_names(f, {{1, "Outro"}});
        std::map<int, std::string> m = ce::read_pattern_names(f);
        CHECK(m.size() == 1 && m[1] == "Outro" && f[66 + 40] == 77, "%zu names", m.size());
        for (int i = 0; i <= 30; ++i) f[66 + i] = 'x';
        CHECK(ce::read_pattern_names(f).empty() && ce::read_pattern_names({'P', 'A'}).empty(), "broken names taken");
        Project p = start, q;
        p.name = "Names"; p.pattern_name = {{1, "Intro"}, {2, "Chorus"}};
        std::wstring dir = from_utf8(g_out) + L"\\names_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
        std::string err; LoadReport rep;
        CHECK(save_project_folder(dir, p, err) && load_project_folder(dir, q, rep, err) && q.pattern_name == p.pattern_name, "names saved and loaded: %s", err.c_str());
        // tracks switched off: kept in the project folder, dropped when the song was changed elsewhere
        p.song_off = {0x100, 0x80010000u, 9};
        CHECK(save_project_folder(dir + L"_off", p, err) && load_project_folder(dir + L"_off", q, rep, err) && q.song_off == p.song_off, "tracks off saved and loaded: %s", err.c_str());
        {
            std::ofstream marker(std::filesystem::path(dir + L"_off") / L".ptvst-project", std::ios::binary | std::ios::trunc);
            const char other[] = {'P', 'T', 'V', 'S', 1, 0, 1, 1, 0, 0, 1, 9, 0};
            marker.write(other, sizeof other);
        }
        CHECK(load_project_folder(dir + L"_off", q, rep, err) && q.song_off.empty() && q.song == p.song, "tracks off of another song taken");
        {   // written by 0.19
            std::ofstream marker(std::filesystem::path(dir + L"_off") / L".ptvst-project", std::ios::binary | std::ios::trunc);
            const char old[] = {'P', 'T', 'V', 'S', 1, 0, 1, 2, 0, 0, 1, 9, 0};
            marker.write(old, sizeof old);
        }
        CHECK(load_project_folder(dir + L"_off", q, rep, err) && q.song_off == std::vector<uint32_t>({0x100, 0, 9}), "tracks off of 0.19 read");
        q = start; q.name = "Names"; q.song = {1, 7};
        CHECK(save_project_folder(dir + L"_new", q, err) && load_project_folder(dir + L"_new", q, rep, err) && q.patterns.count(7) && !song::track_used(q.patterns[7], 0), "an empty pattern of the song is written: %s", err.c_str());
        { EditorPrefs x; std::vector<uint8_t> data = save_state(p, x); Project y;
          CHECK(load_state(y, x, data.data(), data.size()) && y.song_off == p.song_off && y.pattern_name == p.pattern_name, "tracks off in the DAW project"); }
        CHECK(load_project_folder(dir, q, rep, err) && q.song_off.empty(), "all tracks on: %s", err.c_str());
        q.name = "Names"; q.pattern_name.clear();
        CHECK(save_project_folder(dir, q, err) && load_project_folder(dir, p, rep, err) && p.pattern_name.empty(), "names removed: %s", err.c_str());
        EditorPrefs e;
        q.pattern_name = {{7, "Seven"}};
        std::vector<uint8_t> state = save_state(q, e);
        CHECK(load_state(p, e, state.data(), state.size()) && p.pattern_name == q.pattern_name, "names in the DAW project");
    }
    Inst in = open_inst();
    Stream st = make_stream(save_state(start, EditorPrefs{}));
    CHECK(in.comp->lpVtbl->setState(in.comp, IBS(st)) == OK, "song state");
    start_inst(in);
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 1600, 900, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(v->lpVtbl->attached(v, parent, "HWND") == OK, "song editor");
    HWND child = GetWindow(parent, GW_CHILD);
    PtvstTestInfo *ti = g_info();
    auto paint = [&]() { pixel_at(child, 1520, 820, 0, 0); };
    auto tick = [&]() { SendMessageW(child, WM_TIMER, 1, 0); paint(); };
    auto project = [&]() { Stream o = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(o)); Project p; EditorPrefs e; load_state(p, e, o.d.data(), o.d.size()); return p; };
    auto press = [&](int vk) { key(child, vk); paint(); };
    auto host_key = [&](int ch, int code, int mods) { v->lpVtbl->onKeyDown(v, (Steinberg_char16)ch, (Steinberg_int16)code, (Steinberg_int16)mods); v->lpVtbl->onKeyUp(v, (Steinberg_char16)ch, (Steinberg_int16)code, 0); paint(); };
    auto button = [&](int i) { click_rect(child, ti->footer_rect[i]); paint(); };
    auto block = [&](int track, int line) {
        int w = ti->song_block[2] - ti->song_block[0] + ti->song_gap, h = ti->song_block[3] - ti->song_block[1] + ti->song_gap;
        int r[4] = {ti->song_block[0] + track*w, ti->song_block[1] + line*h, ti->song_block[2] + track*w, ti->song_block[3] + line*h};
        click_rect(child, r); paint();
    };
    float l[512], r[512];
    float *ch[] = {l, r};
    Steinberg_Vst_AudioBusBuffers bus{};
    bus.numChannels = 2; bus.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = ch;
    Steinberg_Vst_ProcessContext ctx{};
    ctx.sampleRate = 48000; ctx.tempo = 120;
    TestEvents played{&test_events_vt, {}}, sent{&test_events_vt, {}};
    Steinberg_Vst_ProcessData d{};
    d.symbolicSampleSize = Steinberg_Vst_SymbolicSampleSizes_kSample32;
    d.numSamples = 512; d.numOutputs = 1; d.outputs = &bus; d.processContext = &ctx;
    d.inputEvents = (Steinberg_Vst_IEventList *)&played; d.outputEvents = (Steinberg_Vst_IEventList *)&sent;
    bool host = false;
    double beat = 0;                          // of the host, a step is 6000 samples
    auto run = [&](int blocks) {
        for (int i = 0; i < blocks; ++i) {
            ctx.state = Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid | (host ? Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying : 0) |
                        (host ? Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid : 0);
            ctx.projectTimeMusic = beat;
            in.proc->lpVtbl->process(in.proc, &d);
            played.events.clear();
            if (host) beat += 512*2/48000.0;
            if (i % 3 == 2) SendMessageW(child, WM_TIMER, 1, 0);
        }
        tick();
    };
    auto steps = [&](double n) { run((int)std::ceil(n*6000*120/project().tempo/512)); };
    { Project p = project(); CHECK(p.tempo == 130, "tempo %.1f", p.tempo); }

    // ---- opening, the notes do not change without REC ----
    paint();
    host_key(0, 48, 0);                       // F9
    CHECK(ti->screen == 3 && ti->song_count == 3 && ti->song_place == 1 && ti->song_state == 0, "song screen %d: %d entries, place %d", ti->screen, ti->song_count, ti->song_place);
    CHECK(!strcmp(ti->song_label[0], "Play Pattern") && !strcmp(ti->song_label[1], "Play Song") && !strcmp(ti->song_label[3], "Add Slot") && !strcmp(ti->song_label[7], "Tempo 130.0 BPM"),
          "buttons '%s' '%s' '%s' '%s'", ti->song_label[0], ti->song_label[1], ti->song_label[3], ti->song_label[7]);
    host_key('c', 0, 4); press(VK_DOWN); host_key('v', 0, 4); press(VK_LEFT);
    CHECK(ti->song_place == 0 && strstr(ti->song_hint, "REC") == nullptr, "hint gone with the next key: '%s'", ti->song_hint);
    press(VK_DELETE);
    { Project p = project(); CHECK(ti->rec == 0 && p.patterns[2].track[3].step[0].note == 42 && p.patterns[2].track[0].step[0].note == kNoteEmpty && strstr(ti->song_hint, "REC"), "notes changed without REC, '%s'", ti->song_hint); }
    press(VK_RIGHT); press(VK_HOME);
    CHECK(ti->song_place == 1 && ti->song_row == 0, "back in the list");
    press(VK_RIGHT); press(VK_UP);
    CHECK(ti->song_place == 2 && project().tempo == 131, "tempo by keys: place %d %.1f", ti->song_place, project().tempo);
    host_key(0, 14, 1);
    CHECK(std::fabs(project().tempo - 130.9f) < 0.01f, "tempo with Shift %.2f", project().tempo);
    press(VK_DELETE); press(VK_LEFT);
    CHECK(project().tempo == 130 && ti->song_place == 1, "tempo back to %.1f", project().tempo);

    // ---- slots, without REC ----
    press(VK_DOWN); press(VK_INSERT);
    CHECK((project().song == std::vector<uint8_t>{1, 2, 2, 1}) && ti->song_row == 2, "Add Slot: row %d of %d", ti->song_row, ti->song_count);
    button(6); button(6); button(5); press(VK_NEXT);
    CHECK((project().song == std::vector<uint8_t>{1, 2, 4, 1}), "pattern of the slot %d", project().song[2]);
    host_key(0, 16, 1);
    CHECK(project().song[2] == 14, "10 with Shift: %d", project().song[2]);
    button(4);
    CHECK((project().song == std::vector<uint8_t>{1, 2, 1}) && ti->song_row == 1, "Delete Slot: row %d of %d", ti->song_row, ti->song_count);
    press(VK_HOME); press(VK_DELETE); press(VK_DELETE); press(VK_DELETE);
    CHECK(project().song.size() == 1 && ti->rec == 0, "the last slot stays");
    in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
    paint();

    // ---- undo and redo of the list and the switched blocks, without REC ----
    {
        auto list = [&](std::vector<uint8_t> want) { return project().song == want; };
        auto off_now = [&](int entry) { return (int)project().off_at(entry); };
        host_key('z', 0, 4);
        CHECK(list({1, 2, 1}) && !strcmp(ti->song_hint, "Nothing to undo"), "a new project from the host has no old steps: '%s'", ti->song_hint);
        press(VK_HOME); press(VK_INSERT); button(6); button(6); button(6);
        block(8, 3); press(VK_HOME); button(4);
        CHECK(list({4, 2, 1}) && off_now(2) == 0x100, "changed list, %x", off_now(2));
        host_key('z', 0, 4);
        CHECK(list({1, 4, 2, 1}) && off_now(3) == 0x100 && ti->song_row == 0, "deleted entry back: %x, row %d", off_now(3), ti->song_row);
        host_key('z', 0, 4);
        CHECK(off_now(3) == 0 && ti->song_row == 3, "block back: %x", off_now(3));
        button(2);
        CHECK(list({1, 1, 2, 1}) && ti->song_row == 1, "three clicks on > are one step");
        button(2);
        CHECK(list({1, 2, 1}) && ti->song_row == 0, "added entry gone");
        for (int i = 0; i < 3; ++i) host_key('y', 0, 4);
        host_key('z', 0, 5);                      // Ctrl+Shift+Z
        CHECK(list({4, 2, 1}) && off_now(2) == 0x100 && ti->rec == 0, "redo: %zu entries, %x", project().song.size(), off_now(2));
        host_key('y', 0, 4);
        CHECK(!strcmp(ti->song_hint, "Nothing to redo"), "redo ends: '%s'", ti->song_hint);
        block(4, 3);
        CHECK(project().song.size() == 4, "free line");
        host_key('z', 0, 4);
        CHECK(list({4, 2, 1}), "added with a block: one step");
        in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
        paint(); host_key('z', 0, 4);
        CHECK(list({1, 2, 1}), "steps of another project used");
    }

    // ---- unsaved changes: asked before another project comes ----
    {
        std::wstring from(260, 0);                // folder to open; first one without a project
        GetCurrentDirectoryW(259, &from[0]);
        auto open = [&](int answer) { wcsncpy(ti->open_dir, from.c_str(), 259); ti->ask_answer = answer; int a = ti->asked; host_key('o', 0, 4); return ti->asked - a; };
        int bad = ti->open_failed;
        host_key(0, 16, 4); host_key(0, 15, 4); press(VK_DOWN); host_key(0, 40, 0); host_key(0, 48, 0);
        CHECK(open(IDCANCEL) == 0 && ti->open_failed == bad+1, "asked without a change");
        block(0, 0);
        CHECK(open(IDCANCEL) == 1 && ti->open_failed == bad+1, "Cancel stays: %d", ti->open_failed-bad);
        CHECK(open(IDYES) == 1 && ti->open_failed == bad+1, "not saved, so it stays");
        CHECK(open(IDNO) == 1 && ti->open_failed == bad+2, "No goes on: %d", ti->open_failed-bad);
        block(0, 0); host_key('z', 0, 4); host_key('z', 0, 4);
        CHECK(open(IDCANCEL) == 0, "all taken back: nothing to ask");
        std::wstring own = from_utf8(g_out) + L"\\own_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
        Project p = start, q;
        p.name = "Own";
        std::string err; LoadReport rep;
        CHECK(save_project_folder(own, p, err), "own project: %s", err.c_str());
        from = own;
        int good = ti->opened;
        CHECK(open(IDCANCEL) == 0 && ti->opened == good+1, "own project opened");
        host_key(0, 48, 0); block(0, 0);
        CHECK(open(IDYES) == 1 && ti->opened == good+2 && load_project_folder(own, q, rep, err) && q.off_at(0) == 1, "Yes saves first: %x", q.off_at(0));
        host_key(0, 48, 0); block(0, 0); host_key('s', 0, 4);
        CHECK(open(IDCANCEL) == 0 && ti->opened == good+3, "Ctrl+S: nothing to ask");
        host_key(0, 48, 0); block(0, 0);
        int before = ti->asked;
        host_key('r', 0, 4);
        CHECK(ti->asked == before+1 && ti->opened == good+3, "Reload asks as well");
        ti->ask_answer = 0; ti->open_dir[0] = 0;
        in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
        paint(); host_key(0, 48, 0); press(VK_HOME);
    }

    // ---- a click on a block: the track plays there or not, the notes stay ----
    auto off = [&](int entry) { return (int)project().off_at(entry); };
    block(8, 2);
    CHECK(off(0) == 0 && off(2) == 0x100 && project().pat.track[8].step[0].note == 60 && ti->song_row == 2, "track 9 off at entry 3: %x %x", off(0), off(2));
    save_bmp(child, 1520, 820, "song_off.bmp");
    auto mask = [&](int entry) { return project().mask_at(entry); };
    block(5, 1);
    CHECK(mask(1) == 0x200000 && strstr(ti->song_hint, "Track 6 is on, but has no notes in pattern 2"), "empty block on: %x '%s'", mask(1), ti->song_hint);
    block(6, 1); block(6, 1);
    CHECK(mask(1) == 0x200040, "empty block on and off: %x", mask(1));
    save_bmp(child, 1520, 820, "song_empty.bmp");
    block(6, 1); block(6, 1); block(6, 1); block(6, 1);
    CHECK(mask(1) == 0x200040, "again: %x", mask(1));
    in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
    paint(); block(8, 2);
    block(3, 1);
    CHECK(off(1) == 8 && !ti->song_hint[0], "track 4 off at entry 2: %x", off(1));
    press(VK_INSERT);
    CHECK(off(1) == 8 && off(2) == 8 && off(3) == 0x100, "Add Slot takes it along: %x %x %x", off(1), off(2), off(3));
    press(VK_NEXT);
    CHECK(off(2) == 8 && off(3) == 0x100 && project().song[2] == 3 && ti->pattern == 3, "another pattern keeps the switched tracks: %x, title %d", off(2), ti->pattern);
    click_rect(child, ti->footer_rect[6]); paint();
    CHECK(project().song[2] == 4 && !strcmp(ti->title_pattern, "Pattern 04"), "button below: %d, title '%s'", project().song[2], ti->title_pattern);
    save_bmp(child, 1520, 820, "song_choice.bmp");
    click_rect(child, ti->footer_rect[5]); paint(); host_key(0, 15, 4); host_key(0, 15, 4);
    CHECK(project().song[2] == 1 && ti->pattern == 1, "and back, also with Ctrl+PgUp: %d", project().song[2]);
    press(VK_DELETE);
    CHECK(off(1) == 8 && off(2) == 0x100 && project().song == start.song, "Delete Slot: %x %x", off(1), off(2));
    block(3, 1);
    CHECK(off(1) == 0, "and on again: %x", off(1));

    // ---- the free line adds the next pattern; the title goes on to new patterns ----
    auto line_at = [&](int line) { int h = ti->song_block[3] - ti->song_block[1] + ti->song_gap; int r[4] = {ti->song_list[0], ti->song_block[1] + line*h, ti->song_list[2], ti->song_block[3] + line*h}; click_rect(child, r); paint(); };
    line_at(5);
    CHECK(project().song == start.song, "only the line below the last one adds");
    line_at(3); line_at(4);
    CHECK((project().song == std::vector<uint8_t>{1, 2, 1, 2, 3}) && ti->song_row == 4 && ti->song_place == 1 && ti->naming == 0, "free line: %d entries, row %d", ti->song_count, ti->song_row);
    block(4, 5);
    CHECK(project().song.size() == 6 && project().song[5] == 4 && mask(5) == 0x100000, "a block in the free line: %zu entries, %x", project().song.size(), mask(5));
    save_bmp(child, 1520, 820, "song_added.bmp");
    { Project p = project(); CHECK(!p.patterns.count(3) && ti->pattern == 4, "adding alone writes no pattern, title %d", ti->pattern); }
    in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
    paint();
    host_key(0, 40, 0);
    for (int i = 0; i < 4; ++i) host_key(0, 16, 4);       // Ctrl+PgDn
    CHECK(ti->pattern == 5 && !strcmp(ti->title_pattern, "Pattern 05"), "on to new patterns: %d", ti->pattern);
    for (int i = 0; i < 6; ++i) host_key(0, 15, 4);
    { Project p = project(); CHECK(ti->pattern == 1 && p.patterns.size() == 2 && p.pat.track[0].step[0].note == 40, "back at %d, %zu patterns", ti->pattern, p.patterns.size()); }
    host_key(0, 48, 0);
    press(VK_ESCAPE);
    in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
    paint();

    // ---- pattern names ----
    auto twice = [&](LPARAM p) { SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, p); SendMessageW(child, WM_LBUTTONUP, 0, p); SendMessageW(child, WM_LBUTTONDBLCLK, MK_LBUTTON, p); SendMessageW(child, WM_LBUTTONUP, 0, p); paint(); };
    auto rename_entry = [&](int line) { twice(MAKELPARAM((ti->song_list[0] + ti->song_list[2]) / 2, ti->song_block[1] + line*(ti->song_block[3] - ti->song_block[1] + ti->song_gap) + 4)); };
    auto rename_title = [&]() { twice(MAKELPARAM((ti->name_rect[0] + ti->name_rect[2]) / 2, (ti->name_rect[1] + ti->name_rect[3]) / 2)); };
    press(VK_HOME);
    click_rect(child, ti->name_rect); paint();
    CHECK(ti->naming == 0, "one click does not rename");
    rename_title();
    CHECK(ti->naming == ti->pattern, "double click on the title: %d", ti->naming);
    press(VK_ESCAPE);
    rename_entry(1);
    CHECK(ti->naming == 2 && !ti->name_text[0], "naming pattern %d '%s'", ti->naming, ti->name_text);
    for (char c : std::string("Chorus 1x")) { key(child, VkKeyScanA(c) & 255); SendMessageW(child, WM_CHAR, (WPARAM)c, 0); }
    SendMessageW(child, WM_CHAR, 0xe4, 0);      // the Tracker has no umlauts
    press(VK_BACK);
    save_bmp(child, 1520, 820, "song_name.bmp");
    CHECK(!strcmp(ti->name_text, "Chorus 1") && ti->song_state == 0 && ti->screen == 3, "typed '%s'", ti->name_text);
    press(VK_RETURN);
    CHECK(ti->naming == 0 && project().pattern_name[2] == "Chorus 1" && project().pattern_name.size() == 1, "name '%s'", project().pattern_name[2].c_str());
    save_bmp(child, 1520, 820, "song_named.bmp");
    rename_entry(1); host_key('a', 0, 1); host_key(' ', 7, 0); host_key('b', 0, 0);
    CHECK(!strcmp(ti->name_text, "Chorus 1A b"), "typed through the host '%s'", ti->name_text);
    press(VK_ESCAPE);
    CHECK(ti->naming == 0 && ti->rec == 1 && project().pattern_name[2] == "Chorus 1", "Esc keeps the name");
    rename_entry(1);
    for (int i = 0; i < 40; ++i) SendMessageW(child, WM_CHAR, 'x', 0);
    paint();
    CHECK(strlen(ti->name_text) == 30, "at most 30 characters: %zu", strlen(ti->name_text));
    press(VK_ESCAPE);
    press(VK_RETURN);
    CHECK(ti->screen == 0 && !strcmp(ti->title_pattern, "02 Chorus 1"), "title '%s'", ti->title_pattern);
    save_bmp(child, 1520, 820, "pattern_named.bmp");
    rename_title(); press(VK_DELETE); press(VK_RETURN);
    CHECK(project().pattern_name.empty() && !strcmp(ti->title_pattern, "Pattern 02"), "name removed, title '%s'", ti->title_pattern);
    in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
    click_rect(child, ti->mbar[2]); paint();
    click_rect(child, ti->menu_item[menu_entry(ti, "Song mode")]); paint();

    // ---- blocks: choose, copy, paste, undo, delete ----
    block(0, 0);
    CHECK(ti->song_place == 0 && project().off_at(0) == 1 && ti->song_sel[0] == 0 && ti->song_sel[1] == 0 && ti->song_sel[2] == 1, "block clicked: place %d track %d", ti->song_place, ti->song_sel[0]);
    host_key('c', 0, 4);
    block(1, 1); host_key('v', 0, 4);
    { Project p = project(); CHECK(p.patterns[2].track[1].step[0].note == 40 && p.patterns[2].track[3].step[0].note == 42 && p.patterns[2].length() == 32, "pasted block: note %d length %d", p.patterns[2].track[1].step[0].note, p.patterns[2].length()); }
    button(2);
    { Project p = project(); CHECK(p.patterns[2].track[1].step[0].note == kNoteEmpty && p.patterns[2].length() == 16, "undo of the paste"); }
    host_key(0, 13, 1); host_key(0, 13, 1); host_key(0, 12, 1);       // Shift+Right twice, Shift+Up
    CHECK(ti->song_sel[0] == 1 && ti->song_sel[1] == 0 && ti->song_sel[2] == 3 && ti->song_sel[3] == 2, "selection %d %d %d %d", ti->song_sel[0], ti->song_sel[1], ti->song_sel[2], ti->song_sel[3]);
    save_bmp(child, 1520, 820, "song_blocks.bmp");
    press(VK_DELETE);
    { Project p = project(); CHECK(p.patterns[2].track[3].step[0].note == kNoteEmpty && p.pat.track[0].step[0].note == 40, "blocks deleted"); }
    button(2); button(2);
    CHECK(project().patterns[2].track[3].step[0].note == 42, "undo of the delete");
    press(VK_RIGHT);
    CHECK(ti->song_sel[0] == 4 && ti->song_sel[1] == 1 && ti->song_sel[2] == 1, "the walk goes on from the lower right: %d %d", ti->song_sel[0], ti->song_sel[1]);
    for (int i = 0; i < 12; ++i) press(VK_RIGHT);
    CHECK(ti->song_place == 1 && ti->song_row == 1, "right of the last track is the list: %d", ti->song_place);

    // ---- playing: from the entry chosen, loop, back to the song, all without a gap ----
    press(VK_ESCAPE);
    tick();
    host_key(' ', 7, 0); run(2);
    CHECK(ti->song_state == 1 && ti->song_slot == 1 && ti->last_row == 0 && ti->pattern == 2, "Play Song: state %d slot %d row %d pattern %d", ti->song_state, ti->song_slot, ti->last_row, ti->pattern);
    CHECK(!strcmp(ti->song_label[0], "Loop Pattern") && !strcmp(ti->song_label[1], "Stop"), "buttons playing '%s' '%s'", ti->song_label[0], ti->song_label[1]);
    steps(16.5);
    CHECK(ti->song_slot == 2 && ti->song_row == 2 && ti->pattern == 1 && ti->last_row == 0, "next entry: slot %d pattern %d row %d", ti->song_slot, ti->pattern, ti->last_row);
    steps(3);
    size_t count = sent.events.size();
    int row = ti->last_row;
    button(0); run(1);
    CHECK(ti->song_state == 2 && ti->song_slot == 2 && ti->last_row >= row && ti->last_row <= row+1 && sent.events.size() == count, "Loop Pattern: slot %d row %d->%d, %zu MIDI events", ti->song_slot, row, ti->last_row, sent.events.size()-count);
    save_bmp(child, 1520, 820, "song_loop.bmp");
    steps(32);
    CHECK(ti->song_slot == 2 && ti->last_row >= row && ti->last_row <= row+2, "the loop repeats: slot %d row %d", ti->song_slot, ti->last_row);
    count = sent.events.size(); row = ti->last_row;
    button(0); run(1);
    CHECK(ti->song_state == 1 && ti->song_slot == 2 && ti->last_row >= row && ti->last_row <= row+1 && sent.events.size() == count, "Continue Song: slot %d row %d->%d, %zu MIDI events", ti->song_slot, row, ti->last_row, sent.events.size()-count);
    steps(30);
    CHECK(ti->song_slot == 0 && ti->song_state == 1, "the song starts over: slot %d", ti->song_slot);
    // changing the song before the playing entry does not move it
    press(VK_ESCAPE); press(VK_DOWN); press(VK_DOWN); press(VK_INSERT);
    row = ti->last_row; run(1);
    CHECK(ti->song_slot == 0 && ti->last_row - row <= 1 && ti->last_row >= row && ti->song_row == 3, "editing while playing: slot %d row %d->%d", ti->song_slot, row, ti->last_row);
    press(VK_DELETE); press(VK_ESCAPE);
    host_key(0, 40, 0); steps(33);
    CHECK(ti->screen == 0 && ti->pattern == 2, "the pattern screen follows the song: pattern %d", ti->pattern);
    host_key(' ', 7, 0); run(1);
    CHECK(ti->last_playing == 0, "Space stops");
    host_key(' ', 7, 0); run(1); steps(17);
    CHECK(ti->last_playing == 1 && ti->last_row <= 2 && ti->pattern == 2, "from the pattern screen the pattern plays: row %d pattern %d", ti->last_row, ti->pattern);
    click_rect(child, ti->mbar[2]); paint();
    click_rect(child, ti->menu_item[menu_entry(ti, "Song mode")]); run(1);
    CHECK(ti->song_state == 2 && ti->song_slot == 1, "opened while a pattern plays: state %d slot %d", ti->song_state, ti->song_slot);
    button(1); run(1);
    CHECK(ti->song_state == 0 && ti->last_playing == 0, "Stop");

    // ---- Preview Track: one track, once ----
    press(VK_ESCAPE); block(8, 0);
    host_key(' ', 7, 1); run(2);
    CHECK(ti->song_state == 3 && ti->song_slot == 0 && !strcmp(ti->song_label[0], "Stop"), "Preview Track: state %d '%s'", ti->song_state, ti->song_label[0]);
    steps(29);
    CHECK(ti->last_playing == 1, "preview still plays");
    steps(4);
    CHECK(ti->last_playing == 0 && ti->song_state == 0, "preview ends by itself");
    press(VK_ESCAPE);

    // ---- with the DAW: its position counts ----
    host = true; beat = 35/4.0; run(1);
    CHECK(ti->song_state == 1 && ti->song_slot == 1 && ti->last_row == 3 && !strcmp(ti->song_label[7], "Ext Tempo 120 BPM"), "DAW at step 36: slot %d row %d '%s'", ti->song_slot, ti->last_row, ti->song_label[7]);
    button(0); beat = 50/4.0; run(1);
    CHECK(ti->song_state == 2 && ti->song_slot == 1 && ti->last_row == 2, "loop with the DAW: slot %d row %d", ti->song_slot, ti->last_row);
    button(0); run(1);
    CHECK(ti->song_state == 1 && ti->song_slot == 2 && ti->last_row == 2, "back at the DAW position: slot %d row %d", ti->song_slot, ti->last_row);
    host = false; run(1);
    // ---- blocks switched while the DAW plays ----
    in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{}))));
    paint(); block(8, 2); sent.events.clear();
    auto ons = [&]() { int n = 0; for (auto &e : sent.events) n += e.type == Steinberg_Vst_Event_EventTypes_kNoteOnEvent; return n; };
    auto offs = [&]() { int n = 0; for (auto &e : sent.events) n += e.type == Steinberg_Vst_Event_EventTypes_kNoteOffEvent; return n; };
    tick(); host = true; beat = 0; run(1);
    CHECK(ons() == 1, "entry 1 plays track 9: %d notes", ons());
    beat = 48/4.0; run(1);
    CHECK(ons() == 1 && ti->song_slot == 2, "entry 3 does not: %d notes, slot %d", ons(), ti->song_slot);
    block(8, 2); tick(); beat = 47/4.0; run(14);
    CHECK(off(2) == 0 && ons() == 2, "switched on while playing: %d notes", ons());
    int ended = offs();
    block(8, 2); tick(); run(14);
    CHECK(off(2) == 0x100 && ons() == 2 && offs() == ended+1, "switched off while it sounds: %d ends", offs()-ended);
    press(VK_HOME); run(2);
    CHECK(ti->song_row == 0 && ti->song_slot == 2, "the choice stays while playing: row %d slot %d", ti->song_row, ti->song_slot);
    host = false; run(1); sent.events.clear();
    view_size(v, 800, 480); save_bmp(child, 800, 480, "song_800x480.bmp"); view_size(v, 1520, 820);

    // ---- notes from the DAW ----
    host_key(0, 40, 0); tick();
    auto note = [&](int pitch, int offset, float velocity = 0.8f) {
        Steinberg_Vst_Event e{};
        e.type = Steinberg_Vst_Event_EventTypes_kNoteOnEvent; e.sampleOffset = offset;
        e.Steinberg_Vst_Event_noteOn.pitch = (Steinberg_int16)pitch; e.Steinberg_Vst_Event_noteOn.velocity = velocity; e.Steinberg_Vst_Event_noteOn.noteId = -1;
        played.events.push_back(e);
        e.type = Steinberg_Vst_Event_EventTypes_kNoteOffEvent; e.sampleOffset = offset;
        e.Steinberg_Vst_Event_noteOff.pitch = (Steinberg_int16)pitch; e.Steinberg_Vst_Event_noteOff.velocity = 0; e.Steinberg_Vst_Event_noteOff.noteId = -1;
        played.events.push_back(e);
    };
    press(VK_HOME);
    while (ti->cursor_track < 4) press(VK_TAB);
    auto at = [&](int step) { return (int)project().pat.track[4].step[step].note; };
    note(60, 0); run(1);
    CHECK(at(0) == kNoteEmpty, "written without REC: %d", at(0));
    press(VK_ESCAPE);
    note(60, 0); note(64, 100); run(1);
    CHECK(at(0) == 48 && at(1) == 52 && ti->cursor_row == 2, "stopped: %d %d, cursor %d", at(0), at(1), ti->cursor_row);
    host = true; beat = 8/4.0 - 256*2/48000.0;      // step 9 starts at sample 256 of the block
    note(65, 100); note(67, 256); note(68, 511); run(1);
    CHECK(at(7) == 53 && at(8) == 56 && ti->cursor_row == 2, "playing: steps 8 and 9 hold %d %d", at(7), at(8));
    beat = 12/4.0; note(69, 0, 0); run(1);
    CHECK(at(12) == kNoteEmpty, "velocity 0 is no note: %d", at(12));
    host = false; run(1);
    host_key('z', 0, 4);
    CHECK(at(8) == 55, "undo takes back one note: %d", at(8));
    press(VK_HOME); host_key('+', 0, 1); note(60, 0); run(1);
    CHECK(ti->cursor_row == 2, "two steps after a MIDI note: %d", ti->cursor_row);
    host_key('-', 0, 1);
    // in the song the note goes into the pattern that plays
    click_rect(child, ti->mbar[2]); paint();
    click_rect(child, ti->menu_item[menu_entry(ti, "Song mode")]); tick();
    host = true; beat = 36/4.0; run(1);
    host_key(0, 40, 0); note(70, 0); run(1);
    CHECK(ti->pattern == 2 && at(4) == 58, "song: pattern %d step 5 holds %d", ti->pattern, at(4));
    host = false; run(1);
    // no window: nothing is kept for later
    v->lpVtbl->removed(v);
    note(72, 0); d.numSamples = 512; ctx.state = 0; in.proc->lpVtbl->process(in.proc, &d); played.events.clear();
    Project before = project();
    v->lpVtbl->attached(v, parent, "HWND"); child = GetWindow(parent, GW_CHILD); tick();
    Project after = project();
    bool same = true;
    for (int i = 0; i < 128; ++i) same = same && before.pat.track[4].step[i].note == after.pat.track[4].step[i].note;
    CHECK(same, "a note played without a window was written later");
    // ---- the Tracker's pads in record mode while the DAW plays (CE handleNoteOn): the nearest step, OFF at the release ----
    {
        in.comp->lpVtbl->setState(in.comp, IBS(st = make_stream(save_state(start, EditorPrefs{})))); tick();
        click_rect(child, ti->mbar[2]); paint();
        if (ti->menu_item_flags[menu_entry(ti, "Song mode")] & 2) click_rect(child, ti->menu_item[menu_entry(ti, "Song mode")]); else press(VK_ESCAPE);
        host_key(0, 40, 0); tick();
        if (!ti->rec) press(VK_ESCAPE);
        press(VK_HOME); for (int k = 0; k < 100 && (ti->cursor_track > 1 || ti->cursor_col); ++k) press(VK_LEFT);
        for (int k = 0; k < 16 && ti->cursor_track < 1; ++k) press(VK_TAB);
        ti->tracker_hold = 1;
        auto pads = [&](std::initializer_list<std::array<int, 2>> list) {
            int n = 0;
            for (auto &x : list) { ti->tracker_event[n][0] = 1; ti->tracker_event[n][1] = x[0]; ti->tracker_event[n++][2] = x[1]; }
            ti->tracker_events = n; SendMessageW(child, WM_TIMER, 1, 0);
        };
        auto cell = [&](int t, int r) { return (int)project().pat.track[t].step[r].note; };
        CHECK(ti->rec && ti->cursor_track == 1 && ti->cursor_col == 0, "ready: rec %d track %d column %d", ti->rec, ti->cursor_track, ti->cursor_col);
        sent.events.clear();
        host = true; beat = 4.2/4; run(1);
        pads({{36, 1}}); beat = 4.2/4; run(1);
        CHECK(cell(1, 4) == 36 && cell(1, 5) == kNoteEmpty, "a little late: step 5 holds %d", cell(1, 4));
        beat = 6.7/4; pads({{36, 0}}); run(1);           // rounded up: written when the step is over
        CHECK(cell(1, 7) == kNoteEmpty, "not before its step is over");
        Sleep(110); beat = 7.2/4; run(1);
        CHECK(cell(1, 7) == kNoteOff && cell(1, 6) == kNoteEmpty, "OFF at the release: %d", cell(1, 7));
        int on36 = 0; for (auto &e : sent.events) on36 += e.type == Steinberg_Vst_Event_EventTypes_kNoteOnEvent && e.Steinberg_Vst_Event_noteOn.pitch == 48;
        CHECK(on36 == 1, "heard once: %d", on36);
        beat = 10/4.0; run(1); pads({{36, 1}, {40, 1}, {43, 1}}); beat = 10/4.0; run(1);
        CHECK(cell(1, 10) == 36 && cell(2, 10) == 40 && cell(3, 10) == 43 && cell(0, 10) == kNoteEmpty, "chord: %d %d %d", cell(1, 10), cell(2, 10), cell(3, 10));
        beat = 10.1/4; pads({{36, 0}, {40, 0}, {43, 0}}); run(1);
        CHECK(cell(1, 11) == kNoteOff && cell(3, 11) == kNoteOff && cell(1, 10) == 36, "a short tap: OFF on the next step, %d", cell(1, 11));
        beat = 4/4.0; run(1); pads({{38, 1}, {38, 0}}); beat = 4/4.0; run(1);
        CHECK(cell(1, 4) == 36 && cell(2, 4) == 38, "a step in use is left alone: %d %d", cell(1, 4), cell(2, 4));
        beat = 31.8/4; run(1); pads({{36, 1}}); beat = 31.8/4; run(1); pads({{36, 0}}); host = false; run(1);
        CHECK(cell(1, 0) == 36, "behind the last step comes the first: %d", cell(1, 0));
        ti->tracker_hold = 0; tick();
        host_key('z', 0, 4); CHECK(cell(1, 0) == kNoteEmpty && cell(2, 4) == 38, "undo of the last pad");
    }
    // ---- a long song scrolls; the mouse selects blocks; double click renames, Enter opens the pattern ----
    Project big = start;
    big.song.clear();
    for (int i = 0; i < 60; ++i) big.song.push_back((uint8_t)(1 + i % 2));
    big.mix[8].mute = true;
    st = make_stream(save_state(big, EditorPrefs{}));
    in.comp->lpVtbl->setState(in.comp, IBS(st));
    click_rect(child, ti->mbar[2]); paint();
    click_rect(child, ti->menu_item[menu_entry(ti, "Song mode")]); paint();
    press(VK_ESCAPE);
    if (ti->rec) press(VK_ESCAPE);
    press(VK_END);
    int visible = (ti->song_list[3] - ti->song_block[1]) / (ti->song_block[3] - ti->song_block[1] + ti->song_gap);
    CHECK(ti->song_row == 59 && ti->song_top + visible >= 59 && ti->song_top < 59, "end: row %d top %d of %d lines", ti->song_row, ti->song_top, visible);
    for (int i = 0; i < 3; ++i) press(VK_UP);
    int mid = (ti->song_list[0] + ti->song_list[2]) / 2;
    POINT wheel = {mid, 400};
    ClientToScreen(child, &wheel);
    SendMessageW(child, WM_MOUSEWHEEL, MAKEWPARAM(0, (WORD)(short)(20*WHEEL_DELTA)), MAKELPARAM(wheel.x, wheel.y)); paint();
    CHECK(ti->song_row == 36 && ti->song_top <= 35, "wheel: row %d top %d", ti->song_row, ti->song_top);
    save_bmp(child, 1520, 820, "song_long.bmp");
    press(VK_ESCAPE);
    int bw = ti->song_block[2] - ti->song_block[0] + ti->song_gap, bh = ti->song_block[3] - ti->song_block[1] + ti->song_gap;
    LPARAM from = MAKELPARAM(ti->song_block[0] + 2*bw + 4, ti->song_block[1] + 3*bh + 4), to = MAKELPARAM(ti->song_block[0] + 5*bw + 4, ti->song_block[1] + bh + 4);
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, from); SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, to); SendMessageW(child, WM_LBUTTONUP, 0, to); paint();
    CHECK(ti->song_sel[0] == 2 && ti->song_sel[2] == 4 && ti->song_sel[1] == ti->song_top + 1 && ti->song_sel[3] == 3, "dragged selection %d %d %d %d", ti->song_sel[0], ti->song_sel[1], ti->song_sel[2], ti->song_sel[3]);
    LPARAM bar = MAKELPARAM((ti->song_bar[0] + ti->song_bar[2]) / 2, 400);
    CHECK(!strncmp(ti->song_label[7], "Ext", 3), "tempo of the DAW stays in charge: '%s'", ti->song_label[7]);
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, bar); SendMessageW(child, WM_MOUSEMOVE, MK_LBUTTON, bar - (40 << 16)); SendMessageW(child, WM_LBUTTONUP, 0, bar - (40 << 16)); paint();
    CHECK(ti->song_place == 2 && project().tempo == 130, "tempo changed against the DAW: %.1f", project().tempo);
    LPARAM second = MAKELPARAM(mid, ti->song_block[1] + bh + 4);
    int want = big.song[ti->song_top + 1];
    SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, second); SendMessageW(child, WM_LBUTTONUP, 0, second); SendMessageW(child, WM_LBUTTONDBLCLK, MK_LBUTTON, second); SendMessageW(child, WM_LBUTTONUP, 0, second); paint();
    CHECK(ti->screen == 3 && ti->naming == want, "double click names pattern %d: %d", want, ti->naming);
    press(VK_ESCAPE); press(VK_RETURN);
    CHECK(ti->screen == 0 && ti->pattern == want, "Enter opens pattern %d: %d", want, ti->pattern);
    v->lpVtbl->removed(v); v->lpVtbl->release(v); DestroyWindow(parent);
    stop_inst(in); close_inst(in);
}

// Modules (.mod, .it), Tracker patterns and instruments as files; open, save and export up to the finished files.
static std::vector<uint8_t> test_mod()
{
    std::vector<uint8_t> f(1084 + 2*1024 + 8000, 0);
    auto be = [&](size_t p, int x) { f[p] = (uint8_t)(x >> 8); f[p+1] = (uint8_t)x; };
    memcpy(&f[0], "my: song", 8);
    memcpy(&f[20], "sine", 4); be(42, 4000); f[45] = 64; be(46, 0); be(48, 4000);
    f[950] = 2; f[952] = 0; f[953] = 1; f[954] = 1;      // the list goes on after the end of the song
    memcpy(&f[1080], "M.K.", 4);
    auto cell = [&](int pattern, int row, int ch, int period, int instrument, int effect, int value) {
        size_t p = 1084 + (size_t)pattern*1024 + (size_t)row*16 + (size_t)ch*4;
        be(p, period | (instrument & 0xf0) << 8); f[p+2] = (uint8_t)((instrument & 15) << 4 | effect); f[p+3] = (uint8_t)value;
    };
    cell(0, 0, 0, 428, 1, 12, 32); cell(0, 0, 1, 0, 0, 15, 3); cell(0, 2, 2, 214, 1, 9, 4); cell(0, 3, 2, 428, 0, 3, 100);
    cell(0, 4, 1, 0, 0, 15, 6); cell(0, 8, 3, 0, 0, 13, 0); cell(1, 0, 0, 428, 1, 0, 0);
    for (int i = 0; i < 8000; i++) f[1084 + 2048 + i] = (uint8_t)(int8_t)std::lround(100*std::sin(i*6.283185307/32));
    return f;
}
static std::vector<uint8_t> test_it(bool packed)
{
    std::vector<uint8_t> f(0x400 + 2000, 0);
    auto le = [&](size_t p, uint32_t x, int n) { for (int i = 0; i < n; i++) f[p+i] = (uint8_t)(x >> (8*i)); };
    memcpy(&f[0], "IMPMAn IT", 9);
    le(0x20, 4, 2); le(0x24, 1, 2); le(0x26, 2, 2); le(0x2a, 0x214, 2); f[0x32] = 6; f[0x33] = 140;
    f[0xc0] = 1; f[0xc1] = 254; f[0xc2] = 0; f[0xc3] = 255;
    le(0xc4, 0x100, 4); le(0xc8, 0x200, 4); le(0xcc, 0, 4);      // the second pattern is empty: 64 rows
    memcpy(&f[0x100], "IMPS", 4); f[0x111] = 64; f[0x112] = (uint8_t)(1 | 2 | 0x10 | 0x40 | (packed ? 8 : 0)); f[0x113] = 64; memcpy(&f[0x114], "saw", 3);
    f[0x12e] = 1; le(0x130, 1000, 4); le(0x134, 100, 4); le(0x138, 900, 4); le(0x13c, 22050, 4); le(0x148, 0x400, 4);
    const uint8_t rows[] = {1|128, 7, 60, 1, 32,  20|128, 1, 255, 0,  1|128, 0x31, 72, 0,  1, 60, 5|128, 8, 3, 0, 0};
    le(0x200, sizeof rows, 2); le(0x202, 32, 2); memcpy(&f[0x208], rows, sizeof rows);
    for (int i = 0; i < 1000; i++) le(0x400 + (size_t)i*2, (uint32_t)(i*20), 2);
    return f;
}
// One MIDI file: each track is a list of {quarter, on?, pitch, velocity, channel}, 96 ticks a quarter
struct MidiEv { double at; bool on; int pitch, velocity, channel; };
static std::vector<uint8_t> test_midi(const std::vector<std::vector<MidiEv>> &tracks)
{
    std::vector<uint8_t> f = {77, 84, 104, 100, 0, 0, 0, 6, 0, 1, 0, (uint8_t)tracks.size(), 0, 96};
    for (const auto &t : tracks) {
        std::vector<uint8_t> b = {0, 0xFF, 3, 2, 65, 66};         // a name
        int now = 0, status = 0;
        for (const MidiEv &e : t) {
            const int at = (int)std::lround(e.at*96), d = at-now; now = at;
            if (d > 16383) b.push_back((uint8_t)(d >> 14 | 128));
            if (d > 127) b.push_back((uint8_t)((d >> 7 & 127) | 128));
            b.push_back((uint8_t)(d & 127));
            const int st = 0x90 | e.channel;                      // off = velocity 0, running status
            if (st != status) b.push_back((uint8_t)st);
            status = st;
            b.push_back((uint8_t)e.pitch); b.push_back((uint8_t)(e.on ? e.velocity : 0));
        }
        for (int x : {0, 0xFF, 0x2F, 0}) b.push_back((uint8_t)x);
        for (int x : {77, 84, 114, 107}) f.push_back((uint8_t)x);
        for (int s : {24, 16, 8, 0}) f.push_back((uint8_t)(b.size() >> s));
        f.insert(f.end(), b.begin(), b.end());
    }
    return f;
}

// What a program offers while dragging: paths, or one file with its content only
struct DragData final : IDataObject {
    std::vector<std::pair<FORMATETC, std::vector<uint8_t>>> has;
    void add(UINT format, LONG index, const void *d, size_t n) { has.push_back({{(CLIPFORMAT)format, nullptr, DVASPECT_CONTENT, index, TYMED_HGLOBAL}, std::vector<uint8_t>((const uint8_t *)d, (const uint8_t *)d + n)}); }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **o) override { *o = nullptr; return E_NOINTERFACE; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC *f, STGMEDIUM *m) override
    {
        for (auto &h : has) if (h.first.cfFormat == f->cfFormat && h.first.lindex == f->lindex && (f->tymed & TYMED_HGLOBAL)) {
            *m = {}; m->tymed = TYMED_HGLOBAL; m->hGlobal = GlobalAlloc(GMEM_MOVEABLE, h.second.size());
            memcpy(GlobalLock(m->hGlobal), h.second.data(), h.second.size()); GlobalUnlock(m->hGlobal);
            return S_OK;
        }
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC *, STGMEDIUM *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC *, FORMATETC *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC *, STGMEDIUM *, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC **e) override
    {
        std::vector<FORMATETC> l; for (auto &h : has) l.push_back(h.first);
        return SHCreateStdEnumFmtEtc((UINT)l.size(), l.data(), e);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC *, DWORD, IAdviseSink *, DWORD *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA **) override { return E_NOTIMPL; }
};
static std::vector<uint8_t> drop_files(const std::vector<std::wstring> &paths, POINT at)
{
    std::wstring all;
    for (const std::wstring &p : paths) { all += p; all.push_back(0); }
    all.push_back(0);
    DROPFILES d{}; d.pFiles = sizeof d; d.pt = at; d.fWide = TRUE;
    std::vector<uint8_t> b(sizeof d + all.size()*2);
    memcpy(b.data(), &d, sizeof d); memcpy(b.data() + sizeof d, all.data(), all.size()*2);
    return b;
}

static void midi_notes()
{
    using namespace ptv;
    std::vector<MidiPart> parts; std::string err;
    auto read = [&](const std::vector<std::vector<MidiEv>> &t) { std::vector<uint8_t> f = test_midi(t); return read_midi(f.data(), f.size(), parts, err); };
    CHECK(is_midi_name(L"C:\\a\\B.MID") && is_midi_name(L"x.midi") && !is_midi_name(L"C:\\x.mid\\y.wav") && !is_midi_name(L"mid"), "midi names");
    // starts in bar 5; a long note, a chord, one a quarter step late, two in one step
    CHECK(read({{}, {{16, true, 60, 100, 0}, {17, false, 60, 0, 0}, {18, true, 60, 50, 0}, {18, true, 67, 50, 0}, {18, true, 64, 50, 0}, {18.5, false, 60, 0, 0}, {18.5, false, 67, 0, 0},
                     {18.5, false, 64, 0, 0}, {19.0625, true, 62, 100, 0}, {19.125, true, 63, 100, 0}, {19.25, false, 62, 0, 0}, {19.25, false, 63, 0, 0}}}), "midi: %s", err.c_str());
    CHECK(parts.size() == 1 && parts[0].size() == 6 && parts[0][0].pitch == 60 && parts[0][0].end == 17, "%zu parts", parts.size());
    Project p; p.instrument[3].active = true; p.instrument[3].volume = 60;
    p.pat.track[1].step[5].note = 40; p.pat.track[0].step[5].note = 41;
    p.pat.track[1].step[5].instrument = 3; p.pat.track[1].step[5].fx[0] = {ce::FX_VOLUME, 5};
    MidiReport r = place_midi(parts, p, 1, 7);
    const Step *s = p.pat.track[1].step;
    CHECK(s[0].note == 48 && s[0].instrument == 3 && s[0].volume == -1 && s[0].micromove == -1, "first note %d instrument %d volume %d", s[0].note, s[0].instrument, s[0].volume);
    CHECK(s[4].note == kNoteOff && s[5].note == kNoteEmpty && !s[5].fx[0].type, "note off %d, old step %d", s[4].note, s[5].note);
    CHECK(s[8].note == 55 && s[8].volume == 30 && s[10].note == kNoteOff && r.chords == 2, "chord %d volume %d, %d left out", s[8].note, s[8].volume, r.chords);
    CHECK(s[12].note == 50 && std::lround(ce::micromove_delay(s[12])*48) == 12 && r.close == 1 && s[13].note == kNoteEmpty, "late note %d by %.3f, %d close", s[12].note, ce::micromove_delay(s[12]), r.close);
    CHECK(r.notes == 3 && r.tracks == 1 && !r.length && p.pat.length() == 32 && p.pat.track[0].step[5].note == 41 && p.pat.track[2].step[0].note == kNoteEmpty, "%d notes, %d tracks", r.notes, r.tracks);
    // a MIDI track: channel by the instrument, velocity itself, note off also after short notes
    r = place_midi(parts, p, 9, 18);
    s = p.pat.track[9].step;
    CHECK(s[0].instrument == 50 && s[0].volume == 79 && s[8].volume == 39 && s[13].note == kNoteOff, "midi track: %d volume %d %d, off %d", s[0].instrument, s[0].volume, s[8].volume, s[13].note);
    // two parts, the second by its channel; longer than the pattern; too high; behind step 128
    CHECK(read({{{0, true, 48, 90, 0}, {0, true, 50, 90, 1}, {10, false, 48, 0, 0}, {10, false, 50, 0, 1}, {11, true, 5, 90, 0}, {40, true, 60, 90, 0}}}) && parts.size() == 2, "channels: %zu", parts.size());
    p = Project();
    r = place_midi(parts, p, 6, 0);
    CHECK(r.tracks == 2 && r.length == 48 && p.pat.length() == 48 && p.pat.track[15].length == 47 && p.pat.track[6].step[0].note == 36 && p.pat.track[7].step[0].note == 38, "%d tracks, %d steps", r.tracks, r.length);
    CHECK(p.pat.track[6].step[40].note == kNoteOff && r.range == 1 && r.late == 1, "range %d late %d", r.range, r.late);
    p.trackCount = 8;
    CHECK(place_midi(parts, p, 7, 0).missing == 1, "no track left");
    // damaged files: never beyond the end
    std::vector<uint8_t> f = test_midi({{{0, true, 60, 90, 0}, {1, false, 60, 0, 0}, {2, true, 61, 90, 0}, {300, false, 61, 0, 0}}});
    for (size_t n = 0; n < f.size(); ++n) { std::vector<uint8_t> cut(f.begin(), f.begin() + (std::ptrdiff_t)n); std::vector<MidiPart> x; read_midi(cut.data(), cut.size(), x, err); }
    uint32_t random = 1;
    for (int i = 0; i < 20000; ++i) {
        std::vector<uint8_t> bad = f; std::vector<MidiPart> x;
        for (int k = 0; k < 3; ++k) { random = random*1664525u + 1013904223u; bad[14 + (random >> 8)%(bad.size()-14)] = (uint8_t)(random >> 24); }
        if (read_midi(bad.data(), bad.size(), x, err)) { Project q; place_midi(x, q, 0, 0); for (const Track &t : q.pat.track) if (t.length >= kMaxSteps) CHECK(false, "length %d", t.length); }
    }
    f[12] = 0xE7;
    CHECK(!read_midi(f.data(), f.size(), parts, err) && strstr(err.c_str(), "SMPTE") && !read_midi(f.data(), 3, parts, err), "smpte: %s", err.c_str());
}

static void grp_import()
{
    midi_notes();
    using namespace ptv;
    namespace fs = std::filesystem;
    const std::wstring dir = from_utf8(g_out) + L"\\import_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(GetTickCount());
    fs::create_directories(dir);
    auto put = [&](const wchar_t *name, const std::vector<uint8_t> &b) { std::ofstream(fs::path(dir) / name, std::ios::binary).write((const char *)b.data(), (std::streamsize)b.size()); return dir + L"\\" + name; };
    auto wav = [&](int slot) { return dir + L"\\s" + std::to_wstring(slot) + L".wav"; };
    std::string err;
    CHECK(tracker_name("\xc3\x9c" "ber/Na:me. ") == "Ueber_Na_me" && tracker_name(std::string(50, 'x')).size() == 32 && tracker_name(" ..") == "Project", "names '%s'", tracker_name("\xc3\x9c" "ber/Na:me. ").c_str());
    CHECK(is_module_name(L"C:\\a\\MOD.intro") && is_module_name(L"x.MOD") && is_module_name(L"x.It") && !is_module_name(L"C:\\mod.d\\x.wav"), "module names");
    {
        Project p; ModuleReport rep;
        CHECK(import_module(test_mod(), "file", wav, p, rep, err), "mod: %s", err.c_str());
        const Pattern &a = p.patterns[1];
        CHECK(p.name == "my_ song" && p.song == std::vector<uint8_t>({1, 2}) && p.patterns.size() == 2 && rep.samples == 1 && rep.channels == 4 && rep.lost.empty(), "mod '%s': %zu patterns, %d samples", p.name.c_str(), p.patterns.size(), rep.samples);
        CHECK(a.length() == 9 && p.patterns[2].length() == 64, "a break ends the pattern: %d", a.length());
        CHECK(a.track[0].step[0].note == 31 && a.track[0].step[0].instrument == 0 && a.track[0].step[0].fx[0].type == ce::FX_VOLUME && a.track[2].step[3].note == 31, "notes %d %d", a.track[0].step[0].note, a.track[2].step[3].note);
        CHECK(a.track[2].step[2].note == 43 && a.track[2].step[2].fx[0].type == ce::FX_POSITION && a.track[2].step[2].fx[0].value == 13, "offset %d", a.track[2].step[2].fx[0].value);
        CHECK(a.track[2].step[3].fx[0].type == ce::FX_GLIDE && a.track[2].step[3].fx[0].value == 36, "glide %d", a.track[2].step[3].fx[0].value);
        CHECK(p.tempo == 250 && a.track[1].step[4].fx[1].type == ce::FX_TEMPO && a.track[1].step[4].fx[1].value == 63 && a.track[0].step[0].fx[1].value == 125, "tempo %.1f, then %d, again %d", p.tempo, a.track[1].step[4].fx[1].value*2, a.track[0].step[0].fx[1].value*2);
        CHECK(p.instrument[0].play_mode == 1 && p.instrument[0].volume == 50 && p.instrument[0].sample == "sine" && !p.instrument[1].active, "instrument '%s' mode %d", p.instrument[0].sample.c_str(), p.instrument[0].play_mode);
        // the sine of 100/128 comes in at a third, so that a full track is at 80 % of the meter
        std::vector<float> sound;
        float top = 0;
        CHECK(load_sample_audio(p, 0, sound), "module sample");
        for (float x : sound) top = std::max(top, std::abs(x));
        CHECK(std::abs(top - 100/128.0f/3) < 0.002f && p.mix[0].volume == 80, "level of a module sample %.3f", top);
        // the pitch: C-2 of the Amiga plays 8287 samples a second, so this sine has 259 Hz
        p.song = {2}; p.tempo = 125;
        fs::create_directories(dir + L"\\pitch");
        CHECK(export_stems(dir + L"\\pitch", p, err), "stems: %s", err.c_str());
        std::vector<uint8_t> w = file_bytes(dir + L"\\pitch\\track_01.wav");
        int turns = 0, last = 0;
        for (size_t i = 44; i + 1 < w.size() && i < 44 + 4*22050; i += 4) { int x = (int16_t)(w[i] | w[i+1] << 8); if (last < 0 && x >= 0) turns++; last = x; }
        CHECK(std::abs(turns*2 - 259) <= 3, "pitch %d Hz", turns*2);
        Project keep = p;
        std::vector<uint8_t> bad = test_mod(); bad.resize(1500);
        CHECK(!import_module(bad, "x", wav, p, rep, err) && !err.empty() && !import_module({}, "x", wav, p, rep, err) && p.name == keep.name, "broken mod taken");
        bad = test_mod(); bad.resize(5000); memcpy(&bad[1080], "10CH", 4);
        CHECK(!import_module(bad, "x", wav, p, rep, err), "too short for 10 channels");
        memcpy(&bad[0], "MMD1", 4);
        CHECK(!import_module(bad, "x", wav, p, rep, err) && err.find("OctaMED") != std::string::npos, "MED: %s", err.c_str());
        bad = test_mod(); bad.resize(bad.size()-100);
        CHECK(import_module(bad, "x", wav, p, rep, err) && rep.lost.size() == 1, "a cut file: %zu", rep.lost.size());
        for (size_t n = 0; n < 3000; n += 7) { std::vector<uint8_t> cut = test_mod(); cut.resize(n); import_module(cut, "x", wav, p, rep, err); cut = test_it(false); cut.resize(std::min(cut.size(), n)); import_module(cut, "x", wav, p, rep, err); }
    }
    {
        Project p; ModuleReport rep;
        CHECK(import_module(test_it(false), "file", wav, p, rep, err), "it: %s", err.c_str());
        const Pattern &a = p.patterns[1];
        CHECK(p.name == "An IT" && p.song == std::vector<uint8_t>({2, 1}) && p.tempo == 140 && p.patterns[2].length() == 64 && rep.channels == 2, "it '%s' %.0f, %d channels", p.name.c_str(), p.tempo, rep.channels);
        CHECK(a.track[0].step[0].note == 48 && a.track[0].step[0].fx[0].type == ce::FX_VOLUME && a.track[1].step[0].note == kNoteOff && a.track[0].step[1].note == 60 && a.track[0].step[2].note == 48 && a.length() == 3,
              "it notes %d %d %d %d, %d rows", a.track[0].step[0].note, a.track[1].step[0].note, a.track[0].step[1].note, a.track[0].step[2].note, a.length());
        CHECK(p.instrument[0].play_mode == 3 && p.instrument[0].loop1 == 6554 && p.instrument[0].loop2 == 58982 && p.instrument[0].fine_tune == 0, "it loop %d-%d", p.instrument[0].loop1, p.instrument[0].loop2);
        CHECK(import_module(test_it(true), "file", wav, p, rep, err) && rep.samples == 0 && rep.lost.size() == 1, "compressed samples are named");
    }

    // ---- the same in the editor ----
    Inst in = open_inst();
    start_inst(in);
    Steinberg_IPlugView *v = in.ctrl->lpVtbl->createView(in.ctrl, "editor");
    HWND parent = CreateWindowExW(0, L"STATIC", L"host", WS_POPUP, 0, 0, 1600, 900, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    CHECK(v->lpVtbl->attached(v, parent, "HWND") == OK, "import editor");
    HWND child = GetWindow(parent, GW_CHILD);
    PtvstTestInfo *ti = g_info();
    auto paint = [&]() { pixel_at(child, 1520, 820, 0, 0); };
    auto project = [&]() { Stream o = make_stream(); in.comp->lpVtbl->getState(in.comp, IBS(o)); Project p; EditorPrefs e; load_state(p, e, o.d.data(), o.d.size()); return p; };
    auto from_sub = [&](const char *sub, int entries, const char *entry, const std::wstring &path) {
        wcsncpy(ti->open_dir, path.c_str(), 259);
        click_rect(child, ti->mbar[0]); paint();
        int e = menu_entry(ti, sub);
        CHECK(e >= 0, "%s submenu", sub);
        if (e < 0) return;
        click_rect(child, ti->menu_item[e]); paint();
        CHECK(ti->sub_count == entries && ti->sub_item[0][0] >= ti->menu_item[e][2] - 8 && ti->sub_item[entries-1][3] <= 820, "%s: %d entries at %d", sub, ti->sub_count, ti->sub_item[0][0]);
        for (int i = 0; i < ti->sub_count; i++) if (!strcmp(ti->sub_item_text[i], entry)) { click_rect(child, ti->sub_item[i]); paint(); CHECK(ti->menu_open == -1, "menu stays open"); return; }
        CHECK(false, "no entry %s", entry);
    };
    auto import = [&](const char *entry, const std::wstring &path) { from_sub("Import", 5, entry, path); };
    auto export_as = [&](const char *entry, const std::wstring &path) { from_sub("Export", 4, entry, path); };
    auto choose = [&](const char *entry, const std::wstring &path) {
        wcsncpy(ti->open_dir, path.c_str(), 259);
        click_rect(child, ti->mbar[0]); paint();
        int e = menu_entry(ti, entry);
        CHECK(e >= 0 && (ti->menu_item_flags[e] & 1), "entry %s", entry);
        if (e >= 0) click_rect(child, ti->menu_item[e]);
        paint();
    };
    paint();
    click_rect(child, ti->mbar[2]); paint();
    CHECK(menu_entry(ti, "Song mode") == menu_entry(ti, "Project Config") + 1, "Song mode below Project Config");
    save_bmp(child, 1520, 820, "import_view_menu.bmp");
    key(child, VK_ESCAPE);
    click_rect(child, ti->mbar[0]); paint();
    { int e = menu_entry(ti, "Import"); SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(ti->menu_item[e][0]+20, (ti->menu_item[e][1]+ti->menu_item[e][3])/2)); paint(); }
    CHECK(ti->sub_count == 5, "Import opens under the mouse: %d", ti->sub_count);
    save_bmp(child, 1520, 820, "import_menu.bmp");
    { int e = menu_entry(ti, "Export"); SendMessageW(child, WM_MOUSEMOVE, 0, MAKELPARAM(ti->menu_item[e][0]+20, (ti->menu_item[e][1]+ti->menu_item[e][3])/2)); paint(); }
    CHECK(ti->sub_count == 4 && !strcmp(ti->sub_item_text[0], "Project...") && !strcmp(ti->sub_item_text[1], "Instruments..."), "moving on to Export: %d", ti->sub_count);
    save_bmp(child, 1520, 820, "export_menu.bmp");
    key(child, VK_ESCAPE); key(child, VK_ESCAPE); paint();
    export_as("Samples...", dir);
    CHECK(strstr(ti->notice, "no samples") && !fs::exists(dir + L"\\New project samples"), "empty export: '%s'", ti->notice);

    const std::wstring mod = put(L"tune.mod", test_mod());
    choose("Open project...", mod);
    { Project p = project(); CHECK(p.name == "my_ song" && p.instrument[0].active && strstr(ti->notice, "Imported"), "opened a module: '%s'", ti->notice); }
    save_bmp(child, 1520, 820, "import_mod.bmp");
    {   // the master meter shows what is playing, and falls back when it stops
        const int *r = ti->master_rect;
        CHECK(r[2]-r[0] > 80 && r[2] < 1520 && r[1] >= 0 && r[3]-r[1] >= 10 && ti->master_level[0] == 0, "meter %d,%d-%d,%d level %d", r[0], r[1], r[2], r[3], ti->master_level[0]);
        Proc p; double ppq = 0;
        SendMessageW(child, WM_TIMER, 1, 0);          // hands the project to the engine
        for (int i = 0; i < 30; i++) { run_block(in, p, 512, true, ppq, 120, false); ppq += 512/48000.0*2; }
        SendMessageW(child, WM_TIMER, 1, 0); paint();
        const int loud = ti->master_level[0], right = ti->master_level[1];
        CHECK(loud > 30 && right > 30, "meter while playing: %d %d", loud, right);
        save_bmp(child, 1520, 820, "import_master.bmp");
        run_block(in, p, 512, false, ppq, 120, false);
        for (int i = 0; i < 80; i++) SendMessageW(child, WM_TIMER, 1, 0);
        paint();
        CHECK(ti->master_level[0] == 0 && ti->master_level[1] == 0, "meter at rest: %d %d", ti->master_level[0], ti->master_level[1]);
    }
    const std::wstring own = dir + L"\\saved";
    fs::create_directories(own);                     // an empty folder is fine
    wcsncpy(ti->save_path, (own + L".mt").c_str(), 259);
    choose("Save", L"");
    Project q; LoadReport rep;
    CHECK(load_project_folder(own, q, rep, err) && q.instrument[0].active && q.instrument[0].play_mode == 1 && q.patterns[1].track[0].step[0].note == 31 && strstr(ti->notice, "Saved: "), "saved: '%s' %s", ti->notice, err.c_str());
    CHECK(fs::exists(own + L"\\samples\\instr01.wav"), "sample saved");
    CHECK(!fs::exists(own + L".mt") && fs::exists(own + L"\\project.mt") && q.name == "saved" && q.mix[0].volume == project().mix[0].volume, "saved.mt: name '%s'", q.name.c_str());
    {   // mixer values: kept in the project, volume and mute also where the Tracker has them
        Project m = q; m.mix[2] = {63, 20, true, false}; m.mix[7] = {100, 50, false, true}; m.mix[9] = {80, 50, true, false}; m.mix[4].volume = 0;
        const std::wstring to = dir + L"\\mixer";
        CHECK(save_project_folder(to, m, err) && load_project_folder(to, m, rep, err), "mixer project: %s", err.c_str());
        CHECK(m.mix[2].volume == 63 && m.mix[2].pan == 20 && m.mix[2].mute && m.mix[7].volume == 100 && m.mix[7].solo && m.mix[9].mute && !m.mix[4].volume && m.mix[1].volume == 80, "mixer in the project");
        std::vector<uint8_t> mt = file_bytes(to + L"\\project.mt");
        CHECK(mt[272+960+2] == 63 && mt[272+28+2] == 1 && mt[272+960+1] == 80 && mt[272+28+1] == 0, "volumes in project.mt: %d %d", mt[1234], mt[1233]);
        for (int t = 0; t < 8; t++) mt[272+960+t] = 100;             // as PTVST wrote it before 0.24
        write_bytes(to + L"\\project.mt", mt);
        write_bytes(to + L"\\.ptvst-project", {'P', 'T', 'V', 'S'});
        CHECK(load_project_folder(to, m, rep, err) && m.mix[0].volume == 86 && m.mix[9].volume == 86, "older project: %d", m.mix[0].volume);
        for (int version = 5; version <= 17; version += 3) {         // written in the scale of an older file, read back the same
            for (int want : {0, 45, 72, 86, 100}) {
                int best = 0;
                for (int x = 1; x <= 100; x++) if (std::abs((int)ce::mixer_volume(version, (uint8_t)x)-want) < std::abs((int)ce::mixer_volume(version, (uint8_t)best)-want)) best = x;
                CHECK(std::abs((int)ce::mixer_volume(version, (uint8_t)best)-want) <= (version <= 6 ? 14 : 1), "version %d volume %d", version, want);
            }
        }
        CHECK(ce::mixer_volume(1, 7) == 86 && ce::mixer_volume(6, 100) == 86 && ce::mixer_volume(7, 86) == 86 && ce::mixer_volume(12, 77) == 77, "0 dB of old files: %d %d", ce::mixer_volume(1, 7), ce::mixer_volume(6, 100));
    }
    fs::create_directories(dir + L"\\full"); put(L"full\\other.txt", {1});
    wcsncpy(ti->save_path, (dir + L"\\full.mt").c_str(), 259);        // a folder with other files
    choose("Save as...", L"");
    CHECK(strstr(ti->notice, "Not saved") && project().folder == to_utf8(own), "save over something else: '%s'", ti->notice);
    wcsncpy(ti->save_path, (own + L"\\project.mt").c_str(), 259);     // its own file again
    choose("Save as...", L"");
    CHECK(strstr(ti->notice, "Saved: ") && project().folder == to_utf8(own) && project().name == "saved" && !fs::exists(own + L"\\project"), "saved over itself: '%s'", ti->notice);
    wcsncpy(ti->save_path, (dir + L"\\Gr\u00f6\u00dfe.MT").c_str(), 259);
    export_as("Project...", L"");
    CHECK(fs::exists(dir + L"\\Groesse\\project.mt") && project().folder == to_utf8(own), "exported: '%s'", ti->notice);
    for (int i = 0; i < 2; i++) { export_as("Samples...", dir); export_as("Stems...", dir); }
    CHECK(fs::exists(dir + L"\\saved samples\\instr01.wav") && fs::exists(dir + L"\\saved samples 2\\instr01.wav") && fs::exists(dir + L"\\saved stems\\track_01.wav") &&
          fs::exists(dir + L"\\saved stems 2\\track_08.wav"), "audio exports: '%s'", ti->notice);

    export_as("Instruments...", dir);
    CHECK(fs::exists(dir + L"\\saved instruments"), "instruments: '%s'", ti->notice);
    {   // what was exported comes back the same
        std::wstring one;
        for (auto &f : fs::directory_iterator(dir + L"\\saved instruments")) one = f.path().wstring();
        Project a = project(), b; b.instrument[0] = a.instrument[0]; b.instrument[0].source_path = to_utf8(one);
        std::vector<float> x, y;
        CHECK(one.size() > 4 && one.substr(one.size()-4) == L".pti" && load_sample_audio(a, 0, x) && load_sample_audio(b, 0, y) && x == y && !x.empty(), "exported instrument '%s'", to_utf8(one).c_str());
    }
    {   // TRACK > Song mixdown
        click_rect(child, ti->mbar[3]); paint();
        wcsncpy(ti->save_path, (dir + L"\\song.wav").c_str(), 259);
        int e = menu_entry(ti, "Song mixdown...");
        if (e >= 0) click_rect(child, ti->menu_item[e]);
        paint();
        CHECK(e >= 0 && file_bytes(dir + L"\\song.wav").size() > 1000 && !fs::exists(dir + L"\\song.wav.part") && strstr(ti->notice, "Mixdown"), "mixdown: '%s'", ti->notice);
        save_bmp(child, 1520, 820, "mixdown.bmp");
    }

    {   // MIDI files dragged onto a track
        const Project before = project();
        const std::vector<uint8_t> bytes = test_midi({{{0, true, 60, 100, 0}, {1, false, 60, 0, 0}, {2, true, 64, 100, 0}, {3, false, 64, 0, 0}}});
        const std::wstring mid = put(L"riff.mid", bytes);
        auto spot = [&](int track) { return POINT{ti->num_w + (track - ti->first_track)*ti->track_w + ti->track_w/2, ti->grid_top + ti->row_h*3}; };
        auto check = [&](int track, const char *how) {
            paint();
            const Project p = project(); const Step *s = p.pat.track[track].step;
            CHECK(s[0].note == 48 && s[4].note == kNoteOff && s[8].note == 52 && ti->cursor_track == track && ti->drop_track == -1, "%s: %d %d %d, cursor %d, '%s'", how, s[0].note, s[4].note, s[8].note, ti->cursor_track, ti->notice);
            SendMessageW(child, WM_COMMAND, 0, 0);
        };
        paint();
        CHECK(ti->screen == 0 && ti->vis_tracks > 4, "pattern shown: %d, %d tracks", ti->screen, ti->vis_tracks);
        auto old_drop = [&](POINT at) {
            const std::vector<uint8_t> d = drop_files({mid}, at);
            HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, d.size()); memcpy(GlobalLock(h), d.data(), d.size()); GlobalUnlock(h);
            SendMessageW(child, WM_DROPFILES, (WPARAM)h, 0);
        };
        old_drop(spot(2)); check(2, "WM_DROPFILES");
        old_drop({2, ti->grid_top + 5});
        CHECK(strstr(ti->notice, "on a track"), "beside the tracks: '%s'", ti->notice);
        auto *target = (IDropTarget *)GetPropW(child, L"OleDropTargetInterface");
        CHECK(target != nullptr, "no drop target");
        auto ole_drop = [&](DragData &data, POINT at, bool shot) {
            ClientToScreen(child, &at);
            DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            target->DragEnter(&data, 0, {at.x, at.y}, &effect);
            paint();
            const int shown = ti->drop_track;
            if (shot) save_bmp(child, 1520, 820, "midi_drag.bmp");
            const DWORD over = effect; effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;
            if (over) target->Drop(&data, 0, {at.x, at.y}, &effect); else target->DragLeave();
            return std::make_pair(over, shown);
        };
        if (target) {
            DragData paths; auto d = drop_files({mid}, {}); paths.add(CF_HDROP, -1, d.data(), d.size());
            auto got = ole_drop(paths, spot(3), true);
            CHECK(got.first == DROPEFFECT_COPY && got.second == 3, "drag: effect %lu, track %d", got.first, got.second);
            check(3, "path");
            save_bmp(child, 1520, 820, "midi_dropped.bmp");
            got = ole_drop(paths, {2, ti->grid_top + 5}, false);
            CHECK(got.first == 0 && got.second == -1, "beside: effect %lu", got.first);
            DragData content; FILEGROUPDESCRIPTORW g{}; g.cItems = 1; wcscpy(g.fgd[0].cFileName, L"clip.mid");
            content.add(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW), -1, &g, sizeof g);
            content.add(RegisterClipboardFormatW(CFSTR_FILECONTENTS), 0, bytes.data(), bytes.size());
            ole_drop(content, spot(1), false); check(1, "content");
            DragData own_format; own_format.add(RegisterClipboardFormatW(L"PTVST test MIDI"), -1, bytes.data(), bytes.size());
            ole_drop(own_format, spot(4), false); check(4, "other format");
            DragData nothing; nothing.add(CF_UNICODETEXT, -1, L"x", 4);
            CHECK(ole_drop(nothing, spot(4), false).first == 0, "text taken");
            // anything else goes on as before, after the drop
            DragData other; d = drop_files({put(L"y.txt", {1})}, {}); other.add(CF_HDROP, -1, d.data(), d.size());
            ole_drop(other, spot(1), false);
            MSG m; while (PeekMessageW(&m, child, WM_APP, WM_APP + 100, PM_REMOVE)) DispatchMessageW(&m);
            CHECK(strstr(ti->notice, "Not imported"), "other file: '%s'", ti->notice);
        }
        const int undos = target ? 4 : 1;
        for (int i = 0; i < undos; ++i) {
            click_rect(child, ti->mbar[1]); paint();
            const int e = menu_entry(ti, "Undo");
            if (e >= 0) click_rect(child, ti->menu_item[e]);
            paint();
        }
        CHECK(project_image(project()) == project_image(before), "undo brings the pattern back");
    }
    import("Pattern...", own + L"\\patterns\\pattern_01.mtp");
    { Project p = project(); CHECK(p.pattern == 3 && p.pat.track[0].step[0].note == 31 && p.pat.length() == 9 && p.patterns.size() == 3, "pattern file: %d, '%s'", p.pattern, ti->notice); }
    import("Instrument...", own + L"\\instruments\\instrument_01.mti");
    { Project p = project(); CHECK(p.instrument[1].active && p.instrument[1].play_mode == 1 && p.instrument[1].source_path.size() > 4, "instrument file: '%s'", ti->notice); }
    import("All files...", put(L"x.txt", {1, 2}));
    CHECK(strstr(ti->notice, "Not imported"), "unknown file: '%s'", ti->notice);
    save_bmp(child, 1520, 820, "import_failed.bmp");
    int asked = ti->asked, opened = ti->opened;
    ti->ask_answer = IDCANCEL;
    import("Module...", mod);
    CHECK(ti->asked == asked+1 && ti->opened == opened && project().pattern == 3, "a module asks before it replaces the project");
    ti->ask_answer = IDNO;
    choose("Open project...", own + L"\\project.mt");
    { Project p = project(); CHECK(ti->opened == opened+1 && p.folder == to_utf8(own) && p.patterns.size() == 2, "project.mt opened: '%s'", ti->notice); }
    import("Module...", put(L"mod.it's", test_mod()));
    CHECK(project().name == "my_ song", "Amiga file name");
    choose("Open project...", put(L"x.it", test_it(false)));
    CHECK(project().name == "An IT", "IT file: '%s'", ti->notice);
    {   // another project stops the playback started in the window, the same one again (Reload) does not
        Proc p;
        auto blocks = [&](int n) { for (int i = 0; i < n; i++) run_block(in, p, 512, false, 0, 120, false); SendMessageW(child, WM_TIMER, 1, 0); paint(); };
        auto space = [&]() { key(child, VK_SPACE); SendMessageW(child, WM_KEYUP, VK_SPACE, 0); };
        auto play = [&]() { if (!ti->last_playing) space(); blocks(60); CHECK(ti->last_playing == 1 && ti->last_row > 0, "plays: %d, row %d", ti->last_playing, ti->last_row); };
        auto stopped = [&](const char *what) { blocks(2); CHECK(ti->last_playing == 0 && ti->cursor_row == 0, "%s: playing %d, cursor %d", what, ti->last_playing, ti->cursor_row); };
        key(child, VK_HOME);
        play(); choose("New project", L""); stopped("new project");
        play(); choose("Open project...", mod); stopped("module opened");
        CHECK(project().mix[0].volume == 80 && project().mix[7].volume == 80, "mixer after an import: %d", project().mix[0].volume);
        play(); choose("Open project...", own + L"\\project.mt"); stopped("project opened");
        play(); choose("Reload project", L""); blocks(2);
        CHECK(ti->last_playing == 1, "reload goes on playing");
        space(); blocks(2);
        CHECK(ti->last_playing == 0 && ti->cursor_row > 0, "a normal stop keeps the step: %d", ti->cursor_row);
        auto tracker_play = [&]() { ti->tracker_button = 24; SendMessageW(child, WM_TIMER, 1, 0); blocks(2); return ti->last_playing; };
        CHECK(tracker_play() == 1 && tracker_play() == 0, "Play on the Tracker starts and stops: %d", ti->last_playing);
    }
    ti->ask_answer = 0; ti->open_dir[0] = 0;
    v->lpVtbl->removed(v); v->lpVtbl->release(v); DestroyWindow(parent);
    stop_inst(in); close_inst(in);
}
int main(int argc, char **argv)
{
    if (argc < 3) {
        printf("usage: host_test <PTVST.vst3 binary> <out folder> [groups]\n");
        return 2;
    }
    g_out = argv[2];
    std::string only = argc > 3 ? std::string(",") + argv[3] + "," : "";
    g_lib = LoadLibraryA(argv[1]);
    if (!g_lib) {
        printf("cannot load %s (error %lu)\n", argv[1], GetLastError());
        return 1;
    }
    auto init = (bool (*)())(void *)GetProcAddress(g_lib, "InitDll");
    auto exitdll = (bool (*)())(void *)GetProcAddress(g_lib, "ExitDll");
    auto gpf = (void *(*)())(void *)GetProcAddress(g_lib, "GetPluginFactory");
    g_info = (PtvstTestInfo * (*)())(void *) GetProcAddress(g_lib, "ptvst_test_info");
    if (!init || !exitdll || !gpf || !g_info) {
        printf("exports missing\n");
        return 1;
    }
    CHECK(init(), "InitDll");
    g_info()->no_dialogs = 1;   // never a dialog or Explorer window: a test would wait for it forever
    g_fac = (Steinberg_IPluginFactory *)gpf();
    if (!g_fac) {
        printf("no factory\n");
        return 1;
    }
    Steinberg_PClassInfo ci{};
    g_fac->lpVtbl->getClassInfo(g_fac, 0, &ci);
    memcpy(g_cid, ci.cid, 16);

    struct { const char *name; void (*fn)(); } groups[] = {
        {"factory", grp_factory}, {"process", grp_process}, {"audio", grp_audio}, {"state", grp_state}, {"editor", grp_editor},
        {"files", grp_files}, {"project", grp_project}, {"menu", grp_menu}, {"tools", grp_tools}, {"engine", grp_engine}, {"sample", grp_sample}, {"asio", grp_asio}, {"midi", grp_midi}, {"song", grp_song}, {"import", grp_import}, {"screens", grp_screens}, {"link", grp_link}, {"hardware", grp_hardware},
        {"lifetime", grp_lifetime}};
    for (auto &g : groups) {
        if (!only.empty() && only.find(std::string(",") + g.name + ",") == std::string::npos) continue;
        int before = g_checks;
        g_group_fail = 0;
        g.fn();
        printf("%-10s %3d checks, %s\n", g.name, g_checks - before, g_group_fail ? "FAILED" : "ok");
    }
    CHECK(g_info()->plugins_alive == 0, "plugins alive at the end: %d", g_info()->plugins_alive);
    CHECK(exitdll(), "ExitDll");
    FreeLibrary(g_lib);
    if (g_fail) printf("%d checks, %d FAILED\n", g_checks, g_fail);
    else printf("%d checks, all ok\n", g_checks);
    return g_fail ? 1 : 0;
}
