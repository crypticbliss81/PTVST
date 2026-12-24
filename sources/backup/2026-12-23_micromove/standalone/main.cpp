// Standalone Windows host for the shared PTVST editor and audio engine.
#include "audio_io.h"
#include "../src/editor.h"
#include "../src/settings.h"
#include "../src/transport.h"
#include "../src/midi_clock.h"
#include "../src/testhook.h"
#include "../src/tracker_link.h"
#include "../src/log.h"
#include "../src/version.h"
#include "../src/sample_edit.h"
#include "../src/project_io.h"
#include "../third_party/vst3/vst3_c_api.h"

#include <windows.h>
#include <objbase.h>
#include <mmsystem.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace ptv {
static PtvstTestInfo info{};
PtvstTestInfo &test_info() { return info; }
}

namespace {
using namespace ptv;
// EDIT > Preferences > Audio: lists, and the ids of their entries (+ index)
enum { kSubDriver = 1, kSubOutput, kSubBuffer, kSubMidi, kSubMidiIn };
enum { kDriver = 100, kOutput = 200, kBuffer = 400, kMidi = 500, kMidiIn = 550, kAsioDriver = 600, kPanel = 700, kFollow = 701 };
constexpr UINT kAudioEvent = WM_APP + 1, kOpenAudio = WM_APP + 2, kChoice = WM_APP + 3, kMidiNote = WM_APP + 4;
constexpr int kReopenTimer = 5;
constexpr int kBufferSizes[] = {0, 64, 128, 256, 512, 1024, 2048};   // 0 = chosen by the driver
struct App {
    Instance inst;
    HWND window = nullptr, container = nullptr;
    std::string status;                     // audio format or what went wrong
    bool status_bad = false;
    Steinberg_IPlugView *view = nullptr;
    HMIDIOUT midi_out = nullptr;
    audio_io::Backend backend = audio_io::Wasapi;
    std::wstring device;                    // audio_io device id, empty = Windows default
    std::vector<audio_io::Device> listed;   // what the output list shows
    std::vector<audio_io::Device> asio;     // installed ASIO drivers
    std::vector<std::wstring> midis;        // MIDI outputs, index = winmm id
    std::wstring midi_name;
    // MIDI input. The name stays chosen while the device is unplugged.
    HMIDIIN midi_in = nullptr;
    std::wstring midi_in_name;
    std::vector<std::wstring> midi_ins;     // index = winmm id
    std::string midi_error;
    std::atomic<bool> follow{false};        // clock and start/stop from the MIDI input
    struct MidiEvent { DWORD msg; double time; };
    std::array<MidiEvent, 1024> midi_events{};           // winmm thread writes, audio thread reads
    std::atomic<unsigned> midi_write{0}, midi_read{0};
    MidiClock clock;                        // audio thread
    std::atomic<double> clock_bpm{0};       // measured tempo, 0 = no clock
    int frames = 0;
    int midi_id = -1;
    uint64_t seen_frames = 0;
    int stalled = 0, retries = 0;
    bool smoke = false, audio_ok = false, smoke_ok = false, menu_ok = false;
} app;
void owner_ref(void *) {}

bool send_midi(void *ctx, int, int channel, int note, bool on, float velocity, int)
{
    auto *a = static_cast<App *>(ctx);
    if (!a->midi_out) return false;
    int v = std::clamp((int)std::round(velocity*127), 0, 127);
    DWORD msg = (DWORD)((on ? 0x90 : 0x80) | (channel & 15)) |
                ((DWORD)note << 8) | ((DWORD)v << 16);
    return midiOutShortMsg(a->midi_out, msg) == MMSYSERR_NOERROR;
}

// ---- MIDI input ----
double seconds()
{
    static const double period = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1.0/(double)f.QuadPart; }();
    LARGE_INTEGER t; QueryPerformanceCounter(&t);
    return (double)t.QuadPart*period;
}
void midi_received(DWORD msg)               // winmm thread
{
    int kind = msg & 0xf0;
    if (kind == 0xf0 && msg != 0xf8 && msg != 0xfa && msg != 0xfb && msg != 0xfc) return;   // active sensing and others
    unsigned w = app.midi_write.load(std::memory_order_relaxed), next = (w+1) % app.midi_events.size();
    if (next != app.midi_read.load(std::memory_order_acquire)) {
        app.midi_events[w] = {msg, seconds()};
        app.midi_write.store(next, std::memory_order_release);
    }
    if (kind == 0x90 && (msg >> 16 & 127)) PostMessageW(app.window, kMidiNote, msg >> 8 & 127, 0);   // for record mode
}
void CALLBACK midi_in_proc(HMIDIIN, UINT msg, DWORD_PTR, DWORD_PTR data, DWORD_PTR)
{
    if (msg == MIM_DATA) midi_received((DWORD)data & 0xffffff);
}

