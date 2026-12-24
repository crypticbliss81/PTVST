#include "recorder.h"
#include <windows.h>
#include <algorithm>
#include <cmath>
#include <new>
#include <cstdint>
#include <cstring>

namespace ptv {
bool Recorder::start(double rate)
{
    stop();
    if (!(rate >= 8000 && rate <= 192000)) return false;
    sample_rate = rate;
    capacity = (size_t)rate * 120; // two minutes, stereo
    data.reset(new (std::nothrow) float[capacity * 2]);
    if (!data) { capacity = 0; return false; }
    written = 0;
    recording = true;
    return true;
}

void Recorder::stop()
{
    recording = false;
    while (callbacks.load()) Sleep(1);
}

void Recorder::capture(const float *left, const float *right, int frames)
{
    callbacks++;
    if (recording.load() && left && frames > 0) {
        size_t pos = written.load();
        size_t n = (std::min)((size_t)frames, capacity - pos);
        for (size_t i = 0; i < n; i++) {
            data[2 * (pos + i)] = left[i];
            data[2 * (pos + i) + 1] = right ? right[i] : left[i];
        }
        written = pos + n;
        if (pos + n == capacity) recording = false;
    }
    callbacks--;
}

bool Recorder::save(const std::wstring &path) const
{
    size_t n = written.load();
    if (recording.load() || !data || !n) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    uint32_t bytes = (uint32_t)(n * 4), hz = (uint32_t)sample_rate;
    uint8_t header[44] = {};
    auto u16 = [&](int p, uint16_t x) { header[p] = (uint8_t)x; header[p+1] = (uint8_t)(x >> 8); };
    auto u32 = [&](int p, uint32_t x) { for (int i = 0; i < 4; i++) header[p+i] = (uint8_t)(x >> (8*i)); };
    memcpy(header, "RIFF", 4); u32(4, bytes + 36); memcpy(header + 8, "WAVEfmt ", 8);
    u32(16, 16); u16(20, 1); u16(22, 2); u32(24, hz); u32(28, hz * 4); u16(32, 4); u16(34, 16);
    memcpy(header + 36, "data", 4); u32(40, bytes);
    DWORD done = 0;
    bool ok = WriteFile(f, header, 44, &done, nullptr) && done == 44;
    int16_t block[8192];
    for (size_t pos = 0; ok && pos < n;) {
        size_t count = (std::min)(n - pos, (size_t)4096);
        for (size_t i = 0; i < count * 2; i++) {
            float x = data[pos * 2 + i];
            if (!std::isfinite(x)) x = 0;
            x = (std::max)(-1.0f, (std::min)(1.0f, x));
            block[i] = (int16_t)(x * 32767.0f);
        }
        DWORD len = (DWORD)(count * 4);
        ok = WriteFile(f, block, len, &done, nullptr) && done == len;
        pos += count;
    }
    CloseHandle(f);
    return ok;
}
}
