// Portable sample playback for the VST host. Based on the Tracker CE playback
// modes and instrument parameters (see licenses/LICENSE-TRACKER-CE.txt).
#pragma once

#include "model.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace ptv {
class AudioEngine {
    struct Data;
    struct Voice {
        bool active = false;
        int slot = -1, direction = 1, mode = 0, note = -1, key_id = -1;
        const void *sample_id = nullptr;
        double pos = 0, speed = 1, base_speed = 1, start = 0, end = 0, loop1 = 0, loop2 = 0;
        float left = 0, right = 0, gain = 0, pan = 0.5f, env = 0, attack = 1, release = 1;
        bool releasing = false;
        float drive = 0, filter = 0, damping = 2, fl[2]{}, fb[2]{}, delay_send = 0, reverb_send = 0;
        Envelope envelopes[3];
        Lfo lfos[3];
        double age = 0, release_age = -1, dt = 0, beats = 0;
        int filter_type = 0, bits = 16;
        bool source_filter_enabled = false;
        uint8_t source_filter_type = 0;
        float source_cutoff = 0, source_resonance = 0;
        uint8_t source_drive = 0, source_bits = 16, source_delay = 0, source_reverb = 0;
        float drive_target = 0, delay_target = 0, reverb_target = 0;
    };
    std::atomic<const Data *> current_{nullptr};
    std::atomic<unsigned> readers_{0};
    std::mutex publish_lock_;
    std::unique_ptr<Data> owner_;
    std::vector<std::unique_ptr<Data>> retired_;
    // Audio-thread-only state
    Voice voices_[24]; // eight sample tracks and sixteen live notes
    unsigned next_live_ = 0;
    uint32_t random_ = 0x53a9b12du;
    uint64_t publish_serial_ = 0, audio_serial_ = 0;
    struct Stereo { float l = 0, r = 0; };
    std::vector<Stereo> delay_, reverb_;
    size_t delay_pos_ = 0, reverb_pos_ = 0;
    long long last_step_ = 0;
    bool running_ = false, song_ = false;
    const Data *block_ = nullptr;
    void start(Voice &, int slot, int note, float velocity, int key_id, double rate);
    void update_filter(Voice &, const Instrument &, double rate);
    float modulation(const Voice &, int index) const;
    const Pattern *pattern_at(long long &row, bool song) const;
    void render_voice(Voice &, float &l, float &r, double tempo);
    void step(long long row, bool song, double rate);
public:
    AudioEngine();
    ~AudioEngine();
    // Called during host setup, before processing begins.
    void prepare(double rate);
    // Call from the editor/state thread only. Samples are loaded here.
    void publish(const Project &project);
    // Pair begin/end around all audio-thread calls.
    void begin();
    void end();
    void key(int slot, int pitch, bool on, int id, double rate, float velocity = 1);
    int display_row(long long step, bool song) const;
    void render(float *left, float *right, int frames, bool playing,
                double ppq, double tempo, double rate, bool song);
};
} // namespace ptv