// ---- audio thread ----
void play_midi()                            // before begin_transport: notes, clock, start and stop
{
    Instance &inst = app.inst;
    double now = seconds();
    bool follow = app.follow.load();
    if (!inst.local_play.load()) app.clock.stop();      // stopped in the window
    unsigned r = app.midi_read.load(std::memory_order_relaxed);
    for (; r != app.midi_write.load(std::memory_order_acquire); r = (r+1) % app.midi_events.size()) {
        App::MidiEvent e = app.midi_events[r];
        int kind = e.msg & 0xf0, pitch = e.msg >> 8 & 127, value = e.msg >> 16 & 127;
        bool late = now-e.time > 0.5;                   // from before the audio device ran
        if (kind == 0x80 || kind == 0x90) {
            bool on = kind == 0x90 && value;
            if (on && late) continue;
            inst.play_midi(pitch, on, 8192+(int)(e.msg & 15)*128+pitch, inst.sample_rate, (float)value/127, inst.local_play.load());
        } else if (kind == 0xb0 && (pitch == 120 || pitch == 123)) inst.audio.key(0, 0, false, -1, inst.sample_rate);
        else if (!follow || late) continue;
        else if (e.msg == 0xfa || e.msg == 0xfb) {      // start, continue
            long long step = e.msg == 0xfa ? 0 : (long long)std::floor(inst.local_ppq*4 + 1e-9);
            inst.local_start_step = step;
            inst.local_start_serial++;
            inst.local_ppq = (double)step/4;
            inst.local_play = true;
            app.clock.start(inst.local_ppq);
        } else if (e.msg == 0xfc) { inst.local_play = false; app.clock.stop(); }
        else if (e.msg == 0xf8) app.clock.clock(e.time, now, inst.local_ppq);
    }
    app.midi_read.store(r, std::memory_order_release);
    inst.sync_tempo = follow ? app.clock.tempo(now) : 0;
    app.clock_bpm = follow ? app.clock.bpm(now) : 0;
}
void audio_prepare(double rate)             // window or worker thread, before the first render call
{
    app.inst.sample_rate = rate;
    app.inst.audio.prepare(rate);
}
void audio_render(float *out, int frames)
{
    Instance &inst = app.inst;
    float left[256], right[256];
    while (frames > 0) {
        int n = std::min(frames, 256);
        inst.audio.begin();
        Instance::KeyEvent key;
        bool panic = inst.key_panic.exchange(false);
        if (panic) inst.audio.key(0, 0, false, -1, inst.sample_rate);
        Instance::KeyEvent pads[16];
        int pad_count = 0;
        while (inst.pop_key(key)) {
            if (key.pad >= 0 && pad_count < 16) pads[pad_count++] = key;
            if (!panic) inst.play_key(key, inst.sample_rate);
        }
        play_midi();
        AudioTime time = begin_transport(inst, false, false, 0, false, 0, n);
        app.clock.move(inst.local_shift);
        for (int i = 0; i < pad_count; ++i) inst.record_pad(pads[i], time.playing, time.ppq, time.tempo, time.song);
        inst.audio.render(left, right, n, time.playing, time.ppq, time.tempo, time.rate,
                          time.song, nullptr, nullptr, send_midi, &app);
        end_transport(inst, time, n);
        inst.audio.end();
        for (int i = 0; i < n; ++i) { out[2*i] = left[i]; out[2*i+1] = right[i]; }
        out += 2*n; frames -= n;
    }
}
void audio_capture(const float *in, int channels, int frames)
{
    float left[256], right[256];
    while (frames > 0) {
        int n = std::min(frames, 256);
        for (int i = 0; i < n; ++i) { left[i] = in[i*channels]; right[i] = in[i*channels + (channels > 1)]; }
        app.inst.recorder.capture(left, right, n);
        in += n*channels; frames -= n;
    }
}
bool recording() { return app.inst.recorder.active(); }
void audio_event(audio_io::Event e) { PostMessageW(app.window, kAudioEvent, (WPARAM)e, 0); }

// ---- standalone.ini next to settings.ini: driver, device and buffer size ----
std::wstring ini_path()
{
    std::wstring p = settings_path();
    size_t cut = p.find_last_of(L'\\');
    return cut == std::wstring::npos ? std::wstring() : p.substr(0, cut+1) + L"standalone.ini";
}
void load_choice()
{
    std::wstring path = ini_path();
    if (path.empty()) return;
    int b = (int)GetPrivateProfileIntW(L"audio", L"driver", audio_io::Wasapi, path.c_str());
    if (b >= 0 && b < audio_io::kBackends) app.backend = (audio_io::Backend)b;
    wchar_t id[512] = L"";
    GetPrivateProfileStringW(L"audio", L"device", L"", id, 512, path.c_str());
    app.device = id;
    app.frames = std::clamp((int)GetPrivateProfileIntW(L"audio", L"buffer", 0, path.c_str()), 0, 8192);
    GetPrivateProfileStringW(L"midi", L"input", L"", id, 512, path.c_str());
    app.midi_in_name = id;
    app.follow = GetPrivateProfileIntW(L"midi", L"follow", 0, path.c_str()) != 0;
}
std::wstring writable_ini()                 // empty: do not save
{
    std::wstring path = ini_path();
    if (path.empty() || app.smoke) return {};
    // A UTF-16 file keeps device names with any characters.
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) { DWORD n; WriteFile(f, "\xff\xfe", 2, &n, nullptr); CloseHandle(f); }
    return path;
}
void save_midi()
{
    std::wstring path = writable_ini();
    if (path.empty()) return;
    WritePrivateProfileStringW(L"midi", L"input", app.midi_in_name.c_str(), path.c_str());
    WritePrivateProfileStringW(L"midi", L"follow", app.follow ? L"1" : L"0", path.c_str());
}
void save_choice()
{
    std::wstring path = writable_ini();
    if (path.empty()) return;
    WritePrivateProfileStringW(L"audio", L"driver", std::to_wstring((int)app.backend).c_str(), path.c_str());
    WritePrivateProfileStringW(L"audio", L"device", app.device.c_str(), path.c_str());
    WritePrivateProfileStringW(L"audio", L"buffer", std::to_wstring(app.frames).c_str(), path.c_str());
}

