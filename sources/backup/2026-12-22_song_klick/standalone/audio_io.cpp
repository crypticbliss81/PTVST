// audio_io.cpp - see audio_io.h
#include "audio_io.h"
#include "asio_host.h"

#include <mmsystem.h>
#include <mmreg.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>

namespace audio_io {
namespace {
Callbacks g_cb{};
std::atomic<uint64_t> g_frames{0};
std::thread g_worker;
HANDLE g_stop = nullptr, g_wake = nullptr;
bool g_asio = false;

constexpr GUID kPcm = {1, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
constexpr GUID kFloat = {3, 0, 0x10, {0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71}};
constexpr PROPERTYKEY kFriendlyName = {{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};

// Every backend gets its samples here: finite and within full scale.
void pull(float *stereo, int frames)
{
    g_cb.render(stereo, frames);
    for (int i = 0; i < frames*2; ++i)
        stereo[i] = std::isfinite(stereo[i]) ? std::clamp(stereo[i], -1.0f, 1.0f) : 0.0f;
    g_frames += (uint64_t)frames;
}

template <class T> struct Com {
    T *p = nullptr;
    Com() = default;
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    ~Com() { reset(); }
    void reset() { if (p) p->Release(); p = nullptr; }
    T *operator->() const { return p; }
    void **out() { reset(); return (void **)&p; }
};

struct ProAudio {
    DWORD task = 0;
    HANDLE h = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    ~ProAudio() { if (h) AvRevertMmThreadCharacteristics(h); }
};

std::string hr_text(const char *what, HRESULT hr)
{
    const char *why = hr == AUDCLNT_E_DEVICE_IN_USE ? "device in use by another program"
                    : hr == AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED ? "exclusive mode is switched off in Windows"
                    : hr == AUDCLNT_E_UNSUPPORTED_FORMAT ? "format not supported"
                    : hr == AUDCLNT_E_DEVICE_INVALIDATED ? "device was removed" : nullptr;
    char b[160];
    if (why) snprintf(b, sizeof b, "%s: %s", what, why);
    else snprintf(b, sizeof b, "%s (0x%08lx)", what, (unsigned long)hr);
    return b;
}

WAVEFORMATEXTENSIBLE make_format(bool is_float, int container, int valid, int channels, DWORD mask, int rate)
{
    WAVEFORMATEXTENSIBLE f{};
    f.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    f.Format.nChannels = (WORD)channels; f.Format.nSamplesPerSec = (DWORD)rate;
    f.Format.wBitsPerSample = (WORD)container;
    f.Format.nBlockAlign = (WORD)(channels*container/8);
    f.Format.nAvgBytesPerSec = f.Format.nBlockAlign*(DWORD)rate;
    f.Format.cbSize = sizeof f - sizeof f.Format;
    f.Samples.wValidBitsPerSample = (WORD)valid;
    f.dwChannelMask = mask;
    f.SubFormat = is_float ? kFloat : kPcm;
    return f;
}

// ================= WASAPI =================
// Default recording input at the output's rate (Windows converts). Open only while recording.
struct WasapiInput {
    Com<IAudioClient> client;
    Com<IAudioCaptureClient> capture;
    bool tried = false;
    void close() { if (client.p) client->Stop(); capture.reset(); client.reset(); }
    bool open(IMMDeviceEnumerator *all, int rate)
    {
        Com<IMMDevice> dev;
        if (FAILED(all->GetDefaultAudioEndpoint(eCapture, eConsole, (IMMDevice **)dev.out())) ||
            FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.out()))) return false;
        auto f = make_format(true, 32, 32, 2, 3, rate);
        return SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                   AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 1000000, 0, &f.Format, nullptr)) &&
               SUCCEEDED(client->GetService(__uuidof(IAudioCaptureClient), capture.out())) && SUCCEEDED(client->Start());
    }
    void step(IMMDeviceEnumerator *all, int rate)
    {
        if (!g_cb.want_input()) { close(); tried = false; return; }
        if (!capture.p) {
            if (tried) return;
            tried = true;
            if (!open(all, rate)) { close(); g_cb.event(InputFailed); return; }
        }
        UINT32 packet = 0;
        while (SUCCEEDED(capture->GetNextPacketSize(&packet)) && packet) {
            BYTE *data = nullptr; UINT32 n = 0; DWORD flags = 0;
            if (FAILED(capture->GetBuffer(&data, &n, &flags, nullptr, nullptr))) break;
            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                static const float zero[512] = {};
                for (UINT32 at = 0; at < n; at += 256) g_cb.capture(zero, 2, (int)std::min(256u, n-at));
            } else g_cb.capture((const float *)data, 2, (int)n);
            capture->ReleaseBuffer(n);
        }
    }
    ~WasapiInput() { close(); }
};

