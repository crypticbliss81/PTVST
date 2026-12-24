// Standalone Windows host for the shared PTVST editor and audio engine.
#include "../src/editor.h"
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
#include <thread>

namespace ptv {
static PtvstTestInfo info{};
PtvstTestInfo &test_info() { return info; }
}

namespace {
using namespace ptv;
constexpr int kFrames = 256, kBuffers = 3;
constexpr int kPlay = 101, kBpm = 102, kOutput = 103, kMidi = 104;
constexpr UINT kAudioError = WM_APP + 1;
struct App {
    Instance inst;
    HWND window = nullptr, container = nullptr, play = nullptr, bpm = nullptr;
    HWND output = nullptr, midi = nullptr, status = nullptr;
    Steinberg_IPlugView *view = nullptr;
    HWAVEOUT wave = nullptr;
    HMIDIOUT midi_out = nullptr;
    HANDLE wake = nullptr, stop = nullptr;
    std::thread worker;
    UINT output_id = WAVE_MAPPER;
    int midi_id = -1;
    double shown_bpm = 0;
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

struct Buffer {
    WAVEHDR header{};
    short pcm[kFrames*2]{};
};

// Open the default recording input only while the Sample Recorder is active.
struct Input {
    HWAVEIN handle = nullptr;
    WAVEHDR headers[3]{};
    short data[3][kFrames*2]{};
    bool tried = false;
    void close()
    {
        if (!handle) return;
        waveInStop(handle); waveInReset(handle);
        for (auto &h : headers) if (h.dwFlags & WHDR_PREPARED) waveInUnprepareHeader(handle, &h, sizeof h);
        waveInClose(handle); handle = nullptr;
        for (auto &h : headers) h = {};
    }
    void step()
    {
        if (!app.inst.recorder.active()) { close(); tried = false; return; }
        if (!handle && !tried) {
            tried = true;
            WAVEFORMATEX fmt{};
            fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.wBitsPerSample = 16;
            fmt.nBlockAlign = 4; fmt.nSamplesPerSec = (DWORD)app.inst.sample_rate;
            fmt.nAvgBytesPerSec = fmt.nSamplesPerSec*4;
            if (waveInOpen(&handle, WAVE_MAPPER, &fmt, (DWORD_PTR)app.wake, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
                handle = nullptr; PostMessageW(app.window, kAudioError+1, 0, 0); return;
            }
            for (int i = 0; i < 3; ++i) {
                headers[i].lpData = (LPSTR)data[i]; headers[i].dwBufferLength = sizeof data[i];
                if (waveInPrepareHeader(handle, &headers[i], sizeof headers[i]) != MMSYSERR_NOERROR ||
                    waveInAddBuffer(handle, &headers[i], sizeof headers[i]) != MMSYSERR_NOERROR) { close(); return; }
            }
            if (waveInStart(handle) != MMSYSERR_NOERROR) close();
        }
        if (!handle) return;
        for (int i = 0; i < 3; ++i) if (headers[i].dwFlags & WHDR_DONE) {
            float l[kFrames], r[kFrames];
            int n = std::min(kFrames, (int)headers[i].dwBytesRecorded/4);
            for (int j = 0; j < n; ++j) { l[j] = data[i][2*j]/32768.0f; r[j] = data[i][2*j+1]/32768.0f; }
            app.inst.recorder.capture(l, r, n);
            waveInAddBuffer(handle, &headers[i], sizeof headers[i]);
        }
    }
    ~Input() { close(); }
};

void audio_worker()
{
    Input input;
    Buffer buffers[kBuffers];
    float left[kFrames], right[kFrames];
    auto fill = [&](Buffer &b) {
        Instance &inst = app.inst;
        inst.audio.begin();
        Instance::KeyEvent key;
        bool panic = inst.key_panic.exchange(false);
        if (panic) inst.audio.key(0, 0, false, -1, inst.sample_rate);
        while (inst.pop_key(key)) if (!panic)
            inst.audio.key(key.instrument, key.pitch, key.on, 4096+key.id, inst.sample_rate);
        AudioTime time = begin_transport(inst, false, false, 0, false, 0, kFrames);
        inst.audio.render(left, right, kFrames, time.playing, time.ppq, time.tempo, time.rate,
                          inst.song_mode.load(), nullptr, nullptr, send_midi, &app);
        end_transport(inst, time, kFrames);
        inst.audio.end();
        for (int i = 0; i < kFrames; ++i) {
            auto pcm = [](float x) -> short {
                if (!std::isfinite(x)) return 0;
                return (short)std::lround(std::clamp(x, -1.0f, 1.0f)*32767);
            };
            b.pcm[2*i] = pcm(left[i]); b.pcm[2*i+1] = pcm(right[i]);
        }
    };
    bool failed = false;
    for (Buffer &b : buffers) {
        b.header.lpData = (LPSTR)b.pcm;
        b.header.dwBufferLength = sizeof b.pcm;
        if (waveOutPrepareHeader(app.wave, &b.header, sizeof b.header) != MMSYSERR_NOERROR) { failed = true; break; }
        fill(b);
        if (waveOutWrite(app.wave, &b.header, sizeof b.header) != MMSYSERR_NOERROR) { failed = true; break; }
    }
    HANDLE events[] = {app.stop, app.wake};
    while (!failed) {
        DWORD wait = WaitForMultipleObjects(2, events, FALSE, 100);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_FAILED) break;
        input.step();
        for (Buffer &b : buffers) if (b.header.dwFlags & WHDR_DONE) {
            fill(b);
            if (waveOutWrite(app.wave, &b.header, sizeof b.header) != MMSYSERR_NOERROR) { failed = true; break; }
        }
    }
    waveOutReset(app.wave);
    for (Buffer &b : buffers) if (b.header.dwFlags & WHDR_PREPARED)
        waveOutUnprepareHeader(app.wave, &b.header, sizeof b.header);
    if (failed) PostMessageW(app.window, kAudioError, 0, 0);
}

void stop_audio()
{
    if (app.stop) SetEvent(app.stop);
    if (app.worker.joinable()) app.worker.join();
    if (app.wave) { waveOutClose(app.wave); app.wave = nullptr; }
    if (app.midi_out) { midiOutReset(app.midi_out); midiOutClose(app.midi_out); app.midi_out = nullptr; }
    if (app.wake) { CloseHandle(app.wake); app.wake = nullptr; }
    if (app.stop) { CloseHandle(app.stop); app.stop = nullptr; }
}

bool start_audio()
{
    stop_audio();
    WAVEFORMATEX fmt{};
    fmt.wFormatTag = WAVE_FORMAT_PCM; fmt.nChannels = 2; fmt.wBitsPerSample = 16;
    fmt.nBlockAlign = 4;
    app.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    app.stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!app.wake || !app.stop) { stop_audio(); return false; }
    MMRESULT result = MMSYSERR_ERROR;
    for (int rate : {48000, 44100}) {
        fmt.nSamplesPerSec = rate; fmt.nAvgBytesPerSec = rate*fmt.nBlockAlign;
        result = waveOutOpen(&app.wave, app.output_id, &fmt, (DWORD_PTR)app.wake, 0, CALLBACK_EVENT);
        if (result == MMSYSERR_NOERROR) {
            app.inst.sample_rate = rate;
            app.inst.audio.prepare(rate);
            break;
        }
    }
    if (result != MMSYSERR_NOERROR) {
        SetWindowTextW(app.status, L"Audio output unavailable");
        logf("standalone", "waveOutOpen failed: %u", result);
        stop_audio(); return false;
    }
    if (app.midi_id >= 0 && midiOutOpen(&app.midi_out, (UINT)app.midi_id, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
        app.midi_out = nullptr;
    wchar_t status[96];
    swprintf(status, 96, L"Audio %lu Hz%s", fmt.nSamplesPerSec, app.midi_id >= 0 && !app.midi_out ? L" / MIDI unavailable" : L"");
    SetWindowTextW(app.status, status);
    app.worker = std::thread(audio_worker);
    return true;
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
        app.play = control(L"BUTTON", L"Play / Stop", BS_PUSHBUTTON|WS_TABSTOP, 126, 100, kPlay);
        control(L"STATIC", L"Audio", SS_CENTERIMAGE, 238, 43, 0);
        app.output = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST|WS_VSCROLL|WS_TABSTOP, 283, 210, kOutput);
        app.midi = control(L"COMBOBOX", L"", CBS_DROPDOWNLIST|WS_VSCROLL|WS_TABSTOP, 504, 190, kMidi);
        app.status = control(L"STATIC", L"", SS_CENTERIMAGE, 706, 260, 0);
        LRESULT item = SendMessageW(app.output, CB_ADDSTRING, 0, (LPARAM)L"Windows default");
        SendMessageW(app.output, CB_SETITEMDATA, item, (LPARAM)WAVE_MAPPER);
        for (UINT i = 0; i < waveOutGetNumDevs(); ++i) {
            WAVEOUTCAPSW caps{};
            if (waveOutGetDevCapsW(i, &caps, sizeof caps) == MMSYSERR_NOERROR) {
                item = SendMessageW(app.output, CB_ADDSTRING, 0, (LPARAM)caps.szPname);
                SendMessageW(app.output, CB_SETITEMDATA, item, i);
            }
        }
        SendMessageW(app.output, CB_SETCURSEL, 0, 0);
        item = SendMessageW(app.midi, CB_ADDSTRING, 0, (LPARAM)L"MIDI out: off");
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
        app.audio_ok = start_audio();
        if (app.smoke) SetTimer(hwnd, 2, 300, nullptr);
        return 0;
    }
    case WM_SIZE: layout(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_GETMINMAXINFO: {
        auto *m = reinterpret_cast<MINMAXINFO *>(lp);
        m->ptMinTrackSize.x = 1000; m->ptMinTrackSize.y = 500; return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == kPlay && HIWORD(wp) == BN_CLICKED && app.view) {
            commit_bpm();
            app.view->lpVtbl->onKeyDown(app.view, ' ', 7, 0);
            app.view->lpVtbl->onKeyUp(app.view, ' ', 7, 0);
        } else if (LOWORD(wp) == kBpm && HIWORD(wp) == EN_KILLFOCUS) commit_bpm();
        else if ((LOWORD(wp) == kOutput || LOWORD(wp) == kMidi) && HIWORD(wp) == CBN_SELCHANGE) {
            int n = (int)SendMessageW(app.output, CB_GETCURSEL, 0, 0);
            app.output_id = n < 0 ? WAVE_MAPPER : (UINT)SendMessageW(app.output, CB_GETITEMDATA, n, 0);
            n = (int)SendMessageW(app.midi, CB_GETCURSEL, 0, 0);
            app.midi_id = n < 0 ? -1 : (int)SendMessageW(app.midi, CB_GETITEMDATA, n, 0);
            app.audio_ok = start_audio();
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
            app.smoke_ok = app.audio_ok && app.inst.transport.playing.load() &&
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
        if (GetFocus() != app.bpm) {
            double bpm = app.inst.local_tempo.load();
            if (bpm != app.shown_bpm) {
                wchar_t s[32]; swprintf(s, 32, L"%.1f", bpm);
                SetWindowTextW(app.bpm, s); app.shown_bpm = bpm;
            }
        }
        return 0;
    case kAudioError: app.audio_ok = false; SetWindowTextW(app.status, L"Audio output stopped"); return 0;
    case kAudioError+1: SetWindowTextW(app.status, L"Recording input unavailable"); return 0;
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
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    logf("standalone", "PTVST %s started", PTVST_VERSION);
    app.inst.id = 1;
    app.inst.sync_audio();
    link::acquire();
    WNDCLASSW cls{};
    cls.lpfnWndProc = window_proc; cls.hInstance = instance;
    cls.lpszClassName = L"PTVST_Standalone"; cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = (HBRUSH)(COLOR_WINDOW+1);
    RegisterClassW(&cls);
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