std::string narrow(const std::wstring &s, size_t max)       // for the menu, in the code page of the editor's text
{
    char b[256] = "";
    int n = WideCharToMultiByte(CP_ACP, 0, s.c_str(), (int)std::min<size_t>(s.size(), 120), b, sizeof b, nullptr, nullptr);
    std::string r(b, n > 0 ? n : 0);
    return r.size() > max ? r.substr(0, max-3) + "..." : r;
}
HWND editor_window() { return app.container ? GetWindow(app.container, GW_CHILD) : nullptr; }
void set_status(const std::string &text, bool bad)
{
    app.status = text; app.status_bad = bad;
    if (HWND w = editor_window()) InvalidateRect(w, nullptr, FALSE);
}

// Opens the chosen MIDI input once it is there, closes it when it is gone. Also from a timer.
void close_midi_in()
{
    if (!app.midi_in) return;
    midiInStop(app.midi_in); midiInReset(app.midi_in); midiInClose(app.midi_in);
    app.midi_in = nullptr;
    app.inst.key_panic = true;              // no hanging notes
}
void update_midi_in()
{
    app.midi_ins.clear();
    for (UINT i = 0; i < midiInGetNumDevs(); ++i) {
        MIDIINCAPSW caps{};
        app.midi_ins.push_back(midiInGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? caps.szPname : L"");
    }
    auto it = std::find(app.midi_ins.begin(), app.midi_ins.end(), app.midi_in_name);
    bool there = !app.midi_in_name.empty() && it != app.midi_ins.end();
    std::string error;
    if (!there) {
        if (app.midi_in) { close_midi_in(); logf("standalone", "MIDI input gone"); }
    } else if (!app.midi_in) {
        MMRESULT r = midiInOpen(&app.midi_in, (UINT)(it-app.midi_ins.begin()), (DWORD_PTR)&midi_in_proc, 0, CALLBACK_FUNCTION);
        if (r == MMSYSERR_NOERROR) {
            midiInStart(app.midi_in);
            logf("standalone", "MIDI input open: %ls", app.midi_in_name.c_str());
        } else {
            app.midi_in = nullptr;
            error = "MIDI input is in use by another program: " + narrow(app.midi_in_name, 32);
        }
    }
    if (error != app.midi_error) {
        app.midi_error = error;
        if (!error.empty()) logf("standalone", "%s", error.c_str());
        if (HWND w = editor_window()) InvalidateRect(w, nullptr, FALSE);
    }
}
// The project takes over the tempo of the clock, so it is shown and stays after a stop.
void take_clock_tempo()
{
    double bpm = app.clock_bpm.load();
    if (bpm < 20 || bpm > 999 || std::abs(bpm-app.inst.local_tempo.load()) < 0.15) return;
    bpm = std::round(bpm*10)/10;
    std::lock_guard<std::mutex> g(app.inst.lock);
    app.inst.project.tempo = (float)bpm;
    app.inst.local_tempo = bpm;
    app.inst.project_rev++;
}

// ---- the Audio page of the Preferences, drawn by the editor ----
void refresh_lists()
{
    app.listed = audio_io::devices(app.backend);
    app.asio = audio_io::devices(audio_io::Asio);
    // Never pick an ASIO driver by itself: the first one may belong to a device that is not there.
    if (app.backend != audio_io::Asio && app.device.empty() && !app.listed.empty()) app.device = app.listed[0].id;
    update_midi_in();
    app.midis.clear();
    for (UINT i = 0; i < midiOutGetNumDevs(); ++i) {
        MIDIOUTCAPSW caps{};
        app.midis.push_back(midiOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR ? caps.szPname : L"?");
    }
    // Plugging a device in or out renumbers the others.
    if (app.midi_id >= 0 && (app.midi_id >= (int)app.midis.size() || app.midis[app.midi_id] != app.midi_name)) {
        auto it = std::find(app.midis.begin(), app.midis.end(), app.midi_name);
        app.midi_id = it == app.midis.end() ? -1 : (int)(it - app.midis.begin());
    }
}
std::string buffer_text(int n) { return n ? std::to_string(n) + " samples" : "Automatic"; }

