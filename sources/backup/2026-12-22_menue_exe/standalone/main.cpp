// Standalone Windows host for the shared PTVST editor and audio engine.
#include "audio_io.h"
#include "../src/editor.h"
#include "../src/settings.h"
#include "../src/transport.h"
#include "../src/testhook.h"
#include "../src/tracker_link.h"
#include "../src/log.h"
#include "../src/version.h"
#include "../third_party/vst3/vst3_c_api.h"

#include <windows.h>
#include <objbase.h>
#include <mmsystem.h>
#include <algorithm>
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
constexpr int kPlay = 101, kBpm = 102, kOutput = 103, kMidi = 104, kDriver = 105, kBuffer = 106, kPanel = 107;
constexpr UINT kAudioEvent = WM_APP + 1, kOpenAudio = WM_APP + 2;
constexpr int kReopenTimer = 5;
constexpr int kBufferSizes[] = {0, 64, 128, 256, 512, 1024, 2048};   // 0 = chosen by the driver
struct App {
    Instance inst;
    HWND window = nullptr, container = nullptr, play = nullptr, bpm = nullptr;
    HWND driver = nullptr, output = nullptr, buffer = nullptr, panel = nullptr, midi = nullptr, status = nullptr;
    Steinberg_IPlugView *view = nullptr;
    HMIDIOUT midi_out = nullptr;
    audio_io::Backend backend = audio_io::Wasapi;
    std::wstring device;                    // audio_io device id, empty = Windows default
    std::vector<audio_io::Device> listed;   // what the output list shows
    int frames = 0;
    int midi_id = -1;
    double shown_bpm = 0;
    uint64_t seen_frames = 0;
    int stalled = 0, retries = 0;
    bool smoke = false, audio_ok = false, smoke_ok = false;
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

// ---- audio thread ----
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
        while (inst.pop_key(key)) if (!panic)
            inst.audio.key(key.instrument, key.pitch, key.on, 4096+key.id, inst.sample_rate);
        AudioTime time = begin_transport(inst, false, false, 0, false, 0, n);
        inst.audio.render(left, right, n, time.playing, time.ppq, time.tempo, time.rate,
                          inst.song_mode.load(), nullptr, nullptr, send_midi, &app);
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
}
void save_choice()
{
    std::wstring path = ini_path();
    if (path.empty() || app.smoke) return;
    // A UTF-16 file keeps device names with any characters.
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) { DWORD n; WriteFile(f, "\xff\xfe", 2, &n, nullptr); CloseHandle(f); }
    WritePrivateProfileStringW(L"audio", L"driver", std::to_wstring((int)app.backend).c_str(), path.c_str());
    WritePrivateProfileStringW(L"audio", L"device", app.device.c_str(), path.c_str());
    WritePrivateProfileStringW(L"audio", L"buffer", std::to_wstring(app.frames).c_str(), path.c_str());
}

