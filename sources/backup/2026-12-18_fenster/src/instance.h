// instance.h - one plugin instance, shared by the VST3 glue (plugin.cpp) and the editor
#pragma once

#include "model.h"

#include <atomic>
#include <mutex>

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