void menu_build(void *, int menu, std::vector<HostEntry> &out)
{
    auto choice = [&](int id, const std::string &text, bool on) { out.push_back({HostEntry::Item, id, text, "", on, true, false}); };
    bool asio = app.backend == audio_io::Asio;
    switch (menu) {
    case 0: {
        std::string device = "not available";
        for (const auto &d : app.listed) if (d.id == app.device) device = narrow(d.name, 32);
        out.push_back({HostEntry::Sub, kSubDriver, "Driver", narrow(audio_io::backend_name(app.backend), 32)});
        out.push_back({HostEntry::Sub, kSubOutput, "Output", device});
        // Shared WASAPI always uses the Windows period.
        out.push_back({HostEntry::Sub, kSubBuffer, "Buffer size", app.backend == audio_io::Wasapi ? "set by Windows" : buffer_text(app.frames),
                       false, false, app.backend == audio_io::Wasapi});
        out.push_back({HostEntry::Item, kPanel, "ASIO control panel...", "", false, false, !asio});
        out.push_back({HostEntry::Sep});
        out.push_back({HostEntry::Sub, kSubMidiIn, "MIDI input", app.midi_in_name.empty() ? "Off" : app.midi_in ? narrow(app.midi_in_name, 32)
                       : !app.midi_error.empty() ? "in use" : "not connected"});
        out.push_back({HostEntry::Sub, kSubMidi, "MIDI output", app.midi_id < 0 ? "Off" : narrow(app.midi_name, 32)});
        out.push_back({HostEntry::Item, kFollow, "Follow MIDI clock and start/stop", "", app.follow, false, app.midi_in_name.empty()});
        out.push_back({HostEntry::Sep});
        out.push_back({HostEntry::Info, 0, app.status});
        break;
    }
    case kSubDriver:
        for (int b = 0; b < audio_io::kBackends; ++b)
            if (b != audio_io::Asio) choice(kDriver+b, narrow(audio_io::backend_name((audio_io::Backend)b), 60), b == app.backend);
        out.push_back({HostEntry::Sep});
        out.push_back({HostEntry::Head, 0, "ASIO"});
        if (app.asio.empty()) out.push_back({HostEntry::Info, 0, "No ASIO driver installed"});
        for (size_t i = 0; i < app.asio.size() && i < 32; ++i)
            choice(kAsioDriver+(int)i, narrow(app.asio[i].name, 60), asio && app.asio[i].id == app.device);
        break;
    case kSubOutput:
        if (app.listed.empty()) out.push_back({HostEntry::Info, 0, asio ? "No ASIO driver installed" : "No output found"});
        for (size_t i = 0; i < app.listed.size() && i < 32; ++i)
            choice(kOutput+(int)i, narrow(app.listed[i].name, 60), app.listed[i].id == app.device);
        break;
    case kSubBuffer:
        for (int i = 0; i < (int)(sizeof kBufferSizes/sizeof *kBufferSizes); ++i)
            choice(kBuffer+i, buffer_text(kBufferSizes[i]), kBufferSizes[i] == app.frames);
        break;
    case kSubMidiIn:
        choice(kMidiIn, "Off", app.midi_in_name.empty());
        for (size_t i = 0; i < app.midi_ins.size() && i < 32; ++i)     // "Tracker VST" belongs to the VST mode
            if (!app.midi_ins[i].empty() && app.midi_ins[i].find(L"Tracker VST") == std::wstring::npos)
                choice(kMidiIn+1+(int)i, narrow(app.midi_ins[i], 60), app.midi_ins[i] == app.midi_in_name);
        break;
    case kSubMidi:
        choice(kMidi, "Off", app.midi_id < 0);
        for (size_t i = 0; i < app.midis.size() && i < 32; ++i)
            choice(kMidi+1+(int)i, narrow(app.midis[i], 60), (int)i == app.midi_id);
        break;
    }
}
// Posted, not called: drivers may show dialogs, and the editor is still handling the click.
void menu_action(void *, int id) { PostMessageW(app.window, kChoice, (WPARAM)id, 0); }
const EditorHost editor_host{nullptr, [](void *) { refresh_lists(); }, menu_build, menu_action,
                             [](void *, bool *bad) {
                                 bool midi = !app.status_bad && !app.midi_error.empty();
                                 *bad = app.status_bad || midi;
                                 return midi ? app.midi_error.c_str() : app.status.c_str();
                             }};
void stop_audio()
{
    audio_io::close();
    app.audio_ok = false;
    if (app.midi_out) { midiOutReset(app.midi_out); midiOutClose(app.midi_out); app.midi_out = nullptr; }
}