void show_choice()
{
    SendMessageW(app.driver, CB_SETCURSEL, app.backend, 0);
    app.listed = audio_io::devices(app.backend);
    SendMessageW(app.output, CB_RESETCONTENT, 0, 0);
    int sel = -1;
    for (size_t i = 0; i < app.listed.size(); ++i) {
        SendMessageW(app.output, CB_ADDSTRING, 0, (LPARAM)app.listed[i].name.c_str());
        if (app.listed[i].id == app.device) sel = (int)i;
    }
    if (sel < 0 && !app.listed.empty() && app.device.empty()) { sel = 0; app.device = app.listed[0].id; }
    if (app.listed.empty()) SendMessageW(app.output, CB_ADDSTRING, 0, (LPARAM)L"no driver installed");
    SendMessageW(app.output, CB_SETCURSEL, app.listed.empty() ? 0 : sel, 0);
    int size = 0;
    for (int i = 0; i < (int)(sizeof kBufferSizes/sizeof *kBufferSizes); ++i) if (kBufferSizes[i] == app.frames) size = i;
    SendMessageW(app.buffer, CB_SETCURSEL, size, 0);
    EnableWindow(app.buffer, app.backend != audio_io::Wasapi);
    EnableWindow(app.panel, app.backend == audio_io::Asio);
}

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
    static const audio_io::Callbacks callbacks{audio_prepare, audio_render, audio_capture, recording, audio_event};
    audio_io::Status st;
    app.audio_ok = audio_io::open(app.backend, app.device, app.frames, app.window, callbacks, st);
    app.seen_frames = 0; app.stalled = 0;
    wchar_t text[256];
    if (app.audio_ok) {
        swprintf(text, 256, L"%.0f Hz, %d samples, %.1f ms%ls", st.rate, st.frames, st.latency_ms,
                 app.midi_id >= 0 && !app.midi_out ? L" / MIDI unavailable" : L"");
        logf("standalone", "audio %ls: %.0f Hz, %d samples, %.1f ms", audio_io::backend_name(app.backend), st.rate, st.frames, st.latency_ms);
    } else {
        swprintf(text, 256, L"No audio: %hs", st.error.c_str());
        logf("standalone", "audio %ls failed: %s", audio_io::backend_name(app.backend), st.error.c_str());
    }
    SetWindowTextW(app.status, text);
    return app.audio_ok;
}

// Keys belong to the editor again after a click in the bar.
void focus_editor()
{
    HWND child = GetWindow(app.container, GW_CHILD);
    if (child) SetFocus(child);
}
void commit_bpm()
{
    wchar_t s[32]{}; GetWindowTextW(app.bpm, s, 32);
    wchar_t *end = nullptr;
    double bpm = wcstod(s, &end);
    if (end != s && std::isfinite(bpm) && bpm >= 20 && bpm <= 999) {
        std::lock_guard<std::mutex> g(app.inst.lock);
        app.inst.project.tempo = (float)bpm;
        app.inst.local_tempo = bpm;
        app.inst.project_rev++;
    }
    app.shown_bpm = app.inst.local_tempo.load();
    swprintf(s, 32, L"%.1f", app.shown_bpm);
    SetWindowTextW(app.bpm, s);
}

void layout(int w, int h)
{
    if (!app.container) return;
    MoveWindow(app.container, 0, 42, w, std::max(1,h-42), TRUE);
    if (app.view) {
        Steinberg_ViewRect r{0,0,w,std::max(1,h-42)};
        app.view->lpVtbl->onSize(app.view, &r);
    }
}

LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        app.window = hwnd;
        auto control = [&](const wchar_t *cls, const wchar_t *label, DWORD style, int x, int w, int id) {
            return CreateWindowExW(0, cls, label, WS_CHILD|WS_VISIBLE|style, x, 7, w, 27,
                                   hwnd, (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
        };
        control(L"STATIC", L"BPM", SS_CENTERIMAGE, 10, 40, 0);
        app.bpm = control(L"EDIT", L"130.0", WS_BORDER|ES_AUTOHSCROLL|WS_TABSTOP, 52, 65, kBpm);
        app.play = control(L"BUTTON", L"Play / Stop", BS_PUSHBUTTON|WS_TABSTOP, 126, 90, kPlay);
        // The height of a combo box includes its open list.
        auto combo = [&](int x, int w, int id) {
            HWND c = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST|WS_VSCROLL|WS_TABSTOP, x, w, id);
            MoveWindow(c, x, 8, w, 320, FALSE);
            SendMessageW(c, CB_SETDROPPEDWIDTH, 280, 0);
            return c;
        };
        app.driver = combo(226, 135, kDriver);
        app.output = combo(367, 230, kOutput);
        app.buffer = combo(603, 85, kBuffer);
        app.panel = control(L"BUTTON", L"Panel", BS_PUSHBUTTON|WS_TABSTOP, 694, 56, kPanel);
        app.midi = combo(756, 150, kMidi);
        app.status = control(L"STATIC", L"", SS_CENTERIMAGE|SS_ENDELLIPSIS, 914, 420, 0);
        for (int b = 0; b < audio_io::kBackends; ++b)
            SendMessageW(app.driver, CB_ADDSTRING, 0, (LPARAM)audio_io::backend_name((audio_io::Backend)b));
        for (int n : kBufferSizes) SendMessageW(app.buffer, CB_ADDSTRING, 0, (LPARAM)(n ? std::to_wstring(n).c_str() : L"Auto"));
        LRESULT item = SendMessageW(app.midi, CB_ADDSTRING, 0, (LPARAM)L"MIDI out: off");
        SendMessageW(app.midi, CB_SETITEMDATA, item, (LPARAM)-1);
        for (UINT i = 0; i < midiOutGetNumDevs(); ++i) {
            MIDIOUTCAPSW caps{};
            if (midiOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR) {
                item = SendMessageW(app.midi, CB_ADDSTRING, 0, (LPARAM)caps.szPname);
                SendMessageW(app.midi, CB_SETITEMDATA, item, i);
            }
        }
        SendMessageW(app.midi, CB_SETCURSEL, 0, 0);
        app.container = CreateWindowExW(0, L"STATIC", L"", WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN,
                                          0, 42, 100, 100, hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        EditorOwner owner{&app.inst, &app, owner_ref, owner_ref};
        app.view = editor_create(owner);
        if (app.view) app.view->lpVtbl->attached(app.view, app.container, Steinberg_kPlatformTypeHWND);
        SetTimer(hwnd, 1, 200, nullptr);
        PostMessageW(hwnd, kOpenAudio, 0, 0);   // once the window is there: drivers may show dialogs
        return 0;
    }
    case kOpenAudio:
        if (!app.smoke) load_choice();
        show_choice();
        if (!start_audio() && !app.smoke && (app.backend != audio_io::Wasapi || !app.device.empty())) {
            // The saved device is gone: play through Windows, but keep the saved choice.
            app.backend = audio_io::Wasapi; app.device.clear();
            show_choice(); start_audio();
        }
        if (app.smoke) SetTimer(hwnd, 2, 300, nullptr);
        return 0;
    case WM_SIZE: layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_GETMINMAXINFO: {
        auto *m = reinterpret_cast<MINMAXINFO *>(lp);
        m->ptMinTrackSize.x = 1180; m->ptMinTrackSize.y = 500; return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == kPlay && HIWORD(wp) == BN_CLICKED && app.view) {
            commit_bpm();
            app.view->lpVtbl->onKeyDown(app.view, ' ', 7, 0);
            app.view->lpVtbl->onKeyUp(app.view, ' ', 7, 0);
            focus_editor();
        } else if (LOWORD(wp) == kBpm && HIWORD(wp) == EN_KILLFOCUS) commit_bpm();
        else if (LOWORD(wp) == kPanel && HIWORD(wp) == BN_CLICKED) audio_io::control_panel();
        else if (HIWORD(wp) == CBN_DROPDOWN && LOWORD(wp) == kOutput) show_choice();   // devices may have changed
        else if (HIWORD(wp) == CBN_SELCHANGE) {
            int n = (int)SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0);
            if (n < 0) return 0;
            switch (LOWORD(wp)) {
            case kDriver:
                if (n == app.backend) return 0;
                app.backend = (audio_io::Backend)n; app.device.clear();
                break;
            case kOutput:
                if (n >= (int)app.listed.size()) return 0;
                app.device = app.listed[n].id;
                break;
            case kBuffer: app.frames = kBufferSizes[n]; break;
            case kMidi: app.midi_id = (int)SendMessageW(app.midi, CB_GETITEMDATA, n, 0); break;
            default: return 0;
            }
            app.retries = 0;
            show_choice();
            if (start_audio()) save_choice();
            focus_editor();
        }
        return 0;
    case WM_TIMER:
        if (app.smoke && wp == 2) {
            KillTimer(hwnd, 2);
            SetWindowTextW(app.bpm, L"120.0"); commit_bpm();
            if (app.view) {
                app.view->lpVtbl->onKeyDown(app.view, ' ', 7, 0);
                app.view->lpVtbl->onKeyUp(app.view, ' ', 7, 0);
            }
            SetTimer(hwnd, 3, 600, nullptr); return 0;
        }
        if (app.smoke && wp == 3) {
            KillTimer(hwnd, 3);
            logf("standalone", "smoke: %llu frames", (unsigned long long)audio_io::frames_rendered());
            app.smoke_ok = app.audio_ok && audio_io::frames_rendered() > app.inst.sample_rate/2 && app.inst.transport.playing.load() &&
                           std::abs(app.inst.transport.tempo.load()-120) < 0.01 &&
                           app.inst.transport.row.load() >= 0;
            if (app.view) {
                app.view->lpVtbl->onKeyDown(app.view, ' ', 7, 0);
                app.view->lpVtbl->onKeyUp(app.view, ' ', 7, 0);
            }
            SetTimer(hwnd, 4, 150, nullptr); return 0;
        }
        if (app.smoke && wp == 4) {
            app.smoke_ok = app.smoke_ok && !app.inst.transport.playing.load() && app.inst.transport.row.load() >= 0;
            PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0;
        }
        if (wp == kReopenTimer) { start_audio(); return 0; }
        if (wp == 1 && app.audio_ok) {
            // A driver that stops calling back is opened again (ten timer ticks = 2 s).
            uint64_t now = audio_io::frames_rendered();
            app.stalled = now == app.seen_frames ? app.stalled+1 : 0;
            if (now != app.seen_frames && now > 10*app.inst.sample_rate) app.retries = 0;
            app.seen_frames = now;
            if (app.stalled == 10) audio_event(audio_io::Lost);
        }
        if (GetFocus() != app.bpm) {
            double bpm = app.inst.local_tempo.load();
            if (bpm != app.shown_bpm) {
                wchar_t s[32]; swprintf(s, 32, L"%.1f", bpm);
                SetWindowTextW(app.bpm, s); app.shown_bpm = bpm;
            }
        }
        return 0;
    case kAudioEvent:
        if (wp == audio_io::InputFailed) SetWindowTextW(app.status, L"Recording input unavailable");
        else {
            logf("standalone", wp == audio_io::Reset ? "driver asks for a restart" : "audio device stopped");
            if (wp == audio_io::Lost) { audio_io::close(); app.audio_ok = false; }
            if (wp == audio_io::Reset || app.retries++ < 5) SetTimer(hwnd, kReopenTimer, wp == audio_io::Reset ? 200 : 1500, nullptr);
            if (wp == audio_io::Lost) SetWindowTextW(app.status, L"Audio device stopped");
        }
        return 0;
    case WM_CLOSE:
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
        app.frames = std::clamp((int)wcstol(option(L"--buffer=").c_str(), nullptr, 10), 0, 8192);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logf("standalone", "PTVST %s started", PTVST_VERSION);
    app.inst.id = 1;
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
    cls.hbrBackground = (HBRUSH)(COLOR_WINDOW+1);
    RegisterClassExW(&cls);
    HWND window = CreateWindowExW(0, cls.lpszClassName, L"PTVST", WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,
                                   CW_USEDEFAULT, CW_USEDEFAULT, 1540, 920, nullptr, nullptr, instance, nullptr);
    if (window) {
        ShowWindow(window, app.smoke ? SW_HIDE : show); UpdateWindow(window);
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_RETURN && GetFocus() == app.bpm) {
                commit_bpm(); SetFocus(app.play); continue;
            }
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
    stop_audio();
    link::release(); editor_shutdown(); log_close(); CoUninitialize();
    return window && (!app.smoke || app.smoke_ok) ? 0 : 1;
}