struct WasapiJob {
    bool exclusive; std::wstring id; int frames;
    Status *status; HANDLE ready; bool ok = false;
};

struct WasapiOutput {
    Com<IMMDeviceEnumerator> all;
    Com<IMMDevice> device;
    Com<IAudioClient> client;
    Com<IAudioRenderClient> render;
    UINT32 size = 0;
    UINT32 ahead = 0;       // timer-driven exclusive mode: frames kept queued; 0 = event-driven
    int rate = 0, channels = 2, type = ASIOST_Float32LSB;
    std::vector<float> mix;

    bool activate(std::string &err)
    {
        HRESULT hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, client.out());
        if (FAILED(hr)) err = hr_text("Cannot open the device", hr);
        return SUCCEEDED(hr);
    }
    bool start_exclusive(const WAVEFORMATEX *mixfmt, int frames, std::string &err)
    {
        DWORD mix_mask = mixfmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE ? ((const WAVEFORMATEXTENSIBLE *)mixfmt)->dwChannelMask : 0;
        static const struct { bool f; int container, valid, type; } kinds[] = {
            {true, 32, 32, ASIOST_Float32LSB}, {false, 32, 32, ASIOST_Int32LSB}, {false, 32, 24, ASIOST_Int32LSB},
            {false, 24, 24, ASIOST_Int24LSB}, {false, 16, 16, ASIOST_Int16LSB}};
        WAVEFORMATEXTENSIBLE f{};
        bool found = false;
        for (int r : {(int)mixfmt->nSamplesPerSec, 48000, 44100, 96000}) {
            for (int ch : {2, (int)mixfmt->nChannels}) {
                for (const auto &k : kinds) {
                    f = make_format(k.f, k.container, k.valid, ch, ch == 2 ? 3 : mix_mask, r);
                    if (client->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &f.Format, nullptr) != S_OK) continue;
                    rate = r; channels = ch; type = k.type; found = true;
                    break;
                }
                if (found) break;
            }
            if (found) break;
        }
        if (!found) { err = "The device offers no usable exclusive format"; return false; }
        REFERENCE_TIME normal = 0, least = 0;
        client->GetDevicePeriod(&normal, &least);
        REFERENCE_TIME period = frames > 0 ? std::max(least, (REFERENCE_TIME)(1e7*frames/rate + 0.5)) : normal;
        HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period, &f.Format, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED) {
            // The size the driver wants is known now; it needs a fresh client.
            UINT32 n = 0;
            client->GetBufferSize(&n);
            period = (REFERENCE_TIME)(1e7*n/rate + 0.5);
            if (!activate(err)) return false;
            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK, period, period, &f.Format, nullptr);
        }
        if (FAILED(hr) && hr != AUDCLNT_E_DEVICE_IN_USE && hr != AUDCLNT_E_EXCLUSIVE_MODE_NOT_ALLOWED) {
            // Some drivers (MOTU M Series) refuse event mode at any size and only offer a fixed, long
            // ring buffer (32768 frames). It is filled by a timer, only as far ahead as needed.
            if (!activate(err)) return false;
            hr = client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, normal, 0, &f.Format, nullptr);
            // Its position moves in steps of the normal period (10 ms): less than two of them runs dry.
            ahead = (UINT32)(2*std::max(period, normal)*rate/10000000);
        }
        if (FAILED(hr)) err = hr_text("Exclusive mode failed", hr);
        return SUCCEEDED(hr);
    }
    UINT32 wanted(UINT32 used, bool exclusive) const
    {
        if (ahead) return ahead > used ? ahead-used : 0;
        return exclusive ? size : size - std::min(used, size);
    }
    bool fill(UINT32 n)
    {
        if (!n) return true;
        BYTE *out = nullptr;
        if (FAILED(render->GetBuffer(n, &out))) return false;
        if (type == ASIOST_Float32LSB && channels == 2) pull((float *)out, (int)n);
        else {
            // Stereo goes to the first two channels, any others stay silent.
            int bytes = asio_sample_bytes(type);
            memset(out, 0, (size_t)n*channels*bytes);
            pull(mix.data(), (int)n);
            for (UINT32 i = 0; i < n; ++i)
                asio_write_samples(type, out + (size_t)i*channels*bytes, &mix[2*i], 1, channels > 1 ? 2 : 1);
        }
        return SUCCEEDED(render->ReleaseBuffer(n, 0));
    }
    bool start(const WasapiJob &job)
    {
        std::string &err = job.status->error;
        HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), all.out());
        if (SUCCEEDED(hr)) hr = job.id.empty() ? all->GetDefaultAudioEndpoint(eRender, eConsole, (IMMDevice **)device.out())
                                               : all->GetDevice(job.id.c_str(), (IMMDevice **)device.out());
        if (FAILED(hr)) { err = "Audio device not found"; return false; }
        if (!activate(err)) return false;
        WAVEFORMATEX *mixfmt = nullptr;
        if (FAILED(hr = client->GetMixFormat(&mixfmt))) { err = hr_text("No mix format", hr); return false; }
        bool ok;
        if (job.exclusive) ok = start_exclusive(mixfmt, job.frames, err);
        else {
            rate = (int)mixfmt->nSamplesPerSec;
            auto f = make_format(true, 32, 32, 2, 3, rate);
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 0, 0, &f.Format, nullptr);
            ok = SUCCEEDED(hr);
            if (!ok) err = hr_text("Cannot start the device", hr);
        }
        CoTaskMemFree(mixfmt);
        if (!ok) return false;
        if (FAILED(hr = client->GetBufferSize(&size)) || (!ahead && FAILED(hr = client->SetEventHandle(g_wake))) ||
            FAILED(hr = client->GetService(__uuidof(IAudioRenderClient), render.out()))) {
            err = hr_text("Cannot start the device", hr); return false;
        }
        ahead = std::min(ahead, size);
        mix.assign((size_t)size*2, 0);
        const UINT32 queued = ahead ? ahead : size;
        g_cb.prepare(rate);
        if (!fill(queued) || FAILED(hr = client->Start())) { err = hr_text("Cannot start the device", hr); return false; }
        REFERENCE_TIME latency = 0;
        client->GetStreamLatency(&latency);
        job.status->rate = rate; job.status->frames = (int)queued;
        job.status->latency_ms = ahead ? queued*1000.0/rate : std::max(latency/1e4, size*1000.0/rate);
        return true;
    }
};

