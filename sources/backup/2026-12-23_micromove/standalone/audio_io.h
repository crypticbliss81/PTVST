// audio_io.h - audio devices of PTVST.exe: WASAPI (shared, exclusive), ASIO and WaveOut
//
// One device is open at a time. All functions are for the window thread (ASIO drivers are
// apartment-threaded COM objects); the callbacks run on the audio thread, except prepare.
#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace audio_io {
enum Backend { Wasapi, WasapiExclusive, Asio, WaveOut, kBackends };
enum Event { Lost, Reset, InputFailed };   // Reset: the driver asks to be opened again

struct Device { std::wstring id, name; };  // an empty id is the Windows default device

struct Callbacks {
    void (*prepare)(double rate);                             // before the first render call
    void (*render)(float *stereo, int frames);                // interleaved, any block size
    void (*capture)(const float *in, int channels, int frames);
    bool (*want_input)();                                     // the recorder is running
    void (*event)(Event);                                     // from any thread: only post a message
};
struct Status {
    double rate = 0, latency_ms = 0;
    int frames = 0;
    std::string error;
};

const wchar_t *backend_name(Backend);
std::vector<Device> devices(Backend);
// frames 0 = the device's own choice; WASAPI shared always uses the Windows period.
bool open(Backend, const std::wstring &id, int frames, HWND window, const Callbacks &, Status &);
void close();
uint64_t frames_rendered();   // since open; stands still when a driver hangs
void control_panel();         // ASIO only
} // namespace audio_io
