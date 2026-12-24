// instance.h - one plugin instance, shared by the VST3 glue (plugin.cpp) and the editor
#pragma once

#include "model.h"
#include "recorder.h"

#include <atomic>
#include <mutex>
#include <array>

namespace ptv {

// Written by the audio thread, read by the editor timer.
struct Transport {
    std::atomic<int> playing{0};
    std::atomic<double> tempo{120.0};
    std::atomic<double> ppq{0.0};        // host position in quarter notes
    std::atomic<int> row{-1};            // playing step, -1 when stopped
    std::atomic<int> tempo_valid{0};
    std::atomic<uint32_t> blocks{0};     // process calls, for the editor and tests
};

struct Instance {
    struct KeyEvent { int pitch, channel, id; bool on; };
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
    EditorPrefs prefs;
    std::atomic<uint32_t> project_rev{1}; // bumped on every change, the editor redraws
    std::atomic<int> pattern_length{kDefaultLength}; // copy for the audio thread
    std::atomic<int> rec{0};             // record (edit) mode, toggled with Esc
    double sample_rate = 44100.0;
    int rows_per_beat = 4;               // Tracker default: one step = 1/16 note
    int id = 0;                          // instance number for the log
};

} // namespace ptv