void wasapi_worker(WasapiJob *job)
{
    HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        WasapiOutput out;
        WasapiInput input;
        bool exclusive = job->exclusive, ok = out.start(*job);
        job->ok = ok;
        SetEvent(job->ready);         // job belongs to open() again from here on
        if (ok) {
            ProAudio priority;
            HANDLE wait[] = {g_stop, g_wake};
            int silent = 0;
            const bool timer = out.ahead != 0;
            if (timer) timeBeginPeriod(1);
            for (;;) {
                DWORD w = WaitForMultipleObjects(2, wait, FALSE, timer ? 1 : 200);
                if (w == WAIT_OBJECT_0 || w == WAIT_FAILED) break;
                UINT32 used = 0;
                if (FAILED(out.client->GetCurrentPadding(&used))) { g_cb.event(Lost); break; }
                if (w == WAIT_TIMEOUT && !timer) { if (++silent == 10) { g_cb.event(Lost); break; } continue; }
                silent = 0;
                input.step(out.all.p, out.rate);
                if (!out.fill(out.wanted(used, exclusive))) { g_cb.event(Lost); break; }
            }
            if (timer) timeEndPeriod(1);
            out.client->Stop();
        }
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

std::vector<Device> wasapi_devices()
{
    std::vector<Device> list;
    Com<IMMDeviceEnumerator> all;
    Com<IMMDeviceCollection> found;
    UINT n = 0;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), all.out())) ||
        FAILED(all->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, (IMMDeviceCollection **)found.out())) ||
        FAILED(found->GetCount(&n))) return list;
    for (UINT i = 0; i < n; ++i) {
        Com<IMMDevice> dev;
        Com<IPropertyStore> props;
        LPWSTR id = nullptr;
        if (FAILED(found->Item(i, (IMMDevice **)dev.out())) || FAILED(dev->GetId(&id))) continue;
        Device d{id, id};
        CoTaskMemFree(id);
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, (IPropertyStore **)props.out())) &&
            SUCCEEDED(props->GetValue(kFriendlyName, &v)) && v.vt == VT_LPWSTR) d.name = v.pwszVal;
        PropVariantClear(&v);
        list.push_back(d);
    }
    return list;
}

