// recorder.h - capture the host's stereo input without blocking the audio thread
#pragma once

#include <atomic>
#include <cstddef>
#include <memory>
#include <string>

namespace ptv {
class Recorder {
public:
    bool start(double rate);
    void stop();
    void capture(const float *left, const float *right, int frames);
    bool save(const std::wstring &path) const;
    bool active() const { return recording.load(); }
    size_t frames() const { return written.load(); }
    double rate() const { return sample_rate; }
    ~Recorder() { stop(); }
private:
    std::unique_ptr<float[]> data;
    std::atomic<bool> recording{false};
    std::atomic<unsigned> callbacks{0};
    std::atomic<size_t> written{0};
    size_t capacity = 0;
    double sample_rate = 44100;
};
}