bool start_audio()
{
    KillTimer(app.window, kReopenTimer);
    stop_audio();
    if (app.inst.recorder.active()) app.inst.recorder.stop();   // the sample rate may change
    if (app.midi_id >= 0 && midiOutOpen(&app.midi_out, (UINT)app.midi_id, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
        app.midi_out = nullptr;
    if (app.backend == audio_io::Asio && app.device.empty()) {
        logf("standalone", "no ASIO driver chosen");
        set_status("No audio: choose an ASIO driver in EDIT > Preferences > Audio", true);
        return false;
    }
    static const audio_io::Callbacks callbacks{audio_prepare, audio_render, audio_capture, recording, audio_event};
    audio_io::Status st;
    app.audio_ok = audio_io::open(app.backend, app.device, app.frames, app.window, callbacks, st);
    app.seen_frames = 0; app.stalled = 0;
    char text[256];
    if (app.audio_ok) {
        bool no_midi = app.midi_id >= 0 && !app.midi_out;
        snprintf(text, sizeof text, "%.0f Hz, %d samples, %.1f ms%s", st.rate, st.frames, st.latency_ms,
                 no_midi ? " / MIDI unavailable" : "");
        logf("standalone", "audio %ls: %s", audio_io::backend_name(app.backend), text);
        set_status(text, no_midi);
    } else {
        snprintf(text, sizeof text, "No audio: %.90s", st.error.c_str());
        logf("standalone", "audio %ls failed: %s", audio_io::backend_name(app.backend), st.error.c_str());
        set_status(text, true);
    }
    return app.audio_ok;
}

void choose(int id)                         // an entry of the Audio page, or Quit
{
    if (id == kHostQuit) { PostMessageW(app.window, WM_CLOSE, 0, 0); return; }
    if (id == kPanel) { audio_io::control_panel(); return; }
    if (id == kFollow) { app.follow = !app.follow; save_midi(); return; }
    if (id >= kMidiIn && id < kAsioDriver) {
        int i = id-kMidiIn-1;
        if (i >= (int)app.midi_ins.size()) return;
        std::wstring name = i < 0 ? L"" : app.midi_ins[i];
        close_midi_in();
        app.midi_in_name = name;
        update_midi_in();
        save_midi();
        return;
    }
    if (id >= kAsioDriver) {                // also the current one: tries again after plugging it in
        if (id-kAsioDriver >= (int)app.asio.size()) return;
        app.backend = audio_io::Asio; app.device = app.asio[id-kAsioDriver].id;
    } else if (id >= kMidi) {
        int i = id-kMidi-1;
        if (i >= (int)app.midis.size()) return;
        app.midi_id = i;
        app.midi_name = i < 0 ? L"" : app.midis[i];
    } else if (id >= kBuffer) app.frames = kBufferSizes[id-kBuffer];
    else if (id >= kOutput) {
        if (id-kOutput >= (int)app.listed.size()) return;
        app.device = app.listed[id-kOutput].id;
    } else {
        if (id-kDriver == app.backend) return;
        app.backend = (audio_io::Backend)(id-kDriver); app.device.clear();
    }
    app.retries = 0;
    refresh_lists();
    if (start_audio()) save_choice();
}

void layout(int w, int h)
{
    if (!app.container) return;
    MoveWindow(app.container, 0, 0, w, std::max(1,h), TRUE);
    if (app.view) {
        Steinberg_ViewRect r{0,0,w,std::max(1,h)};
        app.view->lpVtbl->onSize(app.view, &r);
    }
}

// Pixels at 100 % as pixels of a screen that Windows scales
int scaled(int px)
{
    static const int dpi = []() { HDC dc = GetDC(nullptr); int d = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(nullptr, dc); return d > 0 ? d : 96; }();
    return MulDiv(px, dpi, 96);
}

// ---- --smoke-test: the menu bar with real mouse messages; --shots=<folder> also saves pictures ----
std::wstring smoke_shots;
void smoke_paint(const wchar_t *name)
{
    HWND w = editor_window();
    RECT r; GetClientRect(w, &r);
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof bi.bmiHeader, r.right, r.bottom, 1, 32, BI_RGB, (DWORD)(r.right*r.bottom*4), 0, 0, 0, 0};
    void *bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(dc, bmp);
    SendMessageW(w, WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT);
    GdiFlush();
    if (!smoke_shots.empty()) {
        BITMAPFILEHEADER fh{0x4d42, (DWORD)(sizeof fh+sizeof bi.bmiHeader)+bi.bmiHeader.biSizeImage, 0, 0, (DWORD)(sizeof fh+sizeof bi.bmiHeader)};
        HANDLE f = CreateFileW((smoke_shots + L"\\" + name + L".bmp").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
        DWORD n;
        if (f != INVALID_HANDLE_VALUE) {
            WriteFile(f, &fh, sizeof fh, &n, nullptr); WriteFile(f, &bi.bmiHeader, sizeof bi.bmiHeader, &n, nullptr);
            WriteFile(f, bits, bi.bmiHeader.biSizeImage, &n, nullptr); CloseHandle(f);
        }
    }
    SelectObject(dc, old); DeleteObject(bmp); DeleteDC(dc); ReleaseDC(nullptr, screen);
}
void smoke_mouse(UINT msg, const int *r)
{
    SendMessageW(editor_window(), msg, 0, MAKELPARAM((r[0]+r[2]) >> 1, (r[1]+r[3]) >> 1));
}
// Keys played by hand through the audio callback of this program, with a silent sample of ten slices.
template<class Check> void smoke_play(Check check)
{
    PtvstTestInfo &ti = test_info();
    Instance &in = app.inst;
    HWND w = editor_window();
    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    const std::wstring wav = std::wstring(dir) + L"ptvst_smoke_" + std::to_wstring(GetCurrentProcessId()) + L".wav";
    const int part = 44100;                         // frames of one slice
    edit::Clip silent; silent.ch[0].assign((size_t)part*10, 0);
    check(edit::write_wav(wav, silent), "silent sample");
    Instrument before;
    {
        std::lock_guard<std::mutex> g(in.lock);
        Instrument &i = in.project.instrument[0];
        before = i;
        i.active = true; i.source_path = to_utf8(wav); i.play_mode = 5; i.slices = 10; i.selected_slice = 9; i.end = 65535;
        for (int k = 0; k < 10; ++k) i.slice_points[k] = (uint16_t)(k*65535/10);
        in.project_rev++;
    }
    in.sync_audio();
    auto wait = [](auto done) { for (int k = 0; k < 100 && !done(); ++k) Sleep(10); return done(); };
    auto silence = [&] { return wait([&] { return in.audio.live_position(0) < 0; }); };
    auto slice = [&] { long long at = -1; wait([&] { return (at = in.audio.live_position(0)) >= 0; }); return at < 0 ? -1 : (int)(at/part); };
    auto press = [&](int vk, unsigned scan) {
        SendMessageW(w, WM_KEYDOWN, (WPARAM)vk, (LPARAM)(1u | scan << 16)); const int at = slice();
        SendMessageW(w, WM_KEYUP, (WPARAM)vk, (LPARAM)(1u | scan << 16 | 3u << 30)); check(silence(), "the note ends with the key");
        return at;
    };
    auto midi = [&](int pitch) {
        midi_received(0x90 | pitch << 8 | 100 << 16); const int at = slice();
        midi_received(0x80 | pitch << 8); check(silence(), "the note ends with the MIDI key");
        MSG n{}; while (PeekMessageW(&n, app.window, kMidiNote, kMidiNote, PM_REMOVE)) {}
        return at;
    };
    auto screen = [&](int vk) { SendMessageW(w, WM_KEYDOWN, (WPARAM)vk, 0); SendMessageW(w, WM_TIMER, 1, 0); smoke_paint(L"key"); };
    screen(VK_F1); check(press('X', 0x2d) == 2 && midi(39) == 3, "keys play slices");
    screen(VK_F4); check(ti.screen == 5, "Sample Editor");
    check(press('Z', 0x2c) == 0 && press('Q', 0x10) == 0, "Sample Editor: the PC keyboard plays from the start");
    check(midi(60) == 0 && midi(72) == 0, "Sample Editor: MIDI plays from the start");
    screen(VK_F1);
    // a pad in record mode while the pattern plays
    auto notes = [&] { std::lock_guard<std::mutex> g(in.lock); int n = 0; for (const Track &t : in.project.pat.track) for (const Step &x : t.step) n += x.note >= 0; return n; };
    auto pad = [&](int down) { ti.tracker_event[0][0] = 1; ti.tracker_event[0][1] = 2; ti.tracker_event[0][2] = down; ti.tracker_events = 1; SendMessageW(w, WM_TIMER, 1, 0); };
    ti.tracker_hold = 1;
    screen(VK_ESCAPE); smoke_mouse(WM_LBUTTONDOWN, ti.btn_play); smoke_mouse(WM_LBUTTONUP, ti.btn_play);
    check(wait([&] { return in.transport.playing.load() != 0; }), "plays for the recording");
    const int had = notes();
    pad(1);
    check(wait([&] { SendMessageW(w, WM_TIMER, 1, 0); return notes() == had+1; }), "a pad is recorded while playing");
    pad(0); Sleep(30); SendMessageW(w, WM_TIMER, 1, 0);
    ti.tracker_hold = 0;
    smoke_paint(L"key"); smoke_mouse(WM_LBUTTONDOWN, ti.btn_play); smoke_mouse(WM_LBUTTONUP, ti.btn_play);
    check(wait([&] { return in.transport.playing.load() == 0; }), "stops again");
    screen(VK_ESCAPE);
    { std::lock_guard<std::mutex> g(in.lock); in.project.instrument[0] = before; in.project_rev++; }
    in.sync_audio();
    DeleteFileW(wav.c_str());
}
bool smoke_menu()
{
    PtvstTestInfo &ti = test_info();
    bool ok = true;
    auto check = [&](bool good, const char *what) { if (!good) { ok = false; logf("standalone", "smoke FAILED: %s", what); } };
    auto key = [](int vk) { SendMessageW(editor_window(), WM_KEYDOWN, vk, 0); smoke_paint(L"key"); };
    smoke_paint(L"bar");
    auto open_audio = [&]() {                      // EDIT > Preferences > Audio
        smoke_mouse(WM_LBUTTONDOWN, ti.mbar[1]); smoke_paint(L"edit");
        for (int k = 0; k < ti.menu_count; ++k) if (!strcmp(ti.menu_item_text[k], "Preferences...")) { smoke_mouse(WM_LBUTTONDOWN, ti.menu_item[k]); break; }
        smoke_paint(L"display");
        smoke_mouse(WM_LBUTTONDOWN, ti.prefs_tab_rect[1]); smoke_paint(L"audio");
    };
    open_audio();
    check(ti.menu_open == -1 && ti.prefs && ti.prefs_tab == 1 && ti.prefs_count == 7 && ti.sub_open < 0, "Audio page");
    const wchar_t *names[] = {L"driver", L"output", L"buffer", L"", L"midi_in", L"midi"};
    for (int i : {0, 1, 2, 4, 5}) {                // a click opens the lists
        if (!(ti.prefs_flags[i] & 1)) continue;
        smoke_mouse(WM_LBUTTONDOWN, ti.prefs_item[i]); smoke_paint(names[i]);
        check(ti.sub_open > 0, "list opens");
        int marks = 0;
        for (int k = 0; k < ti.sub_count; ++k) marks += (ti.sub_item_flags[k] & 2) != 0;
        check(ti.sub_count == 0 || marks == 1, "one choice is marked");
        if (ti.sub_count) { smoke_mouse(WM_MOUSEMOVE, ti.sub_item[0]); smoke_paint(L"hover"); check(ti.sub_open > 0, "list stays open"); }
        key(VK_ESCAPE); check(ti.sub_open == -1 && ti.prefs, "Esc closes the list");
    }
    key(VK_ESCAPE); check(!ti.prefs, "Esc closes");
    open_audio();
    key(VK_DOWN); key(VK_RETURN); check(ti.sub_open == kSubDriver && ti.sub_count == audio_io::kBackends-1+(int)app.asio.size(), "Enter opens the list");
    key(VK_LEFT); check(ti.sub_open == -1 && ti.prefs, "Left closes the list");
    // the marked driver again: nothing changes, but the way to choose() works
    smoke_mouse(WM_LBUTTONDOWN, ti.prefs_item[0]); smoke_paint(L"key");
    int expect = kDriver+app.backend;
    for (size_t i = 0; app.backend == audio_io::Asio && i < app.asio.size(); ++i) if (app.asio[i].id == app.device) expect = kAsioDriver+(int)i;
    for (int k = 0; k < ti.sub_count; ++k) if (ti.sub_item_flags[k] & 2) { smoke_mouse(WM_LBUTTONDOWN, ti.sub_item[k]); break; }
    smoke_paint(L"key");
    MSG m{};
    check(ti.sub_open == -1 && ti.prefs && PeekMessageW(&m, app.window, kChoice, kChoice, PM_REMOVE) && (int)m.wParam == expect, "click chooses");
    key(VK_ESCAPE);
    // tempo: click, type, Enter
    auto click_tempo = [&]() { smoke_mouse(WM_LBUTTONDOWN, ti.btn_tempo); smoke_mouse(WM_LBUTTONUP, ti.btn_tempo); };
    click_tempo(); key('1'); key('1'); key('9'); key(VK_OEM_PERIOD); key('5'); smoke_paint(L"tempo_long"); key(VK_ESCAPE);
    click_tempo(); key('1'); key('2'); key('0'); smoke_paint(L"tempo"); key(VK_RETURN);
    check(std::abs(app.inst.local_tempo.load()-120) < 0.01, "typed tempo");
    click_tempo(); key('5'); key(VK_ESCAPE);
    check(std::abs(app.inst.local_tempo.load()-120) < 0.01, "Esc keeps the tempo");
    auto drag = [&](int dy) {                   // press, move, release
        int to[4] = {ti.btn_tempo[0], ti.btn_tempo[1]+dy, ti.btn_tempo[2], ti.btn_tempo[3]+dy};
        smoke_mouse(WM_LBUTTONDOWN, ti.btn_tempo); smoke_mouse(WM_MOUSEMOVE, to); smoke_mouse(WM_LBUTTONUP, to); smoke_paint(L"key");
    };
    drag(-40); check(std::abs(app.inst.local_tempo.load()-130) < 0.01, "dragging up raises the tempo");
    drag(40); check(std::abs(app.inst.local_tempo.load()-120) < 0.01, "dragging down lowers the tempo");
    click_tempo(); drag(-40); check(std::abs(app.inst.local_tempo.load()-130) < 0.01, "dragging works while the field is open");
    drag(40);
    // notes from a MIDI keyboard: only record mode writes them, each at the next step
    auto note = [&](int pitch) {
        midi_received(0x90 | pitch << 8 | 100 << 16); midi_received(0x80 | pitch << 8);
        MSG n{};
        if (PeekMessageW(&n, app.window, kMidiNote, kMidiNote, PM_REMOVE)) DispatchMessageW(&n);
    };
    const Track &track = app.inst.project.pat.track[0];
    note(60); check(track.step[0].note < 0, "without REC nothing is written");
    key(VK_ESCAPE); note(60); note(64); smoke_paint(L"midi_rec");
    check(track.step[0].note == 48 && track.step[1].note == 52 && ti.cursor_row == 2, "REC writes MIDI notes");
    key(VK_ESCAPE);
    smoke_play(check);
    return ok;
}

// Before PTVST ends while the Tracker is in VST mode: back to normal? False: PTVST stays open.
bool confirm_tracker(HWND hwnd)
{
    const link::Status s = link::status();
    if (s.port != link::Port::kVst || !s.open) return true;
    std::wstring text = s.control ? L"The Tracker is still in VST mode" : L"The Tracker is still in card mode";
    if (s.drive) text += std::wstring(L", its card is open as drive ") + s.drive + L":";
    text += L".\n\nSwitch it back to normal mode?";
    const int answer = MessageBoxW(hwnd, text.c_str(), L"PTVST", MB_YESNOCANCEL | MB_ICONQUESTION);
    if (answer != IDYES) return answer == IDNO;
    HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
    link::request(link::Request::kLeave);
    link::Leaving l = link::Leaving::kBusy;
    for (int i = 0; i < 500 && (l = link::leaving()) == link::Leaving::kBusy; i++) Sleep(20);
    SetCursor(old);
    if (l == link::Leaving::kDone) return true;
    const std::string why = link::status().message;
    text = L"The Tracker did not go back to normal mode.\n\n" + std::wstring(why.begin(), why.end()) +
           L"\n\nPTVST stays open. Power on the Tracker also leaves the mode.";
    MessageBoxW(hwnd, text.c_str(), L"PTVST", MB_OK | MB_ICONWARNING);
    return false;
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        app.window = hwnd;
        app.container = CreateWindowExW(0, L"STATIC", L"", WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN,
                                          0, 0, 100, 100, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        EditorOwner owner{&app.inst, &app, owner_ref, owner_ref, &editor_host};
        app.view = editor_create(owner);
        if (app.view) app.view->lpVtbl->attached(app.view, app.container, Steinberg_kPlatformTypeHWND);
        SetTimer(hwnd, 1, 200, nullptr);
        PostMessageW(hwnd, kOpenAudio, 0, 0);   // once the window is there: drivers may show dialogs
        return 0;
    }
    case kOpenAudio:
        if (!app.smoke) load_choice();
        refresh_lists();
        if (!start_audio() && !app.smoke && (app.backend != audio_io::Wasapi || !app.device.empty())) {
            // The saved device is gone: play through Windows, but keep the saved choice.
            app.backend = audio_io::Wasapi; app.device.clear();
            refresh_lists(); start_audio();
        }
        if (app.smoke) SetTimer(hwnd, 2, 300, nullptr);
        return 0;
    case WM_SIZE: layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_GETMINMAXINFO: {
        auto *m = reinterpret_cast<MINMAXINFO *>(lp);
        m->ptMinTrackSize.x = scaled(1180); m->ptMinTrackSize.y = scaled(500); return 0;
    }
    case WM_SETFOCUS: if (HWND w = editor_window()) SetFocus(w); return 0;   // the editor gets all keys
    case kChoice: choose((int)wp); return 0;
    case kMidiNote: if (app.view) editor_midi_note(app.view, (int)wp); return 0;
    case WM_TIMER:
        if (app.smoke && wp == 2) {
            KillTimer(hwnd, 2);
            app.menu_ok = smoke_menu();
            smoke_mouse(WM_LBUTTONDOWN, test_info().btn_play);
            SetTimer(hwnd, 3, 600, nullptr); return 0;
        }
        if (app.smoke && wp == 3) {
            KillTimer(hwnd, 3);
            logf("standalone", "smoke: %llu frames", (unsigned long long)audio_io::frames_rendered());
            app.smoke_ok = app.menu_ok && app.audio_ok && audio_io::frames_rendered() > app.inst.sample_rate/2 && app.inst.transport.playing.load() &&
                           std::abs(app.inst.transport.tempo.load()-120) < 0.01 &&
                           app.inst.transport.row.load() >= 0;
            app.follow = true;
            midi_received(0xfc);                // stop from the MIDI input
            SetTimer(hwnd, 4, 150, nullptr); return 0;
        }
        if (app.smoke && wp == 4) {
            static int phase = 0;               // stopped by MIDI, then started by MIDI, then Space stops
            bool playing = app.inst.transport.playing.load();
            app.smoke_ok = app.smoke_ok && playing == (phase == 1) && app.inst.transport.row.load() >= 0;
            if (!app.smoke_ok) logf("standalone", "smoke FAILED: transport, phase %d", phase);
            if (phase == 0) midi_received(0xfa);
            else if (phase == 1) {
                app.view->lpVtbl->onKeyDown(app.view, ' ', 7, 0);
                app.view->lpVtbl->onKeyUp(app.view, ' ', 7, 0);
            }
            if (phase++ < 2) return 0;          // the timer runs on
            KillTimer(hwnd, 4);
            PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0;
        }
        if (wp == kReopenTimer) { start_audio(); return 0; }
        if (wp == 1) {
            static int ticks = 0;
            take_clock_tempo();
            if (++ticks % 10 == 0 && !app.midi_in_name.empty()) update_midi_in();   // plugged in or out
        }
        if (wp == 1 && app.audio_ok) {
            // A driver that stops calling back is opened again (ten timer ticks = 2 s).
            uint64_t now = audio_io::frames_rendered();
            app.stalled = now == app.seen_frames ? app.stalled+1 : 0;
            if (now != app.seen_frames && now > 10*app.inst.sample_rate) app.retries = 0;
            app.seen_frames = now;
            if (app.stalled == 10) audio_event(audio_io::Lost);
        }
        return 0;
    case kAudioEvent:
        if (wp == audio_io::InputFailed) set_status("Recording input unavailable", true);
        else {
            logf("standalone", wp == audio_io::Reset ? "driver asks for a restart" : "audio device stopped");
            if (wp == audio_io::Lost) { audio_io::close(); app.audio_ok = false; }
            if (wp == audio_io::Reset || app.retries++ < 5) SetTimer(hwnd, kReopenTimer, wp == audio_io::Reset ? 200 : 1500, nullptr);
            if (wp == audio_io::Lost) set_status("Audio device stopped", true);
        }
        return 0;
    case WM_QUERYENDSESSION:                    // Windows shuts down: it shows the reason and the user decides
        if (app.smoke || !app.view || !editor_changed(app.view)) return TRUE;
        ShutdownBlockReasonCreate(hwnd, L"The project has unsaved changes");
        return FALSE;
    case WM_CLOSE:
        if (!app.smoke && app.view && !editor_confirm_close(app.view)) return 0;
        if (!app.smoke && !confirm_tracker(hwnd)) return 0;
        close_midi_in();
        stop_audio();
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        KillTimer(hwnd, 3); KillTimer(hwnd, 4);
        if (app.view) {
            app.view->lpVtbl->removed(app.view);
            app.view->lpVtbl->release(app.view); app.view = nullptr;
        }
        DestroyWindow(hwnd); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
    SetProcessDPIAware();                          // sharp at every scaling of Windows, the editor enlarges itself
    app.smoke = wcsstr(GetCommandLineW(), L"--smoke-test") != nullptr;
    // Test runs choose with --driver=N (audio_io::Backend), --device=<id> and --buffer=N.
    auto option = [](const wchar_t *name) {
        const wchar_t *p = wcsstr(GetCommandLineW(), name);
        if (!p) return std::wstring();
        p += wcslen(name);
        size_t n = wcscspn(p, L" \"");
        return std::wstring(p, n);
    };
    if (app.smoke) {
        app.backend = (audio_io::Backend)std::clamp((int)wcstol(option(L"--driver=").c_str(), nullptr, 10), 0, audio_io::kBackends-1);
        app.device = option(L"--device=");
        smoke_shots = option(L"--shots=");
        app.frames = std::clamp((int)wcstol(option(L"--buffer=").c_str(), nullptr, 10), 0, 8192);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logf("standalone", "PTVST %s started", PTVST_VERSION);
    app.inst.id = 1;
    if (!app.smoke) app.inst.prefs.zoom = settings().font_px;
    app.inst.sync_audio();
    link::acquire();
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof cls;
    auto icon = [&](int metric) {
        int size = GetSystemMetrics(metric);
        return (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_SHARED);
    };
    cls.hIcon = icon(SM_CXICON); cls.hIconSm = icon(SM_CXSMICON);
    cls.lpfnWndProc = window_proc; cls.hInstance = instance;
    cls.lpszClassName = L"PTVST_Standalone"; cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RegisterClassExW(&cls);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int width = std::min<int>(scaled(1540), std::max<int>(800, work.right-work.left)), height = std::min<int>(scaled(920), std::max<int>(500, work.bottom-work.top));
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"PTVST", WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
                                   CW_USEDEFAULT, CW_USEDEFAULT, width, height, nullptr, nullptr, instance, nullptr);
    if (window) {
        ShowWindow(window, app.smoke ? SW_HIDE : show); UpdateWindow(window);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
    stop_audio();
    link::release(); editor_shutdown(); log_close(); CoUninitialize();
    return window && (!app.smoke || app.smoke_ok) ? 0 : 1;
}