// ================= WaveOut =================
// Windows plays WaveOut through its own mixer: with less than about 60 ms queued it runs dry
// (measured on a MOTU M Series: 3 x 256 frames played at 40 % speed).
int wave_buffers(int rate, int frames) { return std::max(3, (rate*64/1000 + frames-1)/frames); }
struct WaveBuffer { WAVEHDR header{}; std::vector<short> pcm; };

struct WaveInput {
    HWAVEIN handle = nullptr;
    static constexpr int kCount = 12;       // 64 ms of 256 frames
    WAVEHDR headers[kCount]{};
    short data[kCount][512]{};
    bool tried = false;
    void close()
    {
        if (!handle) return;
        waveInStop(handle); waveInReset(handle);
        for (auto &h : headers) if (h.dwFlags & WHDR_PREPARED) waveInUnprepareHeader(handle, &h, sizeof h);
        waveInClose(handle); handle = nullptr;
        for (auto &h : headers) h = {};
    }
    bool open(int rate)
    {
        WAVEFORMATEX f{WAVE_FORMAT_PCM, 2, (DWORD)rate, (DWORD)rate*4, 4, 16, 0};
        if (waveInOpen(&handle, WAVE_MAPPER, &f, (DWORD_PTR)g_wake, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) { handle = nullptr; return false; }
        for (int i = 0; i < kCount; ++i) {
            headers[i].lpData = (LPSTR)data[i]; headers[i].dwBufferLength = sizeof data[i];
            if (waveInPrepareHeader(handle, &headers[i], sizeof headers[i]) != MMSYSERR_NOERROR ||
                waveInAddBuffer(handle, &headers[i], sizeof headers[i]) != MMSYSERR_NOERROR) return false;
        }
        return waveInStart(handle) == MMSYSERR_NOERROR;
    }
    void step(int rate)
    {
        if (!g_cb.want_input()) { close(); tried = false; return; }
        if (!handle) {
            if (tried) return;
            tried = true;
            if (!open(rate)) { close(); g_cb.event(InputFailed); return; }
        }
        for (int i = 0; i < kCount; ++i) if (headers[i].dwFlags & WHDR_DONE) {
            float x[512];
            int n = std::min(256, (int)headers[i].dwBytesRecorded/4);
            for (int j = 0; j < n*2; ++j) x[j] = data[i][j]/32768.0f;
            g_cb.capture(x, 2, n);
            waveInAddBuffer(handle, &headers[i], sizeof headers[i]);
        }
    }
    ~WaveInput() { close(); }
};

void wave_worker(HWAVEOUT wave, int rate, int frames)
{
    ProAudio priority;
    WaveInput input;
    std::vector<WaveBuffer> buffers((size_t)wave_buffers(rate, frames));   // never resized: Windows keeps pointers
    std::vector<float> mix((size_t)frames*2);
    auto play = [&](WaveBuffer &b) {
        pull(mix.data(), frames);
        for (size_t i = 0; i < mix.size(); ++i) b.pcm[i] = (short)std::lround(mix[i]*32767);
        return waveOutWrite(wave, &b.header, sizeof b.header) == MMSYSERR_NOERROR;
    };
    bool failed = false;
    for (WaveBuffer &b : buffers) {
        b.pcm.assign(mix.size(), 0);
        b.header.lpData = (LPSTR)b.pcm.data(); b.header.dwBufferLength = (DWORD)(b.pcm.size()*sizeof(short));
        if (waveOutPrepareHeader(wave, &b.header, sizeof b.header) != MMSYSERR_NOERROR || !play(b)) { failed = true; break; }
    }
    HANDLE wait[] = {g_stop, g_wake};
    while (!failed) {
        DWORD w = WaitForMultipleObjects(2, wait, FALSE, 100);
        if (w == WAIT_OBJECT_0 || w == WAIT_FAILED) break;
        input.step(rate);
        for (WaveBuffer &b : buffers) if ((b.header.dwFlags & WHDR_DONE) && !play(b)) { failed = true; break; }
    }
    waveOutReset(wave);
    for (WaveBuffer &b : buffers) if (b.header.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(wave, &b.header, sizeof b.header);
    waveOutClose(wave);
    if (failed) g_cb.event(Lost);
}

bool open_wave(const std::wstring &id, int frames, Status &st)
{
    UINT dev = WAVE_MAPPER;
    if (!id.empty()) {
        bool found = false;
        for (UINT i = 0; i < waveOutGetNumDevs() && !found; ++i) {
            WAVEOUTCAPSW c{};
            if (waveOutGetDevCapsW(i, &c, sizeof c) == MMSYSERR_NOERROR && id == c.szPname) { dev = i; found = true; }
        }
        if (!found) { st.error = "Audio device not found"; return false; }
    }
    frames = frames > 0 ? std::clamp(frames, 64, 8192) : 256;
    for (int rate : {48000, 44100}) {
        WAVEFORMATEX f{WAVE_FORMAT_PCM, 2, (DWORD)rate, (DWORD)rate*4, 4, 16, 0};
        HWAVEOUT wave = nullptr;
        if (waveOutOpen(&wave, dev, &f, (DWORD_PTR)g_wake, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) continue;
        st.rate = rate; st.frames = frames; st.latency_ms = frames*wave_buffers(rate, frames)*1000.0/rate;
        g_cb.prepare(rate);
        g_worker = std::thread(wave_worker, wave, rate, frames);
        return true;
    }
    st.error = "Audio output unavailable";
    return false;
}

// ================= ASIO =================
void asio_prepare(double rate, void *) { g_cb.prepare(rate); }
void asio_render(const float *in, int nin, float *out, int n, void *)
{
    if (in && nin > 0 && g_cb.want_input()) g_cb.capture(in, nin, n);
    pull(out, n);
}
void asio_notify(int what) { if (what == 1) g_cb.event(Reset); }

std::vector<Device> asio_devices()
{
    std::vector<Device> list;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &root) != ERROR_SUCCESS) return list;
    for (DWORD i = 0;; ++i) {
        wchar_t name[256], clsid[64], label[256];
        DWORD n = 256;
        if (RegEnumKeyExW(root, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        DWORD bytes = sizeof clsid;
        if (RegGetValueW(root, name, L"CLSID", RRF_RT_REG_SZ, nullptr, clsid, &bytes) != ERROR_SUCCESS) continue;
        bytes = sizeof label;
        bool named = RegGetValueW(root, name, L"Description", RRF_RT_REG_SZ, nullptr, label, &bytes) == ERROR_SUCCESS && label[0];
        list.push_back({clsid, named ? label : name});
    }
    RegCloseKey(root);
    return list;
}

bool open_asio(const std::wstring &id, int frames, HWND window, Status &st)
{
    CLSID clsid;
    if (id.empty() || FAILED(CLSIDFromString(id.c_str(), &clsid))) { st.error = "No ASIO driver installed"; return false; }
    asio_info info;
    // A driver may need a moment after the device was used through Windows: three attempts.
    for (int attempt = 0;; ++attempt) {
        // An ASIO driver uses its class ID as interface ID too.
        void *driver = nullptr;
        HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, &driver);
        if (FAILED(hr) || !driver) { st.error = hr_text("Cannot load the ASIO driver", hr); return false; }
        if (asio_host_open((iasio *)driver, window, frames >= 16 ? frames : 1, 0, asio_prepare, asio_render, nullptr, asio_notify, &info)) break;
        st.error = info.err;
        if (attempt == 2) return false;
        Sleep(300);
    }
    st.error.clear();
    g_asio = true;
    st.rate = info.rate; st.frames = info.bufsize;
    st.latency_ms = std::max(info.out_lat, info.bufsize)*1000.0/info.rate;
    return true;
}
} // namespace

const wchar_t *backend_name(Backend b)
{
    static const wchar_t *names[] = {L"WASAPI", L"WASAPI exclusive", L"ASIO", L"WaveOut"};
    return names[b];
}

std::vector<Device> devices(Backend b)
{
    if (b == Asio) return asio_devices();
    std::vector<Device> list;
    if (b == WaveOut) {
        for (UINT i = 0; i < waveOutGetNumDevs(); ++i) {
            WAVEOUTCAPSW c{};
            if (waveOutGetDevCapsW(i, &c, sizeof c) == MMSYSERR_NOERROR) list.push_back({c.szPname, c.szPname});
        }
    } else list = wasapi_devices();
    list.insert(list.begin(), Device{L"", L"Windows default"});
    return list;
}

bool open(Backend b, const std::wstring &id, int frames, HWND window, const Callbacks &cb, Status &st)
{
    close();
    st = Status{};
    g_cb = cb;
    g_frames = 0;
    if (b == Asio) return open_asio(id, frames, window, st);
    g_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool ok = false;
    if (!g_wake || !g_stop) st.error = "Out of system resources";
    else if (b == WaveOut) ok = open_wave(id, frames, st);
    else {
        WasapiJob job{b == WasapiExclusive, id, frames, &st, CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        g_worker = std::thread(wasapi_worker, &job);
        WaitForSingleObject(job.ready, INFINITE);
        ok = job.ok;
        CloseHandle(job.ready);
    }
    if (!ok) close();
    return ok;
}

void close()
{
    if (g_asio) { asio_host_close(); g_asio = false; }
    if (g_stop) SetEvent(g_stop);
    if (g_worker.joinable()) g_worker.join();
    if (g_wake) CloseHandle(g_wake);
    if (g_stop) CloseHandle(g_stop);
    g_wake = g_stop = nullptr;
}

uint64_t frames_rendered() { return g_frames.load(); }
void control_panel() { if (g_asio) asio_host_control_panel(); }
} // namespace audio_io
