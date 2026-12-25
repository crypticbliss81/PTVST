// Portable sample playback for the VST host. Based on the Tracker CE playback
// modes and instrument parameters (see licenses/LICENSE-TRACKER-CE.txt).
#pragma once

#include "model.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

namespace ptv {
// A place in the song: entry of the playlist (-1: the pattern shown) and step in its pattern
struct SongPlace { int slot = -1; long long row = 0; };

// How a note played by hand sounds. through: a beat slice goes on to the end of the sample while the key is held.
// from, to: only these frames of the sample, without the settings of the instrument (Sample Editor), -1 = off.
struct Live { bool through = false; long long from = -1, to = -1; };

class AudioEngine {
    struct Data;
    // Sum of the performance effects on one track
    struct Perf {
        int volume = 0, tune = 0, bits = 0, filter = 0, lfo[6]{};   // filter: 0 off, 1 LP, 2 HP, 3 BP
        float pan = 0, cutoff = 0, delay = 0, reverb = 0, drive = 0;
        int start = 0, end = 0, repeat = 0, play_mode = 0;          // start, end: % of the sample
        bool reverse = false;
    };
    // The last note of a track, for the step repeater
    struct Repeat {
        Step step;
        bool has = false;
        double at = 0;                         // where it was played, in steps
        int rate = 0;
        long long count = 0;
    };
    struct Voice {
        const Perf *perf = nullptr;
        float perf_gain = 1, perf_pan = 0, perf_gain_to = 1, perf_pan_to = 0;
        int perf_start = 0, perf_end = 0;      // sample position and end as applied
        bool perf_reverse = false;
        bool active = false, raw = false;      // raw: Sample Editor, no instrument settings
        int slot = -1, direction = 1, mode = 0, note = -1, key_id = -1;
        const void *sample_id = nullptr;
        double pos = 0, speed = 1, base_speed = 1, start = 0, end = 0, loop1 = 0, loop2 = 0;
        float left = 0, right = 0, gain = 0, pan = 0.5f, env = 0, attack = 1, release = 1;
        bool releasing = false, cut = false; // cut: end at once, also a one-shot envelope
        float drive = 0, filter = 0, damping = 2, fl[2]{}, fb[2]{}, delay_send = 0, reverb_send = 0;
        Envelope envelopes[6];
        Lfo lfos[6];
        int table_size = 0, table_count = 0, table_window = 0;
        double table_phase = 0, table_increment = 0;
        uint8_t grain_shape = 1, grain_type = 0;
        int grain_length = 0, grain_position = 0;
        unsigned control = 0;                  // counts samples between slow modulation updates
        int fine = 0;
        double fine_ratio = 1;                 // fine tune envelope/LFO
        float cutoff = 1, mod_filter = 0;      // cutoff 0-1 before modulation, filter after it
        double step_age = 0, step_duration = 0, gate_at = -1, roll_period = 0, next_roll = 0, trigger_pos = 0;
        double roll_pitch = 1;
        double slide_time = 0, slide_duration = 0, slide_ratio = 1, glide_from = 0, glide_duration = 0;
        int roll_type = 0, roll_count = 0;
        float roll_gain = 1;
        float step_gain = -1;                  // volume of the step, instead of the one of the instrument; -1 none
        uint16_t arp_mask = 0;
        int arp_mode = 0, arp_pos = 0;
        double arp_period = 0, arp_clock = 0, arp_ratio = 1;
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
    Perf perf_[kMaxTracks];
    Repeat repeats_[kMaxTracks];
    struct Late { bool has = false; double at = 0; Step step; int roll = 0; } late_[kMaxTracks];   // notes waiting for their micro-move
    int pattern_length_ = 0;                   // performance effect, 0 = off
    uint64_t preview_seen_ = 0;
    double preview_pos_ = 0;
    std::atomic<long long> preview_at_{-1}, live_at_{-1};
    std::atomic<float> levels_[8]{}, master_[2]{};
    unsigned next_live_ = 0;
    uint32_t random_ = 0x53a9b12du;
    uint64_t publish_serial_ = 0, audio_serial_ = 0;
    struct Stereo { float l = 0, r = 0; };
    std::vector<Stereo> delay_, reverb_;
    size_t delay_pos_ = 0, reverb_pos_ = 0;
    long long last_step_ = 0;
    bool running_ = false;
    int song_ = 0;
    bool tempo_on_ = false, stop_after_ = false, stopped_ = false;   // tempo effects
    double fx_tempo_ = 0, position_ = 0;
    unsigned off_ = 0;                         // tracks that do not play at this entry of the song, a bit each
    struct MidiTrack {
        int note = -1, channel = 0, mode = 0, position = 0;
        uint16_t active = 0, chord = 0;
        double period = 0, next = 0, gate = -1;
        float velocity = 1;
    } midi_tracks_[8];
    const Data *block_ = nullptr;
    void swap(std::unique_ptr<Data> next);
    unsigned random();
    void start(Voice &, int slot, int note, float velocity, int key_id, double rate, const Perf * = nullptr, const Live &live = {});
    static bool place(Voice &, const Instrument &, double last);
    void apply_position(Voice &, const Perf &);
    int track_row(int track, long long row, int length, int &roll);
    void play_step(int track, const Step &, int roll, bool repeated, double rate, double tempo);
    void update_filter(Voice &, const Instrument &, double rate);
    float modulation(const Voice &, int index) const;
    static bool envelope_on(const Voice &, int index);
    static bool is_lfo(const Voice &v, int index) { return v.envelopes[index].loop == 1 || v.envelopes[index].loop == 3; }
    static float amount(const Voice &, int index);
    float offset(const Voice &, int index) const;
    void update_grain(Voice &, double last);
    void update_control(Voice &) const;
    void update_perf();
    const Pattern *pattern_at(long long &row, int song) const;
    void render_voice(Voice &, float &l, float &r, double tempo);
    void step(long long row, int song, double rate, double &tempo);
public:
    using MidiSink = bool (*)(void *, int offset, int channel, int note, bool on, float velocity, int id);
    AudioEngine();
    ~AudioEngine();
    // Called during host setup, before processing begins.
    void prepare(double rate);
    // Call from the editor/state thread only. Samples are loaded here.
    void publish(const Project &project);
    // Plays interleaved stereo at 44.1 kHz once, past instruments and mixer. Null stops. Editor thread only.
    void preview(std::shared_ptr<const std::vector<float>> audio);
    long long preview_position() const { return preview_at_; }   // frame, -1 when silent
    // Pair begin/end around all audio-thread calls.
    void begin();
    void end();
    void key(int slot, int pitch, bool on, int id, double rate, float velocity = 1, const Live &live = {});
    // Where the newest note played by hand on this instrument is in its sample, -1 when none sounds.
    long long live_position(int slot) const { long long x = live_at_; return x >= 0 && x >> 40 == slot ? x & 0xffffffffffLL : -1; }
    float take_master(int side) { return master_[side].exchange(0); }    // all outputs together, 0 left, 1 right
    float take_level(int track) { return levels_[track].exchange(0); }   // peak since the last call, for the mixer
    // song: 0 plays the pattern shown, 1 the song, 2 + n entry n of the song again and again.
    int display_row(long long step, int song) const;
    SongPlace place(long long step, int song) const;
    long long step_of(SongPlace at) const;     // counted from the start of the song
    uint64_t serial() const;
    // The position moved by whole steps / the mode changed, but what sounds goes on (audio thread).
    void shift(long long steps);
    void keep(int song) { song_ = song; }
    // Tempo effects count while the position is our own (audio thread). render then plays at fx_tempo as soon as a step
    // sets one, position tells where it got to in quarter notes, stopped that the effect STP ended the playback.
    void follow_tempo(bool on) { tempo_on_ = on; }
    void drop_tempo() { fx_tempo_ = 0; stop_after_ = stopped_ = false; }
    double fx_tempo() const { return fx_tempo_; }
    double position() const { return position_; }
    bool stopped() const { return stopped_; }
    std::atomic<int> only_track{-1};           // Preview Track of the song screen: only this one is heard
    // aux_l, aux_r: own outputs of the 8 tracks, null = that track plays on left and right.
    void render(float *left, float *right, int frames, bool playing,
                double ppq, double tempo, double rate, int song,
                float **aux_l = nullptr, float **aux_r = nullptr, MidiSink midi = nullptr, void *ctx = nullptr);
};
} // namespace ptv
