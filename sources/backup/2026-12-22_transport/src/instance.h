// instance.h - one plugin instance, shared by the VST3 glue (plugin.cpp) and the editor
#pragma once

#include "model.h"
#include "audio_engine.h"
#include "recorder.h"

#include <atomic>
#include <mutex>
#include <array>

namespace ptv {

// Written by the audio thread, read by the editor timer.
struct Transport {
    std::atomic<int> playing{0};
    std::atomic<int> host_playing{0};
    std::atomic<double> tempo{120.0};
    std::atomic<double> ppq{0.0};        // host position in quarter notes
    std::atomic<int> row{-1};            // last displayed step, retained on stop
    std::atomic<int> song_row{-1};       // corresponding playlist entry, if any
    std::atomic<int> tempo_valid{0};
    std::atomic<uint32_t> blocks{0};     // process calls, for the editor and tests
};

struct Instance {
    struct KeyEvent { int pitch, channel, id; bool on; int instrument = 0; };
    // The editor writes key events and the audio callback reads them.
    std::array<KeyEvent, 256> key_events{};
    std::atomic<unsigned> key_write{0}, key_read{0};
    std::atomic<bool> key_panic{false};
    bool key_active[16][128] = {}; // audio thread only
    void queue_key(KeyEvent e)
    {
        unsigned w = key_write.load(std::memory_order_relaxed);
        unsigned next = (w + 1) % key_events.size();
        if (next == key_read.load(std::memory_order_acquire)) { key_panic = true; return; }
        key_events[w] = e;
        key_write.store(next, std::memory_order_release);
    }
    bool pop_key(KeyEvent &e)
    {
        unsigned r = key_read.load(std::memory_order_relaxed);
        if (r == key_write.load(std::memory_order_acquire)) return false;
        e = key_events[r];
        key_read.store((r + 1) % key_events.size(), std::memory_order_release);
        return true;
    }
    Recorder recorder;
    Transport transport;
    std::mutex lock;                     // guards project and prefs (editor and state calls)
    Project project;
    AudioEngine audio;
    std::mutex audio_sync_lock;
    uint32_t audio_revision = 0;
    std::atomic<int> preview_instrument{0};
    std::atomic<bool> song_mode{false};
    std::atomic<bool> local_play{false}, host_mute{false};
    std::atomic<long long> local_start_step{0};
    std::atomic<unsigned> local_start_serial{0};
    std::atomic<double> local_tempo{130.0};
    std::atomic<double> host_tempo{0}; // last valid host tempo, including while stopped
    // Audio-thread-only local transport state.
    double local_ppq = 0;
    unsigned seen_local_start = 0;
    bool was_host_playing = false;
    bool host_started = false;
    double host_origin_ppq = 0;
    std::atomic<bool> host_restart{false};
    int held_row = -1, held_song_row = -1; // audio thread only
    // Called outside the audio callback. File I/O and snapshot destruction stay here.
    void sync_audio()
    {
        std::lock_guard<std::mutex> sync(audio_sync_lock);
        uint32_t rev = project_rev.load();
        if (rev == audio_revision) return;
        Project copy;
        {
            std::lock_guard<std::mutex> g(lock);
            copy = project;
        }
        audio.publish(copy);
        local_tempo = copy.tempo > 0 ? copy.tempo : 130.0;
        audio_revision = rev;
    }
    EditorPrefs prefs;
    std::atomic<uint32_t> project_rev{1}; // bumped on every change, the editor redraws
    std::atomic<int> pattern_length{kDefaultLength}; // copy for the audio thread
    std::atomic<int> rec{0};             // record (edit) mode, toggled with Esc
    double sample_rate = 44100.0;
    int rows_per_beat = 4;               // Tracker default: one step = 1/16 note
    int id = 0;                          // instance number for the log
};

} // namespace ptv
